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

from .ride_predict import MODELS as PRED_MODELS
from .ride_snapshot import Recording

TRAFFIC_MODES = {
    "raw": (0, "Raw log-replay traffic"),
    "reactive": (1, "Yielding replay"),
}

SIM_MODES = {
    "reactive": ("reactive", 1.0, 1.0, "balanced", "S1 · Yielding replay"),
    "raw": ("raw", 1.0, 1.0, "balanced", "S2 · Raw log-replay traffic (nominal)"),
    "perturbed": ("reactive", 0.8, 0.8, "balanced", "S3 · Yielding · −20% grip & thrust"),
    "aggressive": ("reactive", 1.0, 1.0, "aggressive", "A1 · Aggressive · Yielding replay"),
}
DEADLINES = {"ask-for-ride/downtown-junction": 35, "ask-for-ride/downtown-traffic": 120}
ARRIVAL_RADIUS_M = 15.0

FAMILIES = ("lane", "straighten", "turn", "shift", "avoid", "follow", "bypass", "stop")
PROFILES = ("cruise", "moderate", "slow", "follow", "comfort_stop", "emergency_stop", "prev_tail", "reverse_escape")
STATUSES = ("feasible", "fallback", "none")

# Offline-only tuning profile, kept as JSON so it can be copied and edited.
# It deliberately permits pedestrian overlap; the independent audit remains on.
AGGRESSIVE_OVERRIDES = json.loads(
    Path(__file__).with_name("ride_sim_aggressive.json").read_text(encoding="utf-8")
)

_FLOAT_CONFIG_KEYS = {
    "path": {
        "previewSeconds", "minPreviewM", "maxPreviewM", "spacingM", "clearanceM",
        "roadsideM", "roadsideCandidateOffsetM", "localPreviewM",
    },
    "prediction": {
        "horizonSec", "dtSec", "maxRangeM", "statusSimpleSpeedScale", "yawDecaySec",
        "maxKinematicTurnRad", "accelDecaySec", "maxAccelMps2", "maxBrakeMps2",
        "maxVehicleSpeedMps", "cornerLatAccelMps2", "hintMaxLateralM", "hintMaxAngleRad",
        "leadStandstillGapM", "leadTimeHeadwaySec",
        *(f"uncertainty.{name}" for name in (
            "vehLaneLong0", "vehLaneLong1", "vehLaneLong2", "vehLaneLongMax",
            "vehLaneLat0", "vehLaneLat1", "vehLaneLatMax", "vehTurnLongScale",
            "vehTurnLat0", "vehTurnLat1", "vehTurnLatMax", "vehQueuedLong0",
            "vehQueuedLong1", "vehQueuedLong2", "vehQueuedLongMax", "vehQueuedLatMax",
            "vehParkedSigma", "pedWalkLong0", "pedWalkLong1", "pedWalkLongMax",
            "pedWalkLat0", "pedWalkLat1", "pedWalkLatMax", "pedStat0", "pedStat1",
            "pedStatMax", "headingRateRadS", "headingTurnRateRadS", "headingMaxRad",
        )),
    },
    "trajectory": {
        "horizonSec", "dtSec", "desiredSpeedMps", "comfortLatAccelMps2", "maxLatAccelMps2",
        "comfortBrakeMps2", "cornerBrakeMps2", "emergencyBrakeMps2", "maxAccelMps2", "steerRateRadS",
        "followStandstillGapM", "followTimeHeadwaySec", "hardStaticMarginM", "clearanceRecoveryM",
        "hardVehicleMarginM", "hardPedMarginM", "hardUncSigmaScale", "hardPedUncertaintyScale",
        "hardUncMaxLongM", "hardUncMaxLatM", "maxTrackingErrorM", "softStaticBufferM",
        "softDynamicBufferM", "softUncSigmaScale", "softUncMaxLongM", "softUncMaxLatM",
        "riskTimeDecaySec", "huberLaneDeltaM", "wProgress", "wSpeed", "wLane",
        "wOpposingLane", "wComfort", "wTracking", "wSkid", "wStaticBuffer", "wDynamicRisk",
        "pedestrianRiskScale", "previousTailPenalty",
    },
    "follow": {
        "crossTrackGain", "headingGain", "steerRateRadS", "speedKp", "disturbanceKi",
        "maxDisturbanceMps2", "maxBrakeMps2", "stopSpeedEpsMps", "steerThrottleAtten",
        "expiredGraceSec",
    },
}
_BOOL_CONFIG_KEYS = {
    "path": {"allowOccupiedBypass"},
    "prediction": {"includeVehicles", "includePedestrians", "includeEgoAsLeader"},
    "trajectory": {"checkTerminalStop", "allowReverseEscape", "reverseOnStaticStall", "hardPredictedCollisions",
                   "hardStaticObstacles", "hardTrackingCutoff"},
    "follow": set(),
}


def merge_config_overrides(base, extra=None):
    result = {section: dict(values) for section, values in base.items()}
    if extra is not None and not isinstance(extra, dict):
        raise ValueError("driving config overrides must be a JSON object")
    for section, values in (extra or {}).items():
        if section not in _FLOAT_CONFIG_KEYS:
            raise ValueError(f"unknown driving config section: {section}")
        if not isinstance(values, dict):
            raise ValueError(f"config section {section} must be an object")
        for key, value in values.items():
            if key not in _FLOAT_CONFIG_KEYS[section] and key not in _BOOL_CONFIG_KEYS[section]:
                raise ValueError(f"unknown driving config field: {section}.{key}")
            if key in _BOOL_CONFIG_KEYS[section]:
                if not isinstance(value, bool):
                    raise ValueError(f"{section}.{key} must be true or false")
            elif isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
                raise ValueError(f"{section}.{key} must be a finite number")
            result.setdefault(section, {})[key] = value
    return result


def flatten_config_overrides(config):
    return [(f"{section}.{key}", float(value))
            for section, values in config.items() for key, value in sorted(values.items())]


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
    vehicles: tuple = ()
    pedestrians: tuple = ()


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
    from . import native
    mod = native.ROOT / "modpack/mods/ask-for-ride"
    return native.compile_cached(
        "ride_sim",
        [
            native.HERE / "ride_sim.cpp",
            mod / "plan_follower.cpp",
            mod / "trajectory_planning.cpp",
            mod / "actor_tracker.cpp",
            mod / "arbiter_sensors.cpp",
            mod / "driving_arbiter.cpp",
            mod / "thread_planner.cpp",
            mod / "unstick_planner.cpp",
            mod / "world_prediction.cpp",
            mod / "local_paths.cpp",
            mod / "path_generation.cpp",
            mod / "vehicle_physics.cpp",
        ],
        [mod],
        optimized=True,
    )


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
            if key not in seen:
                seen[key] = o
    return list(seen.values())


def encode_sim_packet(recording, snapshots, route, *, pred_model="road", traffic_mode="reactive",
                      horizon_sec=3.5, plan_dt_sec=0.10, desired_speed_mps=18.0,
                      sim_dt_sec=0.04, replan_every=3, max_sim_sec=None, arrival_radius_m=ARRIVAL_RADIUS_M,
                      grip_scale=1.0, thrust_scale=1.0, brake_scale=1.0, config_overrides=None):
    buf = bytearray()

    def put(fmt, *args):
        buf.extend(struct.pack("<" + fmt, *args))

    def opt(val, fmt):
        put("?", val is not None)
        if val is not None:
            put(fmt, *(val if isinstance(val, tuple) else (val,)))

    def text(val):
        raw = (val or "").encode()
        put("I", len(raw))
        buf.extend(raw)

    def shape(m):
        put("i", m.model_id)
        text(m.name)
        opt((*m.bounds.minimum, *m.bounds.maximum) if m.bounds else None, "6f")

    def pose(p):
        put("13f", *p.position, p.heading_rad, *p.right, *p.forward, *p.up)

    def motion(m):
        pose(m.pose)
        put("6f", *m.velocity_mps, *m.angular_velocity_rad_s)

    def car(v):
        put("i", v.handle)
        p = v.profile
        shape(p)
        put("if", p.subclass, p.mass_kg)
        for val in (p.wheelbase_m, p.steering_lock_rad, p.estimated_radius_m, p.max_braking_mps2,
                    p.max_lateral_mps2, p.traction_multiplier, p.traction_loss, p.traction_bias,
                    p.brake_coefficient, p.brake_bias, p.rear_axle_y_m):
            opt(val, "f")
        for val, fmt in ((p.drag_multiplier, "f"), (p.engine_acceleration, "f"), (p.engine_inertia, "f"),
                         (p.max_velocity_mps, "f"), (p.max_reverse_velocity_mps, "f"),
                         (p.drive_type, "i"), (p.gear_count, "i"), (p.boost_multiplier, "i")):
            opt(val, fmt)
        gears = p.transmission_gears or ((0., 0., 0.),) * 6
        for gear in gears:
            put("3f", *gear)
        motion(v.motion)
        put("4f??i", v.steer_rad, v.gas, v.brake, v.health, v.has_driver, v.siren, v.status)
        put("iffI", v.gear, v.transmission_inertia_ratio, v.transmission_accel_smooth, len(v.autopilot_hints))
        for h in v.autopilot_hints:
            put("ii", h.link, h.lane)
            opt(h.anchor_xy, "2f")
            opt(h.direction_xy, "2f")
            put("iif", h.forward_lanes, h.opposite_lanes, h.median_half_width_m)

    if not (.01 <= sim_dt_sec <= .10 and .02 <= plan_dt_sec <= .5 and
            0 < horizon_sec <= 30 and replan_every >= 1 and desired_speed_mps > 0 and arrival_radius_m > 0):
        raise ValueError("invalid simulation step, horizon, replan interval, speed or radius")
    rec_dur = max(1.0, (snapshots[-1].elapsed_ms - snapshots[0].elapsed_ms) * 1e-3)
    if max_sim_sec is None:
        max_sim_sec = DEADLINES.get(recording.scenario, max(rec_dur, 20.0)) + 25.0
    if not 0 < max_sim_sec <= 3600:
        raise ValueError("expected a positive simulation timeout of at most one hour")

    put("IBB4fI5f", 3 if getattr(recording, "incident", None) else 2,
        PRED_MODELS[pred_model][0], TRAFFIC_MODES[traffic_mode][0],
        horizon_sec, plan_dt_sec, desired_speed_mps, sim_dt_sec, int(replan_every),
        max_sim_sec, arrival_radius_m, grip_scale, thrust_scale, brake_scale)
    overrides = flatten_config_overrides(config_overrides or {})
    put("I", len(overrides))
    for name, value in overrides:
        text(name)
        put("f", value)

    # Frame 0 ego template
    car(snapshots[0].ego)

    # Full route
    put("3fI", *route.target_xy, route.reach, len(route.nodes))
    for node in route.nodes:
        put("I3fI", node.node_id, *node.position, node.asset_flags)
        text(node.class_hint)
        put("i", node.traffic_level)
        opt(node.width_m, "f")
        opt(node.speed_limit_mps, "f")
        put("I", len(node.exits))
        for link in node.exits:
            put("I3fif", link.destination_id, *link.end, link.link_id, link.length_m)
            opt(link.direction_xy, "2f")
            put("?", link.lanes is not None)
            if link.lanes is not None:
                put("I", len(link.lanes))
                for lane in link.lanes:
                    put("ii3f", lane.index, lane.direction, *lane.anchor_xy, lane.offset_m)

    # Global deduplicated static objects
    static_objs = collect_static_objects(snapshots)
    put("I", len(static_objs))
    for o in static_objs:
        shape(o.model)
        pose(o.pose)
        put("i?", o.entity_type, o.collision_enabled)
        opt(o.velocity_mps, "3f")
        put("?", o.solids is not None)
        if o.solids is not None:
            put("I", len(o.solids))
            for part in o.solids:
                put("7f", *part)

    # Recorded traffic & pedestrian timeline
    put("I", len(snapshots))
    for s in snapshots:
        put("III", s.frame, s.game_ms, s.elapsed_ms)
        put("I", len(s.vehicles))
        for v in s.vehicles:
            car(v)
        put("I", len(s.pedestrians))
        for p in s.pedestrians:
            put("i", p.handle)
            shape(p.model)
            motion(p.motion)
            put("?", p.is_player)

    return struct.pack("<I", len(buf)) + buf


def _count_events(flags_seq, mask):
    events = 0
    active = False
    for f in flags_seq:
        hit = bool(f & mask)
        if hit and not active:
            events += 1
        active = hit
    return events


def compute_kpis(steps, arrived, arrival_sec, legacy_sec, route_dist_m, final_dist_goal_m, sim_dt_sec):
    # Include braking after entering the goal radius. Contacts still count.
    active = steps

    speeds = [st.speed_mps for st in active]
    accels = [(active[i].speed_mps - active[i - 1].speed_mps) / sim_dt_sec for i in range(1, len(active))]
    jerks = [(accels[i] - accels[i - 1]) / sim_dt_sec for i in range(1, len(accels))]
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
        "max_disturbance_mps2": round(max(abs(st.disturbance_mps2) for st in active), 3),
        "reverse_steps": rev_steps,
        "fallback_pct": round(100.0 * fb_steps / max(1, len(active)), 1),
        "plan_med_us": round(statistics.median(plan_us), 1) if plan_us else 0.0,
        "plan_p95_us": round(pct(plan_us, 0.95), 1) if plan_us else 0.0,
        "follow_med_us": round(statistics.median(follow_us), 1) if follow_us else 0.0,
        "follow_p95_us": round(pct(follow_us, 0.95), 1) if follow_us else 0.0,
    }


def run_simulation(recording, snapshots=None, *, mode_name="reactive", pred_model="road",
                   traffic_mode=None, horizon_sec=3.5, plan_dt_sec=0.10,
                   desired_speed_mps=18.0, sim_dt_sec=0.04, replan_every=3, max_sim_sec=None,
                   arrival_radius_m=ARRIVAL_RADIUS_M, grip_scale=None, thrust_scale=None, brake_scale=1.0,
                   config_overrides=None, exe=None):
    traffic, grip, thrust, profile_name, _ = SIM_MODES[mode_name]
    profile = AGGRESSIVE_OVERRIDES if profile_name == "aggressive" else {}
    snapshots = list(recording.snapshots()) if snapshots is None else snapshots
    if len(snapshots) < 2:
        return None
    route = select_primary_route(recording, snapshots[0])
    if route is None:
        return None
    incident = getattr(recording, "incident", None)
    if incident:
        profile = merge_config_overrides(incident["config"], profile)
        profile_name = "incident" if profile_name == "balanced" else "incident+aggressive"
        replan_every = max(1, round(incident["replan_ms"] / (sim_dt_sec * 1000)))
        arrival_radius_m = incident["arrival_m"]
        if max_sim_sec is None:
            max_sim_sec = (snapshots[-1].elapsed_ms - snapshots[0].elapsed_ms) / 1000
    resolved_overrides = merge_config_overrides(profile, config_overrides)

    exe = exe or sim_exe()
    packet = encode_sim_packet(
        recording, snapshots, route,
        pred_model=pred_model, traffic_mode=traffic_mode or traffic,
        horizon_sec=horizon_sec, plan_dt_sec=plan_dt_sec,
        desired_speed_mps=desired_speed_mps, sim_dt_sec=sim_dt_sec,
        replan_every=replan_every, max_sim_sec=max_sim_sec,
        arrival_radius_m=arrival_radius_m, grip_scale=grip if grip_scale is None else grip_scale,
        thrust_scale=thrust if thrust_scale is None else thrust_scale, brake_scale=brake_scale,
        config_overrides=resolved_overrides,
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
        segment, mask = struct.unpack_from("<II", mv, pos)
        pos += 8
        steps[i] = replace(step, segment=segment, violations=mask,
                           vehicles=read_list("<ii6f"), pedestrians=read_list("<ii6f"))
    solids = read_list("<7fi")
    if pos != len(raw):
        raise RuntimeError(f"unconsumed sim bytes: {len(raw) - pos}")

    legacy_sec = (snapshots[-1].elapsed_ms - snapshots[0].elapsed_ms) * 1e-3
    kpis = compute_kpis(steps, bool(arrived_u8), arrival_sec, legacy_sec, route_dist_m, final_dist_goal_m, sim_dt_sec)
    if incident:
        goal = route.target_xy
        kpis.update(trigger_frame=incident["trigger_frame"],
                    start_frame=snapshots[0].frame,
                    goal_progress_m=round(math.dist(snapshots[0].ego.motion.pose.position[:2], goal)
                                          - final_dist_goal_m, 2),
                    observed_goal_progress_m=round(math.dist(snapshots[0].ego.motion.pose.position[:2], goal)
                                                   - math.dist(snapshots[-1].ego.motion.pose.position[:2], goal), 2),
                    stopped_sec=round(sum(abs(s.speed_mps) < .5 for s in steps[:-1])*sim_dt_sec, 2))
    deadline = DEADLINES.get(recording.scenario)
    # Coverage is relative to the recorded driver. Time alignment alone does
    # not imply that any actors near the simulated car were observable.
    outside = [0, 0]
    i = 0
    for st in steps:
        ms = snapshots[0].elapsed_ms + round(st.t_sec * 1000)
        if ms > snapshots[-1].elapsed_ms:
            break
        while i+1 < len(snapshots) and abs(snapshots[i+1].elapsed_ms-ms) < abs(snapshots[i].elapsed_ms-ms):
            i += 1
        snap = snapshots[i]
        separation = math.dist((st.x, st.y), snap.ego.motion.pose.position[:2])
        outside[0] += separation > snap.coverage.vehicles_m
        outside[1] += separation > snap.coverage.pedestrians_m
    kpis.update(deadline_sec=deadline, deferred_spawns=deferred, arrival_radius_m=arrival_radius_m,
                driver_profile=profile_name, prediction_model=pred_model,
                config_overrides=resolved_overrides,
                outside_vehicle_radius_sec=round(outside[0]*sim_dt_sec, 2),
                outside_pedestrian_radius_sec=round(outside[1]*sim_dt_sec, 2),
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


def sim_overlay(recording, snapshots, *, modes=("reactive", "raw", "perturbed", "aggressive"),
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
                             config_overrides=config_overrides if key == "aggressive" else None,
                             exe=exe)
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
                ms=ms, source=fi, segment=st.segment, ego=ego, v=st.speed_mps,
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
        "route": [n.node_id for n in route.nodes],
        "target": route.target_xy,
        "solids": res.solids,
        "coverage": [snapshots[0].coverage.vehicles_m, snapshots[0].coverage.pedestrians_m],
        "profiles": list(PROFILES),
        "families": list(FAMILIES),
        "statuses": list(STATUSES),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runs", nargs="+", type=Path, help="recording directories to simulate")
    parser.add_argument("--modes", nargs="+", default=["reactive", "raw", "perturbed"],
                        choices=list(SIM_MODES.keys()))
    parser.add_argument("--speed", type=float, help="override trajectory desired speed (m/s)")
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
        header = (f"{'Mode':<11} {'Arr':<4} {'Time':>7} {'Dist':>6} {'AvgV':>5} "
                  f"{'StCol':>5} {'DyFr':>5} {'DyRr':>5} {'MinSt':>6} {'MinDy':>6} "
                  f"{'Trk95':>6} {'Rev':>4} {'PlanUs':>7} {'FolUs':>6}")
        print(header)
        print("-" * len(header))
        for m in args.modes:
            res = run_simulation(rec, snaps, mode_name=m, pred_model=args.prediction_model,
                                 config_overrides=config_overrides, exe=exe)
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
