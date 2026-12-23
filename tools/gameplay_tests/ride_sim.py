"""Closed-loop offline driving simulator bridge, KPI benchmark runner, and viewer overlay builder."""
import argparse
from bisect import bisect_left
from dataclasses import dataclass, replace
import json
import math
from pathlib import Path
import statistics
import struct
import subprocess

from .ride_packet import RidePacket
from .ride_planner import (FAMILIES, PROFILES, STATUSES, build_planner, config_schedule,
                           merge_config_overrides, write_schedule)
from .ride_predict import MODELS as PRED_MODELS
from .ride_snapshot import GPS_LANE_WIDTH_M, Recording

TRAFFIC_MODES = {
    "raw": (0, "Raw log-replay traffic"),
    "reactive": (1, "Yielding replay"),
}

SIM_MODES = {
    "reactive": ("reactive", 1.0, 1.0, "S1 · Yielding replay"),
    "raw": ("raw", 1.0, 1.0, "S2 · Raw log-replay traffic (nominal)"),
    "perturbed": ("reactive", 0.8, 0.8, "S3 · Yielding · −20% grip & thrust"),
}
DEADLINES = {"ask-for-ride/downtown-junction": 35, "ask-for-ride/downtown-traffic": 120}
ARRIVAL_RADIUS_M = 18.0  # ArrivalRadius


@dataclass(frozen=True, slots=True)
class SimStep:
    t_sec: float
    x: float
    y: float
    z: float
    heading_rad: float
    speed_mps: float
    steer_rad: float
    gas: float
    brake: float
    handbrake: int
    plan_status: int
    selected_profile: int
    selected_family: int
    collision_flags: int  # bit0=static, bit1=dyn front/side, bit2=dyn rear
    tracking_err_m: float
    disturbance_mps2: float
    min_static_gap_m: float
    min_dyn_gap_m: float
    plan_us: float
    follow_us: float
    plan_pts: tuple[tuple[float, float, float], ...]
    segment: int = 0
    violations: int = 0
    lane_offset_m: float = 0.0
    vehicles: tuple = ()
    pedestrians: tuple = ()
    route_index: int = 0
    road_matched: bool = True


@dataclass(frozen=True, slots=True)
class SimResult:
    run_id: str
    mode: str
    arrived: bool
    arrival_sec: float
    legacy_sec: float
    route_dist_m: float
    final_dist_goal_m: float
    steps: tuple[SimStep, ...]
    kpis: dict
    solids: tuple


def sim_exe():
    return build_planner("ride_sim")


def select_primary_route(recording, snap0):
    """Keep the original approach. Extend a truncated GPS route at shared directed links."""
    route = recording.routes.get(snap0.road.route_version)
    if route is None or len(route.nodes) < 2:
        return None
    if getattr(recording, "incident", None):
        # A local replay needs only the captured preview; keep the real target
        # even if it is beyond the last visible node.
        return route
    if math.dist(route.nodes[-1].position[:2], route.target_xy) <= route.reach:
        return route
    for extension in recording.routes.values():
        if (extension.target_xy != route.target_xy or len(extension.nodes) < 2 or
                math.dist(extension.nodes[-1].position[:2], route.target_xy) > route.reach):
            continue
        # A complete revision may take a different turn later on. Splice
        # only at a shared *directed* link so no connection is invented.
        for i, pair in enumerate(zip(route.nodes, route.nodes[1:])):
            if tuple(n.node_id for n in pair) == tuple(n.node_id for n in extension.nodes[:2]):
                return replace(route, nodes=route.nodes[:i]+extension.nodes)
    return None


def collect_static_objects(snapshots):
    """Deduplicate all collision-enabled static objects observed anywhere along the recording."""
    seen = {}
    for s in snapshots:
        for o in s.objects:
            if not o.collision_enabled or (o.velocity_mps and math.hypot(*o.velocity_mps[:2]) > .25):
                continue
            p = o.pose.position
            key = (o.model.model_id, round(p.x * 4.0), round(p.y * 4.0), round(p.z * 4.0))
            # Heights above the ground are measured while driving. Keep the last ones.
            if key not in seen or o.solids is not seen[key].solids:
                seen[key] = o
    return list(seen.values())


def route_schedule(recording, snapshots, initial):
    """Keep the full approach across preview trims. Switch on a new locked route or loss of GPS."""
    revision = snapshots[0].road.revision
    changes = [(0, revision, initial)]
    for i, snap in enumerate(snapshots[1:], 1):
        road = snap.road
        previous = changes[-1][2]
        available = len(road.waypoints) >= 2
        # Downtown logs the raw GPS list. It can trim down to one point or
        # clear on arrival without the live driver committing another route.
        if not available and not getattr(recording, "incident", None):
            continue
        if road.revision != revision or available != bool(previous.nodes):
            revision = road.revision
            route = (recording.routes[road.route_version] if available else
                     replace(previous, nodes=(), target_xy=road.target_xy, reach=road.reach))
            changes.append((i, revision, route))
    return changes


def recorded_clock(recording, snapshots, timeout):
    """Milliseconds relative to the selected start. Keep replans and intervening controls."""
    first = snapshots[0]
    incident = getattr(recording, "incident", None)
    controls = getattr(recording, "control_times", {}) if incident else {}
    if incident and not any(controls.get(s.frame) for s in snapshots):
        return []
    times = {s.elapsed_ms - first.elapsed_ms for s in snapshots}
    for s in snapshots:
        times.update(ms - first.game_ms for ms in controls.get(s.frame, ()))
    limit = round(timeout * 1000)
    times = sorted(t for t in times if 0 <= t <= snapshots[-1].elapsed_ms - first.elapsed_ms)
    intervals = [b - a for a, b in zip(times, times[1:]) if b - a <= 100]
    nominal = max(10, round(statistics.median(intervals))) if intervals else 40
    clock = [0]
    for t in times[1:]:
        if t > limit:
            break
        # A pause or missing block must never become one giant physics step.
        if t - clock[-1] > 100:
            clock.extend(range(clock[-1] + nominal, t, nominal))
        clock.append(t)
    clock.extend(range(clock[-1] + nominal, limit, nominal))
    if clock[-1] < limit:
        clock.append(limit)
    return clock


def encode_sim_packet(recording, snapshots, route, *, pred_model="road", traffic_mode="reactive",
                      hurry=False, sim_dt_sec=None, replan_ms=0, max_sim_sec=None, arrival_radius_m=ARRIVAL_RADIUS_M,
                      grip_scale=1.0, thrust_scale=1.0, brake_scale=1.0, config_overrides=None, schedule=None,
                      routes=None, steering_cut=False):
    if not ((sim_dt_sec is None or .01 <= sim_dt_sec <= .10) and replan_ms >= 0 and arrival_radius_m > 0):
        raise ValueError("invalid simulation step, replan interval or radius")
    rec_dur = max(1.0, (snapshots[-1].elapsed_ms - snapshots[0].elapsed_ms) * 1e-3)
    if max_sim_sec is None:
        max_sim_sec = DEADLINES.get(recording.scenario, max(rec_dur, 20.0)) + 25.0
    if not 0 < max_sim_sec <= 3600:
        raise ValueError("expected a positive simulation timeout of at most one hour")

    packet = RidePacket()
    packet.put("IBBBI6f", 5, bool(getattr(recording, "incident", None)) | steering_cut << 1,
               PRED_MODELS[pred_model][0], TRAFFIC_MODES[traffic_mode][0],
               int(replan_ms), sim_dt_sec or .04, max_sim_sec, arrival_radius_m, grip_scale, thrust_scale, brake_scale)
    clock = recorded_clock(recording, snapshots, max_sim_sec) if sim_dt_sec is None else []
    packet.put(f"I{len(clock)}I", len(clock), *clock)
    write_schedule(packet, schedule if schedule is not None else config_schedule(recording, snapshots, config_overrides, hurry))
    packet.car(snapshots[0].ego)
    routes = routes or route_schedule(recording, snapshots, route)
    packet.put("I", len(routes))
    for index, revision, current in routes:
        packet.put("II3f", index, revision, *current.target_xy, current.reach)
        packet.nodes(current.nodes)
    packet.objects(collect_static_objects(snapshots))
    packet.put("I", len(snapshots))
    for s in snapshots:
        packet.traffic(s)
    return packet.finish()


def _count_events(flags_seq, mask):
    events = 0
    active = False
    for f in flags_seq:
        hit = bool(f & mask)
        if hit and not active:
            events += 1
        active = hit
    return events


def compute_kpis(steps, arrived, arrival_sec, legacy_sec, route_dist_m, final_dist_goal_m):
    # Include braking after entering the goal radius. Contacts still count.
    active = steps

    speeds = [st.speed_mps for st in active]
    dt = [b.t_sec - a.t_sec for a, b in zip(active, active[1:])]
    accels = [(b - a) / t for a, b, t in zip(speeds, speeds[1:], dt)]
    jerks = [2 * (b - a) / (dt[i] + dt[i+1]) for i, (a, b) in enumerate(zip(accels, accels[1:]))]
    trk_errs = [st.tracking_err_m for st in active]
    plan_us = [st.plan_us for st in active if st.plan_us > 0.0]
    follow_us = [st.follow_us for st in active if st.follow_us > 0.0]

    flags = [st.collision_flags for st in active]
    st_steps = sum(1 for f in flags if f & 1)
    df_steps = sum(1 for f in flags if f & 2)
    dr_steps = sum(1 for f in flags if f & 4)
    rev_steps = sum(1 for st in active if st.selected_profile == 7)
    fb_steps = sum(1 for st in active if st.plan_status == 1)

    def pct(vals, p):
        if not vals:
            return 0.0
        sv = sorted(vals)
        return sv[min(len(sv) - 1, int(round(p * (len(sv) - 1))))]

    return {
        "arrived": arrived,
        "arrival_sec": round(arrival_sec, 2) if arrived else None,
        "legacy_sec": round(legacy_sec, 2),
        "route_dist_m": round(route_dist_m, 1),
        "final_dist_goal_m": round(final_dist_goal_m, 2),
        "sim_steps": len(active),
        "median_step_ms": round(statistics.median(dt) * 1000, 2) if dt else None,
        "route_unmatched_sec": round(sum(t for st, t in zip(active, dt) if not st.road_matched), 3),
        "duration_sec": round(active[-1].t_sec, 2),
        "unrecorded_sec": round(max(0., active[-1].t_sec - legacy_sec), 2),
        "collision_events": _count_events(flags, 7),
        "collision_free": not any(flags),
        "avg_speed_mps": round(statistics.mean(speeds), 2) if speeds else 0.0,
        "max_speed_mps": round(max(speeds), 2) if speeds else 0.0,
        "min_speed_mps": round(min(speeds), 2) if speeds else 0.0,
        "static_col_steps": st_steps,
        "static_col_events": _count_events(flags, 1),
        "dyn_front_col_steps": df_steps,
        "dyn_front_col_events": _count_events(flags, 2),
        "dyn_rear_col_steps": dr_steps,
        "dyn_rear_col_events": _count_events(flags, 4),
        "min_static_gap_m": round(min(st.min_static_gap_m for st in active), 3),
        "min_dyn_gap_m": round(min(st.min_dyn_gap_m for st in active), 3),
        "rms_accel_mps2": round(math.sqrt(statistics.mean(a * a for a in accels)), 2) if accels else 0.0,
        "rms_jerk_mps3": round(math.sqrt(statistics.mean(j * j for j in jerks)), 2) if jerks else 0.0,
        "rms_tracking_err_m": round(math.sqrt(statistics.mean(e * e for e in trk_errs)), 3) if trk_errs else 0.0,
        "p95_tracking_err_m": round(pct(trk_errs, 0.95), 3),
        "p95_lane_offset_m": round(pct([abs(st.lane_offset_m) for st in active], .95), 2),
        "out_of_lane_sec": round(sum(t for st, t in zip(active, dt)
                                     if abs(st.lane_offset_m) > GPS_LANE_WIDTH_M / 2), 2),
        "max_disturbance_mps2": round(max(abs(st.disturbance_mps2) for st in active), 3),
        "reverse_steps": rev_steps,
        "fallback_pct": round(100.0 * fb_steps / max(1, len(active)), 1),
        "plan_med_us": round(statistics.median(plan_us), 1) if plan_us else 0.0,
        "plan_p95_us": round(pct(plan_us, 0.95), 1) if plan_us else 0.0,
        "follow_med_us": round(statistics.median(follow_us), 1) if follow_us else 0.0,
        "follow_p95_us": round(pct(follow_us, 0.95), 1) if follow_us else 0.0,
    }


def run_simulation(recording, snapshots=None, *, mode_name="reactive", pred_model="road",
                   traffic_mode=None, hurry=False, sim_dt_sec=None, replan_ms=0, max_sim_sec=None,
                   arrival_radius_m=ARRIVAL_RADIUS_M, grip_scale=None, thrust_scale=None, brake_scale=1.0,
                   config_overrides=None, exe=None, steering_cut=False):
    """steering_cut: drive as before recording version 11, when GTA narrowed a player driver's steering."""
    traffic, grip, thrust, _ = SIM_MODES[mode_name]
    snapshots = list(recording.snapshots()) if snapshots is None else snapshots
    if len(snapshots) < 2:
        return None
    route = select_primary_route(recording, snapshots[0])
    if route is None:
        return None
    incident = getattr(recording, "incident", None)
    if incident:
        replan_ms = incident["replan_ms"]
        arrival_radius_m = incident["arrival_m"]
        if max_sim_sec is None:
            max_sim_sec = (snapshots[-1].elapsed_ms - snapshots[0].elapsed_ms) / 1000
    schedule = config_schedule(recording, snapshots, config_overrides, hurry)
    routes = route_schedule(recording, snapshots, route)

    exe = exe or sim_exe()
    packet = encode_sim_packet(
        recording, snapshots, route,
        pred_model=pred_model, traffic_mode=traffic_mode or traffic,
        schedule=schedule, routes=routes, sim_dt_sec=sim_dt_sec, replan_ms=replan_ms, max_sim_sec=max_sim_sec,
        arrival_radius_m=arrival_radius_m, grip_scale=grip if grip_scale is None else grip_scale,
        thrust_scale=thrust if thrust_scale is None else thrust_scale, brake_scale=brake_scale,
        steering_cut=steering_cut,
    )
    raw = subprocess.check_output([exe], input=packet, timeout=240)
    mv = memoryview(raw)
    pos = 0

    step_count, arrived_u8, arrival_sec, route_dist_m, final_dist_goal_m = struct.unpack_from("<IB3f", mv, pos)
    pos += struct.calcsize("<IB3f")

    step_fmt = "<9f5B6fH"
    step_sz = struct.calcsize(step_fmt)
    steps = []
    for _ in range(step_count):
        vals = struct.unpack_from(step_fmt, mv, pos)
        pos += step_sz
        n_pts = vals[-1]
        pts = []
        if n_pts:
            pts = list(struct.iter_unpack("<3f", mv[pos:pos + 12 * n_pts]))
            pos += 12 * n_pts
        steps.append(SimStep(*vals[:-1], tuple(pts)))

    def read_list(fmt):
        nonlocal pos
        count, = struct.unpack_from("<I", mv, pos)
        pos += 4
        end = pos + count * struct.calcsize(fmt)
        items = tuple(struct.iter_unpack(fmt, mv[pos:end]))
        pos = end
        return items

    deferred, = struct.unpack_from("<I", mv, pos)
    pos += 4
    for i, step in enumerate(steps):
        segment, mask, lane_offset, route_index, matched = struct.unpack_from("<IIfI?", mv, pos)
        pos += struct.calcsize("<IIfI?")
        steps[i] = replace(step, segment=segment, violations=mask, lane_offset_m=lane_offset,
                           route_index=route_index, road_matched=matched,
                           vehicles=read_list("<ii6f"), pedestrians=read_list("<ii6f"))
    solids = read_list("<7fi")
    if pos != len(raw):
        raise RuntimeError(f"unconsumed sim bytes: {len(raw) - pos}")

    legacy_sec = (snapshots[-1].elapsed_ms - snapshots[0].elapsed_ms) * 1e-3
    kpis = compute_kpis(steps, bool(arrived_u8), arrival_sec, legacy_sec, route_dist_m, final_dist_goal_m)
    kpis["route_changes"] = [snapshots[i].frame
                             for j, (i, rev, _) in enumerate(routes[:steps[-1].route_index+1])
                             if j and rev != routes[j-1][1]]
    if incident:
        goal = routes[steps[-1].route_index][2].target_xy
        kpis.update(trigger_frame=incident["trigger_frame"],
                    start_frame=snapshots[0].frame,
                    goal_progress_m=round(math.dist(snapshots[0].ego.motion.pose.position[:2], goal)
                                          - final_dist_goal_m, 2),
                    observed_goal_progress_m=round(math.dist(snapshots[0].ego.motion.pose.position[:2], goal)
                                                   - math.dist(snapshots[-1].ego.motion.pose.position[:2], goal), 2),
                    stopped_sec=round(sum(b.t_sec-a.t_sec for a, b in zip(steps, steps[1:])
                                          if abs(a.speed_mps) < .5), 2))
    deadline = DEADLINES.get(recording.scenario)
    # Coverage is relative to the recorded driver. Time alignment alone does
    # not imply that any actors near the simulated car were observable.
    outside = [0, 0]
    i = 0
    for st, following in zip(steps, steps[1:]):
        ms = snapshots[0].elapsed_ms + round(st.t_sec * 1000)
        if ms > snapshots[-1].elapsed_ms:
            break
        while i+1 < len(snapshots) and abs(snapshots[i+1].elapsed_ms-ms) < abs(snapshots[i].elapsed_ms-ms):
            i += 1
        snap = snapshots[i]
        separation = math.dist((st.x, st.y), snap.ego.motion.pose.position[:2])
        dt = max(0., min(following.t_sec, legacy_sec) - st.t_sec)
        if separation > snap.coverage.vehicles_m:
            outside[0] += dt
        if separation > snap.coverage.pedestrians_m:
            outside[1] += dt
    kpis.update(deadline_sec=deadline, deferred_spawns=deferred, arrival_radius_m=arrival_radius_m,
                prediction_model=pred_model,
                config_overrides=schedule[0][2],
                config_changes=[dict(frame=snapshots[i].frame, hurry=pace, config=values)
                                for i, pace, values in schedule[1:]],
                outside_vehicle_radius_sec=round(outside[0], 2),
                outside_pedestrian_radius_sec=round(outside[1], 2),
                clean_on_time=bool(arrived_u8 and kpis["collision_free"] and
                                   (deadline is None or arrival_sec <= deadline)))
    return SimResult(
        run_id=recording.run_id,
        mode=mode_name,
        arrived=bool(arrived_u8),
        arrival_sec=arrival_sec,
        legacy_sec=legacy_sec,
        route_dist_m=route_dist_m,
        final_dist_goal_m=final_dist_goal_m,
        steps=tuple(steps),
        kpis=kpis,
        solids=solids,
    )


def sim_overlay(recording, snapshots, *, modes=tuple(SIM_MODES),
                pred_model="road", config_overrides=None, exe=None):
    """Keep the simulator clock, including every contact and the post-recording tail."""
    route = select_primary_route(recording, snapshots[0]) if len(snapshots) >= 2 else None
    if route is None:
        return None
    exe = exe or sim_exe()
    base_ms = snapshots[0].elapsed_ms
    frame_times = [s.elapsed_ms - base_ms for s in snapshots]

    out_modes = {}
    for key in modes:
        res = run_simulation(recording, snapshots, mode_name=key, pred_model=pred_model,
                             config_overrides=config_overrides, exe=exe)
        if res is None:
            continue

        def actors(rows):
            return [[m, handle, *(round(v, 3) for v in state)] for m, handle, *state in rows]

        frames = []
        for st in res.steps:
            ms = round(st.t_sec * 1000)
            fi = bisect_left(frame_times, ms)
            if fi == len(frame_times):
                fi = None
            elif fi and ms - frame_times[fi-1] < frame_times[fi] - ms:
                fi -= 1
            ego = [snapshots[0].ego.profile.model_id, snapshots[0].ego.handle,
                   st.x, st.y, st.z, st.heading_rad,
                   -math.sin(st.heading_rad)*st.speed_mps, math.cos(st.heading_rad)*st.speed_mps]
            frames.append(dict(
                ms=ms, source=fi, segment=st.segment, routeIndex=st.route_index, matched=st.road_matched,
                ego=ego, v=st.speed_mps,
                gas=st.gas, steer=st.steer_rad, brake=st.brake, hand=st.handbrake,
                status=st.plan_status, profile=st.selected_profile, family=st.selected_family,
                flags=st.collision_flags, violations=st.violations, tracking=st.tracking_err_m,
                fixed=st.min_static_gap_m, dynamic=st.min_dyn_gap_m,
                vehicles=actors(st.vehicles), peds=actors(st.pedestrians),
                plan=[[round(x-st.x, 3), round(y-st.y, 3), round(h, 4)] for x, y, h in st.plan_pts]))

        out_modes[key] = {
            "label": SIM_MODES[key][-1],
            "kpis": res.kpis,
            "frames": frames,
        }

    if not out_modes:
        return None
    return {
        "modes": out_modes,
        "routes": [dict(nodes=[n.node_id for n in r.nodes], target=r.target_xy)
                   for _, _, r in route_schedule(recording, snapshots, route)],
        "solids": res.solids,
        "coverage": [snapshots[0].coverage.vehicles_m, snapshots[0].coverage.pedestrians_m],
        "profiles": list(PROFILES),
        "families": list(FAMILIES),
        "statuses": list(STATUSES),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runs", nargs="+", type=Path, help="recording directories to simulate")
    parser.add_argument("--modes", nargs="+", default=list(SIM_MODES), choices=list(SIM_MODES))
    parser.add_argument("--speed", type=float, help="override trajectory desired speed (m/s)")
    parser.add_argument("--step-ms", type=int, choices=range(10, 101), metavar="10..100",
                        help="force a fixed step in milliseconds (default: recorded tick times)")
    parser.add_argument("--hurry", action="store_true", help="use HurrySpeedMps for captures without recorded settings")
    parser.add_argument("--steering-cut", action="store_true",
                        help="narrow the steering at speed, as GTA did for a player driver before recording version 11")
    parser.add_argument("--start-frame", type=int, default=0, help="start an incident replay at this recorded replan")
    parser.add_argument("--prediction-model", choices=list(PRED_MODELS), default="road")
    parser.add_argument("--config-json", type=Path, help="JSON overrides for path, prediction, trajectory and follow configs")
    parser.add_argument("--output", type=Path, help="optional JSON report path")
    args = parser.parse_args()

    config_overrides = json.loads(args.config_json.read_text(encoding="utf-8-sig")) if args.config_json else {}
    config_overrides = merge_config_overrides({}, config_overrides)
    if args.speed is not None:
        config_overrides = merge_config_overrides(config_overrides, {
            "trajectory": {"desiredSpeedMps": args.speed}
        })

    exe = sim_exe()
    report = {}
    for run_dir in args.runs:
        rec = Recording(run_dir)
        snaps = list(rec.snapshots())
        if args.start_frame:
            if not rec.incident or not 0 <= args.start_frame < len(snaps)-1:
                parser.error("--start-frame requires an incident frame with at least one following observation")
            snaps = snaps[args.start_frame:]
        run_res = {}
        print(f"\n=== Run {rec.run_id} ({len(snaps)} frames, recorded={(snaps[-1].elapsed_ms - snaps[0].elapsed_ms)*1e-3:.1f}s) ===")
        if rec.incident:
            print(f"Local replay: {rec.incident['actual']} (recorded window only)")
            if rec.incident.get("recording_version", 0) < 10:
                print("Legacy ride: StaticBufferWeight and player-driven flags were not recorded. "
                      "Using the configured weight and assuming no player drivers.")
        header = (f"{'Mode':<11} {'Arr':<4} {'Time':>7} {'Dist':>6} {'AvgV':>5} "
                  f"{'StCol':>5} {'DyFr':>5} {'DyRr':>5} {'MinSt':>6} {'MinDy':>6} "
                  f"{'Trk95':>6} {'Rev':>4} {'PlanUs':>7} {'FolUs':>6}")
        print(header)
        print("-" * len(header))
        for m in args.modes:
            res = run_simulation(rec, snaps, mode_name=m, pred_model=args.prediction_model,
                                 sim_dt_sec=args.step_ms / 1000 if args.step_ms else None,
                                 hurry=args.hurry, config_overrides=config_overrides, exe=exe,
                                 steering_cut=args.steering_cut)
            if res is None:
                print(f"{m:<11} (skipped: no GPS route)")
                continue
            k = res.kpis
            run_res[m] = k
            t_str = f"{k['arrival_sec']:.1f}s" if k["arrived"] else (
                "window" if rec.incident else f"DNF({k['final_dist_goal_m']:.0f}m)")
            print(f"{m:<11} {'YES' if k['arrived'] else 'NO':<4} {t_str:>7} {k['route_dist_m']:>5.0f}m "
                  f"{k['avg_speed_mps']:>5.1f} {k['static_col_events']:>5d} {k['dyn_front_col_events']:>5d} "
                  f"{k['dyn_rear_col_events']:>5d} {k['min_static_gap_m']:>6.2f} {k['min_dyn_gap_m']:>6.2f} "
                  f"{k['p95_tracking_err_m']:>6.2f} {k['reverse_steps']:>4d} {k['plan_med_us']:>7.0f} {k['follow_med_us']:>6.1f}")
            if rec.incident:
                print(f"  Goal distance reduced by {k['goal_progress_m']} m (observed {k['observed_goal_progress_m']} m); "
                      f"stopped {k['stopped_sec']} s")
        report[rec.run_id] = run_res

    for m in args.modes:
        clips = [r[m] for r in report.values() if m in r and "trigger_frame" in r[m]]
        if clips:
            print(f"{m}: {sum(r['collision_free'] for r in clips)}/{len(clips)} contact-free clips; "
                  f"{sum(r['stopped_sec'] for r in clips):.2f}s stopped")
        runs = [r[m] for r in report.values() if m in r and "trigger_frame" not in r[m]]
        if not runs:
            continue
        print(f"{m}: {sum(r['clean_on_time'] for r in runs)}/{len(runs)} clean within deadline; "
              f"{sum(r['unrecorded_sec'] for r in runs):.2f}s beyond recording")

    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        print(f"\nSaved report -> {args.output}")


if __name__ == "__main__":
    main()
