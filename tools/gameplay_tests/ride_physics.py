"""Replay recorded vehicle controls through the native model; measure open-loop drift."""
import argparse
from dataclasses import dataclass
from itertools import groupby
import json
import math
from pathlib import Path
import statistics
import struct
import subprocess

from .ask_for_ride import CALIBRATIONS
from .ride_assets import handling_profiles
from .ride_snapshot import records

HORIZONS = (100, 500, 1000, 2000, 3000)


@dataclass(frozen=True)
class Tick:
    ms: int
    dt: float | None
    state: tuple  # model origin X, Y, heading, signed forward speed
    yaw: float
    controls: tuple
    segment: tuple
    z: float
    route: int | None
    health: float
    speed_3d: float
    vertical_speed: float
    right: float
    gear: int
    front: int
    rear: int
    pitch_grade: float
    inertia_ratio: float
    inertia_smooth: float
    handling: tuple
    inputs: tuple = ()  # (dt, steer, gas, brake, handbrake, steering cut) since previous snapshot


def steering_cut(directory):
    """Before version 11 GTA narrowed our steering at speed when the player was the driver."""
    path = Path(directory) / "summary.json"
    version = json.loads(path.read_text(encoding="utf-8")).get("recording_version") if path.exists() else None
    return version is not None and version < 11


def incident_inputs(decision, end_ms, cut=False):
    """Commands are issued AFTER sampling a world, and last until the next tick."""
    commands = decision["ticks"]
    if not commands or commands[0]["game_ms"] != decision["game_ms"]:
        raise ValueError("missing replan command")
    if not all(c["override_accepted"] for c in commands):
        return ()  # only the observed end pedals are reliable for this interval
    result = []
    for i, c in enumerate(commands):
        until = commands[i+1]["game_ms"] if i+1 < len(commands) else end_ms
        dt = (until - c["game_ms"]) / 1000.
        if not 0 < dt <= 1:
            raise ValueError("invalid incident command timing")
        result.append((dt, c["steer_rad"], c["gas"], c["brake"], c["handbrake"], cut))
    return tuple(result)


def ticks(directory, run, calibration=False, legacy_handling=None):
    name = "calibration.jsonl" if calibration else "world.jsonl"
    profiles_path = Path(directory) / "profiles.json"
    profiles = json.loads(profiles_path.read_text(encoding="utf-8")) if profiles_path.exists() else {}
    decisions = None
    if not calibration and (Path(directory) / "decisions.jsonl").exists():
        decisions = records(directory, "decisions.jsonl", run)
    old_steering = decisions is not None and steering_cut(directory)
    last_decision = None
    last_control_segment = None
    previous = None
    for row in records(directory, name, run):
        if calibration:
            car, ms, yaw = row, row["game_ms"], row["yaw_rad_s"]
            segment = (row["trial"],)
            model_id = 445
        else:
            car, ms = row["ego"], row["elapsed_ms"]
            yaw = car["turn_rad_s"][2]
            model_id = car["model"]
            control_segment = row.get("control_segment", 0)
            segment = (car["id"], model_id, control_segment)
        heading = car["heading_rad"]
        vx, vy = car["vel_mps"][:2]
        speed = vy*math.cos(heading) - vx*math.sin(heading)
        right = vx*math.cos(heading) + vy*math.sin(heading)
        # Native order LF, LR, RF, RR. Retain the more severe state per axle.
        gear = car.get("gear", -1)
        wheels = car.get("wheel_state", [-1]*4)
        if gear not in range(-1, 6) or len(wheels) != 4 or (
                "wheel_state" in car and any(w not in range(4) for w in wheels)):
            raise ValueError("invalid gear or wheel state")
        pitch = car.get("forward_z", car.get("forward", [0, 0, 0])[2])
        pitch_grade = pitch/math.sqrt(1-pitch*pitch) if abs(pitch) < 1 else 0
        state = (*car["pos"][:2], heading, speed)
        controls = (car["steer_rad"], car["gas"], car["brake"], row.get("command", {}).get("handbrake", 0))
        inputs = ()
        if decisions is not None:
            if last_decision is not None and control_segment == last_control_segment:
                inputs = incident_inputs(last_decision, row["game_ms"],
                                         old_steering and car.get("status") == 0)
            last_control_segment = control_segment
            last_decision = next(decisions, None)
            if last_decision is None or last_decision["game_ms"] != row["game_ms"]:
                raise ValueError("incident commands do not match world snapshots")
        profile = car.get("profile", profiles.get(str(model_id), {}))
        if legacy_handling and not profile.get("engine_acceleration"):
            profile = {**legacy_handling.get(model_id, {}), **{k: v for k, v in profile.items() if v is not None}}
            if profile.get("npc_neutral_handling") and car.get("status", 3) not in (0, 8):
                profile.update(brake_bias=.5, traction_bias=.5)
        gears = profile.get("transmission_gears") or ((0., 0., 0.),) * 6
        if len(gears) != 6 or any(len(g) != 3 for g in gears) or (profile.get("gear_count") or 0) not in range(6):
            raise ValueError("invalid transmission gear table")
        brake_bias = profile.get("brake_bias")
        drag = profile.get("drag_multiplier")
        handling = (
            profile.get("wheelbase_m") or 0., profile.get("rear_axle_y_m") or 0.,
            math.radians(profile.get("steering_lock_deg", 0.)) if profile.get("steering_lock_deg") else 0.,
            profile.get("brake_coefficient") or 0., brake_bias if brake_bias is not None else -1.,
            profile.get("traction_multiplier") or 0., profile.get("traction_loss") or 0.,
            profile.get("traction_bias") or 0., drag if drag is not None else -1.,
            profile.get("engine_acceleration") or 0., profile.get("engine_inertia") or 0.,
            profile.get("max_velocity_mps") or 0., profile.get("max_reverse_velocity_mps") or 0.,
            profile.get("drive_type") or 0, profile.get("gear_count") or 0,
            profile.get("boost_multiplier") or 0,
            *(value for gear_data in gears for value in gear_data))
        dt = row.get("dt_s")
        if previous is not None and ms <= previous:
            raise ValueError("non-increasing game clock")
        if dt is not None and not 0 < dt <= .2:
            raise ValueError("invalid physics timestep")
        previous = ms
        if not calibration:
            # Each native replay packet carries one fixed vehicle profile.
            segment = (*segment, handling)
        yield Tick(ms, dt, state, yaw, controls, segment, car["pos"][2], row.get("route"), car.get("health", 1000),
                   math.hypot(*car["vel_mps"]), car["vel_mps"][2], right, gear,
                   max(wheels[::2]), max(wheels[1::2]), pitch_grade,
                   car.get("transmission_inertia_ratio", 0.),
                   car.get("transmission_accel_smooth", 1.0), handling, inputs)


def every_tick(samples):
    """Require a physics timestep for each frame and no gaps within a segment."""
    return all(t.dt is not None for t in samples) and all(
        a.segment != b.segment or abs(b.ms-a.ms-1000*b.dt) < 2 for a, b in zip(samples, samples[1:]))


def grade_routes(directory, run):
    """Same local preview budget as the default viewer (20 links)."""
    return {r["route"]: [p["pos"] for p in r["nodes"][:21]]
            for r in records(directory, "routes.jsonl", run)}


def interpolate(a, b, fraction):
    point = [x + fraction*(y-x) for x, y in zip(a, b)]
    point[2] = a[2] + fraction*math.remainder(b[2]-a[2], math.tau)
    return point


def replay(segment, exe, *, grade_mode=None, roads=None):
    """Interpolate both traces to the same timestamps, never across trial resets."""
    packet = bytearray()
    profile = segment[0].handling
    packet.extend(struct.pack("<B13d3i18d", int(bool(profile[9] and profile[14])),
                              *profile[:13], *profile[13:16], *profile[16:34]))
    for i, t in enumerate(segment):
        dt = t.dt if t.dt is not None else (t.ms-segment[i-1].ms)/1000 if i else 0
        packet.extend(struct.pack("<19d", t.ms, dt, *t.state, t.yaw, *t.controls, t.z,
                                  t.right, t.gear, t.front, t.rear, t.pitch_grade,
                                  t.inertia_ratio, t.inertia_smooth))
        packet.extend(struct.pack("<I", len(t.inputs)))
        for command in t.inputs:
            packet.extend(struct.pack("<6d", *command))
        if grade_mode in ("route-grade", "route-surface"):
            points = roads.get(t.route, ())
            packet.extend(struct.pack("<I", len(points)))
            for point in points:
                packet.extend(struct.pack("<3d", *point))
    command = [exe] if grade_mode is None else [exe, "--"+grade_mode]
    data = subprocess.check_output(command, input=packet, timeout=30)
    predictions = struct.iter_unpack("<4d", data)
    for i, start in enumerate(segment):
        trace = []
        prior = start.state
        for j in range(i+1, len(segment)):
            end, before = segment[j], segment[j-1]
            prediction = next(predictions)
            if not all(map(math.isfinite, prediction)):
                raise ValueError(f"non-finite prediction at {start.ms} ms")
            while (target := start.ms + 100*(len(trace)+1)) <= min(end.ms, start.ms+3000):
                fraction = (target-before.ms)/(end.ms-before.ms)
                sim = interpolate(prior, prediction, fraction)
                obs = interpolate(before.state, end.state, fraction)
                trace.append((sim, obs))
            if end.ms-start.ms >= 3000:
                break
            prior = prediction
        yield trace
    if next(predictions, None) is not None:
        raise ValueError("extra native replay samples")


def distribution(values):
    ordered = sorted(values)
    return dict(median=statistics.median(ordered), p95=ordered[math.ceil(.95*len(ordered))-1], maximum=ordered[-1])


def summarize(errors):
    return {ms: dict(count=len(rows), worst_frame=max(rows)[-1],
                     **{key: distribution(e[i] for e in rows)
                        for i, key in enumerate(("position_m", "heading_deg", "speed_mps"))})
            for ms, rows in errors.items() if rows}


def simulator():
    from . import native
    mod = native.ROOT / "modpack/mods/self-driving"
    return native.compile_cached("ride_physics", [native.HERE / "ride_physics.cpp", mod / "vehicle_physics.cpp"],
                                 [mod], optimized=True)


def analyze(directory, summary, frames=None, *, grade_mode=None, instance=None):
    exe = simulator()
    calibration = summary["scenario"] in CALIBRATIONS
    legacy_handling = handling_profiles(instance) if instance else None
    samples = list(ticks(directory, summary["run_id"], calibration, legacy_handling))
    if not samples or (frames is not None and len(samples) != len(frames)):
        raise ValueError("missing or inconsistent physics recording")
    options = {}
    # Never export diagnostics which depend on future measured motion.
    field = {None: "physics", "route-grade": "routePhysics", "route-surface": "surfacePhysics"}[grade_mode]
    if grade_mode:
        options = dict(grade_mode=grade_mode, roads=grade_routes(directory, summary["run_id"]))
    all_errors = {ms: [] for ms in HORIZONS}
    moving = {ms: [] for ms in HORIZONS}
    trials = {}
    index = 0
    for key, group in groupby(samples, lambda t: t.segment):
        segment = list(group)
        errors = {ms: [] for ms in HORIZONS}
        for start, trace in zip(segment, replay(segment, exe, **options), strict=True):
            if frames is not None:
                origin = start.state
                frames[index][field] = [
                    [round(x-origin[0], 4), round(y-origin[1], 4), round(h, 6), round(v, 4)]
                    for pair in trace for x, y, h, v in (pair[:1] if grade_mode else pair)]
            for ms in HORIZONS:
                if ms > len(trace)*100:
                    break
                sim, obs = trace[ms//100-1]
                error = (math.dist(sim[:2], obs[:2]), abs(math.degrees(math.remainder(sim[2]-obs[2], math.tau))),
                         abs(sim[3]-obs[3]), index)
                all_errors[ms].append(error)
                errors[ms].append(error)
                if abs(start.state[3]) >= 1:
                    moving[ms].append(error)
            index += 1
        if calibration:
            trials[key[0]] = summarize(errors)
    return dict(run=summary["run_id"], frames=index, every_tick=every_tick(samples),
                all=summarize(all_errors), moving=summarize(moving), trials=trials)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run", type=Path, help="one Downtown or calibration run, or parent of all runs")
    parser.add_argument("--output", type=Path)
    parser.add_argument("--route-grade", action="store_true",
                        help="use the GPS slope preview at rollout start instead of holding the initial slope")
    parser.add_argument("--instance", type=Path, help="managed GTA instance for backfilling legacy incident handling")
    args = parser.parse_args()
    folders = [args.run] if (args.run/"summary.json").exists() else sorted(p.parent for p in args.run.glob("*/summary.json"))
    reports = []
    for directory in folders:
        summary = json.loads((directory/"summary.json").read_text(encoding="utf-8"))
        if not (directory/"world.jsonl").exists() and not (
                (directory/"calibration.jsonl").exists() and summary["verdict"] == "PASS"):
            continue
        grade_mode = "route-grade" if args.route_grade and (directory/"routes.jsonl").exists() else None
        report = analyze(directory, summary, instance=args.instance, grade_mode=grade_mode)
        report["grade"] = grade_mode or "held"
        reports.append(report)
        print(report["run"], summary["scenario"], report["grade"], "every tick" if report["every_tick"] else "sparse",
              "moving starts: median / p95 position error (m)")
        for ms, stats in report["moving"].items():
            pos = stats["position_m"]
            print(f"  {ms/1000:.1f} s  n={stats['count']:4}   {pos['median']:.3f} / {pos['p95']:.3f}")
    if not reports:
        parser.error("no complete calibration or Downtown recordings")
    if args.output:
        args.output.write_text(json.dumps(reports, indent=2, allow_nan=False), encoding="utf-8")


if __name__ == "__main__":
    main()
