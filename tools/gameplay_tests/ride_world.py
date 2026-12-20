"""Validate a Downtown world capture and attach model and road metadata from its managed instance."""
import argparse
from base64 import b64encode
from dataclasses import asdict
import gzip
import json
import math
from pathlib import Path
import statistics

from .ride_assets import Archive, Roads, collision_parts, model_names, profile
from .ride_paths import Overrides, generator
from . import ride_physics
from . import ride_predict
from . import ride_sim
from . import ride_trajectories
from .ask_for_ride import CALIBRATIONS
from .ride_snapshot import Recording, records


def validate_frames(rows, routes, models, nav_ids=None):
    times, vehicles, pedestrians, props = [], set(), set(), set()
    capacity = missing_gps = missing_bounds = 0
    start = None
    for i, frame in enumerate(rows):
        t = frame["elapsed_ms"]
        if frame["version"] != 1 or frame["frame"] != i or (times and t <= times[-1]):
            raise ValueError(f"invalid sample sequence at {i}")
        if start is None:
            if t != 0:
                raise ValueError("missing first world sample")
            start = frame["game_ms"]
        if (frame["game_ms"] - t) % 2**32 != start:
            raise ValueError(f"inconsistent clock at {i}")
        times.append(t)
        route = routes[frame["route"]]
        missing_gps += not route["nodes"]
        capacity += frame["coverage"]["objects_at_capacity"]
        ego = frame["ego"]
        if not math.isclose(math.hypot(*ego["vel_mps"][:2]), ego["speed_mps"], abs_tol=1e-4):
            raise ValueError(f"inconsistent ego speed at {i}")
        for group, ids in (("vehicles", vehicles), ("pedestrians", pedestrians)):
            actors = frame[group]
            if actors is None:
                raise ValueError(f"{group} pool unavailable at {i}")
            keys = {a["id"] for a in actors}
            if len(keys) != len(actors) or (group == "vehicles" and ego["id"] in keys):
                raise ValueError(f"duplicate {group} at {i}")
            ids.update(keys)
        props.update(o["model"] for o in frame["objects"])
        if nav_ids is not None:
            for vehicle in (ego, *frame["vehicles"]):
                if hint := vehicle.get("autopilot_raw"):
                    nav_ids.update((hint["link"], hint["next_link"]))
        for actor in (ego, *frame["vehicles"], *frame["pedestrians"], *frame["objects"]):
            missing_bounds += models[actor["model"]]["bounds"] is None
            if not all(math.isfinite(x) for x in (*actor["pos"], *actor.get("vel_mps", []), actor["heading_rad"])):
                raise ValueError(f"non-finite motion at {i}")
    if len(times) < 2:
        raise ValueError("insufficient world samples")
    gaps = [b - a for a, b in zip(times, times[1:])]
    return dict(frames=len(times), duration_ms=times[-1] - times[0], median_gap_ms=statistics.median(gaps),
                max_gap_ms=max(gaps), skipped_intervals=sum(max(0, b // 50 - a // 50 - 1) for a, b in zip(times, times[1:])),
                vehicle_handles=len(vehicles), pedestrian_handles=len(pedestrians), object_models=len(props),
                frames_at_object_capacity=capacity, frames_without_gps=missing_gps, observations_without_bounds=missing_bounds)


def extract(directory, instance, run):
    routes = {r["route"]: r for r in records(directory, "routes.jsonl", run)}
    names = model_names(instance)
    with (instance / "models/gta3.img").open("rb") as stream:
        archive = Archive(stream)
        models = {r["model"]: profile(r, names, archive) for r in records(directory, "models.jsonl", run)}
        solids = collision_parts(archive, models)
        graph = Roads(archive)
        roads = {addr: graph.node(addr) for addr in sorted({p["id"] for r in routes.values() for p in r["nodes"]})}
    if not roads:
        raise ValueError("no recorded GPS path")
    mismatches = set()
    for route in routes.values():
        points = route["nodes"]
        for p in points:
            if math.dist(p["pos"], roads[p["id"]]["pos"]) > .01:
                raise ValueError(f"GPS/asset position mismatch for {p['id']}")
        for p, q in zip(points, points[1:]):
            nav = next((e["navigation"] for e in roads[p["id"]]["exits"] if e["to"] == q["id"]), None)
            if not nav or (nav["forward"], nav["opposite"]) != (p["gps_forward"], p["gps_opposite"]):
                mismatches.add((p["id"], q["id"]))
    nav_ids = set()
    stats = validate_frames(records(directory, "world.jsonl", run), routes, models, nav_ids)
    # Nearby drivers also travel on roads outside the GPS path. Keep the
    # stored orientation here; the NPC's direction of travel is uncertain.
    links = {}
    for key in sorted(nav_ids):
        raw = graph.link(key)
        links[key] = None if not raw else dict(anchor_xy=[raw[0] / 8, raw[1] / 8], endpoint=raw[2] | raw[3] << 16,
                                               direction_xy=[raw[4] / 100, raw[5] / 100], width_byte=raw[6],
                                               raw_flags=raw[7:])
    stats.update(route_versions=len(routes), nodes=len(roads), junctions=sum(len(n["exits"]) > 2 for n in roads.values()),
                 lane_mismatches=sorted(mismatches))
    (directory / "profiles.json").write_text(json.dumps(models, indent=2, allow_nan=False), encoding="utf-8")
    (directory / "solids.json").write_text(json.dumps(dict(run_id=run, models=solids), allow_nan=False), encoding="utf-8")
    (directory / "links.json").write_text(json.dumps(links, indent=2), encoding="utf-8")
    with (directory / "roads.jsonl").open("w", encoding="utf-8") as stream:
        for node in roads.values():
            stream.write(json.dumps(node, allow_nan=False) + "\n")
    return stats


def physics_overlays(directory, summary, frames, *, gps=False):
    reports = {}
    for mode, field in ((None, "physics"), ("route-grade", "routePhysics"), ("route-surface", "surfacePhysics")):
        if mode and not (gps and reports["physics"]["every_tick"]):
            break
        for axles in (False, True):
            reports[field + ("Axles" if axles else "")] = ride_physics.analyze(
                directory, summary, frames, grade_mode=mode, axles=axles)
    return reports


def calibration_data(directory, summary):
    frames = []
    for row in records(directory, "calibration.jsonl", summary["run_id"]):
        if not frames:
            start = row["game_ms"]
        frames.append(dict(ms=row["game_ms"]-start, trial=row["trial"], route=[], vehicles=[], peds=[], objects=[],
                           ego=[445, None, *row["pos"], row["heading_rad"], *row["vel_mps"][:2]],
                           command={k: row[k] for k in ("steer_rad", "gas", "brake")}))
        if "gear" in row:
            frames[-1].update(gear=row["gear"], wheels=row["wheel_state"], yaw=row["yaw_rad_s"],
                              forwardZ=row["forward_z"])
    # Same Admiral model bounds as profiles.json, rounded to the nearest mm.
    model = dict(name="admiral", bounds=[[-1.144, -2.932, -.99], [1.15, 2.614, .873]])
    schedule = ""
    if summary["scenario"] == "ask-for-ride/response-calibration":
        schedule = "equal tick steering" if summary.get("tick_steering") else "timed steering"
    return dict(scenario=summary["scenario"], run=summary["run_id"], frames=frames, roads={}, models={445: model},
                schedule=schedule,
                verdict=summary["verdict"], reason=summary["actual"], generator="vehicle_physics.cpp",
                 **physics_overlays(directory, summary, frames))


def live_overlay(recording, frames, trajectories):
    """Keep every actual candidate, including the minimum-violation plan that was withheld."""
    trajectories["models"]["live"] = "Live planner"
    fallback = -1
    for frame, d in zip(frames, records(recording.directory, "decisions.jsonl", recording.run_id), strict=True):
        if fallback == -1 and d["status"] == "fallback":
            fallback = d["frame"]
        candidates = []
        for i, c in enumerate(d["candidates"]):
            samples = c["samples"]
            costs = [round(c["cost_" + key], 3) for key in
                     ("progress", "speed", "lane", "comfort", "static_buf", "dyn_risk")]
            costs.append(round(c.get("cost_tracking", 0), 3))
            costs.append(round(c.get("cost_previous_tail", 0), 3))
            points = [s[1:3] + s[4:6] for s in samples[::2]]
            if samples and len(samples) % 2 == 0:
                points.append(samples[-1][1:3] + samples[-1][4:6])
            candidates.append([
                int(i == d["selected"] and d["status"] == "feasible"), f"#{i} {c['label']}",
                c["violations"], c["cost_total"], round(c["min_static_gap"], 2), round(c["min_dynamic_gap"], 2),
                round(c["first_dynamic_t"], 2), c["conflict_handle"], round(c["max_tracking_err"], 2),
                round(c["distance_m"], 2), round(samples[-1][5], 2) if samples else 0, costs, points,
                c.get("conflict_prediction_error_m"), c.get("predicted_xy"), c.get("observed_xy"),
            ])
        frame["traj"]["live"] = [ride_trajectories.STATUSES.index(d["status"]), candidates]
        frame["livePrediction"] = [[a["kind"], a["handle"], [s[1:3] + [s[4]] for s in mode["samples"]]]
                                   for a in d["predictions"] for mode in a["modes"]]
    trajectories["stats"]["live"] = {"fallback_frame": fallback}


def viewer_data(directory, summary, waypoints=20, *, generate=None, config=Overrides(), source=None,
                sim_config_overrides=None, sim_prediction_model="road"):
    """Keep the original data on disk. Embed only the fields needed for the plan view."""
    if summary["scenario"] in CALIBRATIONS:
        return calibration_data(directory, summary)
    recording = Recording(directory)
    models = {k: dict(name=m.name, bounds=[m.bounds.minimum, m.bounds.maximum] if m.bounds else None)
              for k, m in recording.profiles.items()}
    roads = {k: asdict(n) for k, n in recording.nodes.items()}

    def actor(a, model):
        motion = a.motion
        return [model.model_id, a.handle, *motion.pose.position, motion.pose.heading_rad, *motion.velocity_mps[:2]]

    frames, timings = [], []
    for s, command in recording.observations(waypoints):
        road = s.road
        current = road.segments[0] if road.match else None
        frames.append(dict(ms=s.elapsed_ms, route=[n.node_id for n in road.waypoints], revision=road.revision,
                           match=asdict(road.match) if road.match else None, available=road.available_m,
                           counts=current.lane_counts if current else None, ego=actor(s.ego, s.ego.profile),
                           health=s.ego.health,
                           command=command, vehicles=[actor(v, v.profile) for v in s.vehicles],
                           peds=[actor(p, p.model) for p in s.pedestrians],
                           objects=[[o.model.model_id, None, *o.pose.position, o.pose.heading_rad,
                                     *(o.velocity_mps or (0, 0))[:2]] for o in s.objects if o.collision_enabled]))
        if generate:
            paths, micros = generate(s, config)
            frames[-1]["paths"] = [p.overlay(s.ego.motion.pose.position) for p in paths]
            if not source:
                comparison, _ = generate(s, config, spline=True)
                frames[-1]["splines"] = [p.overlay(s.ego.motion.pose.position) for p in comparison]
                local, micros, debug = generate(s, config, local=True)
                frames[-1]["local"] = [p.overlay(s.ego.motion.pose.position) for p in local]
                frames[-1]["graph"] = debug
            timings.append(micros)
            frames[-1]["reverse"] = s.ego.motion.body_velocity_mps.y < -.5
    data = dict(scenario=summary["scenario"], run=recording.run_id, verdict=summary["verdict"], reason=summary["actual"],
                models=models, roads=roads, frames=frames)
    if timings:
        if not source and (recording.incident or all(f["ego"][0] == 445 for f in frames)):
            if not recording.incident:
                data.update(physics_overlays(directory, summary, frames, gps=True))
            data["sim"] = ride_sim.sim_overlay(recording, list(recording.snapshots()),
                                                pred_model=sim_prediction_model,
                                                config_overrides=sim_config_overrides)
        if not source:
            data["prediction"] = ride_predict.prediction_overlay(directory, frames)
            data["trajectories"] = ride_trajectories.trajectory_overlay(directory, frames)
            if recording.incident:
                live_overlay(recording, frames, data["trajectories"])
                data["triggerFrame"] = summary["trigger_frame"]
                data["focusFrame"] = summary.get("focus_frame", data["triggerFrame"])
                data["schedule"] = summary["event"]
        data["generator"] = source.name if source else "local_paths.cpp"
        data["detailed"] = bool(recording.solids)
        data["overrides"] = asdict(config)
        timings.sort()
        key = "paths" if source else "local"
        print(f"{recording.run_id[:8]}: {sum(len(f[key]) for f in frames)} {key} candidates in {len(frames)} frames; native generation "
              f"median {statistics.median(timings):.1f} us, p95 {timings[math.ceil(.95*len(timings))-1]:.1f} us")
    return data


def payload(data):
    return json.dumps(data, separators=(",", ":"), allow_nan=False).replace("<", "\\u003c")


def write_page(data, output):
    template = Path(__file__).with_name("ride_world.html").read_text(encoding="utf-8")
    output.write_text(template.replace("/*DATA*/", payload(data)), encoding="utf-8")
    return output


def viewer(directory, summary, waypoints=20, *, generate=None, config=Overrides(), output=None, source=None,
           sim_config_overrides=None, sim_prediction_model="road"):
    data = viewer_data(directory, summary, waypoints, generate=generate, config=config, source=source,
                       sim_config_overrides=sim_config_overrides,
                       sim_prediction_model=sim_prediction_model)
    return write_page(data, output or directory / ("paths.html" if generate else "world.html"))


def collection(root, generate, waypoints=20, config=Overrides(), output=None, refresh=False,
               sim_config_overrides=None, sim_prediction_model="road"):
    """Keep the other runs compressed until selected. Works on file:// with no server."""
    runs = []
    for path in [*root.glob("*/world.jsonl"), *root.glob("*/calibration.jsonl")]:
        directory = path.parent
        if not (directory / "summary.json").exists():
            continue
        summary = json.loads((directory / "summary.json").read_text(encoding="utf-8"))
        if not summary["scenario"].startswith("ask-for-ride/"):
            continue
        if path.name == "calibration.jsonl" and summary["verdict"] != "PASS":
            continue
        if refresh and path.name == "world.jsonl" and "trigger_frame" not in summary:
            extract(directory, Path(summary["instance"]), summary["run_id"])
        data = viewer_data(directory, summary, waypoints, generate=generate, config=config,
                           sim_config_overrides=sim_config_overrides,
                           sim_prediction_model=sim_prediction_model)
        packed = gzip.compress(payload(data).encode(), compresslevel=3, mtime=0)
        runs.append(dict(run=data["run"], scenario=data["scenario"], verdict=data["verdict"],
                         schedule=data.get("schedule"),
                         seconds=round(data["frames"][-1]["ms"]/1000, 1),
                         packed=b64encode(packed).decode()))
        del data
    if not runs:
        raise ValueError(f"No Ask for Ride recordings under {root}")
    runs.sort(key=lambda r: (r["scenario"], r["seconds"], r["run"]))
    return write_page(dict(runs=runs), output or root / "paths.html")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run", type=Path)
    parser.add_argument("--refresh", action="store_true", help="rebuild geometry from the recorded instance")
    parser.add_argument("--waypoints", type=int, default=20, help="maximum future GPS nodes in each snapshot")
    parser.add_argument("--paths", action="store_true", help="generate native path overlays in paths.html")
    parser.add_argument("--all", action="store_true", help="combine all ride recordings under this directory")
    parser.add_argument("--source", type=Path, help="alternate C++ implementation of GeneratePaths")
    parser.add_argument("--config", type=Path, help="JSON generation overrides")
    parser.add_argument("--sim-config-json", type=Path, help="JSON algorithm overrides for the aggressive offline simulation")
    parser.add_argument("--sim-prediction-model", choices=list(ride_predict.MODELS), default="road",
                        help="discrete prediction model used by the closed-loop simulation")
    parser.add_argument("--output", type=Path, help="destination HTML file")
    args = parser.parse_args()
    directory = args.run
    config = Overrides(**json.loads(args.config.read_text(encoding="utf-8-sig"))) if args.config else Overrides()
    sim_config = json.loads(args.sim_config_json.read_text(encoding="utf-8-sig")) if args.sim_config_json else None
    if args.all:
        if args.source:
            parser.error("--source is for individual recordings")
        with generator() as generate:
            print(collection(directory, generate, args.waypoints, config, args.output, args.refresh,
                             sim_config, args.sim_prediction_model))
        return
    summary = json.loads((directory / "summary.json").read_text(encoding="utf-8"))
    if summary["scenario"] in CALIBRATIONS:
        print(viewer(directory, summary, output=args.output or directory/"physics.html"))
        return
    if "trigger_frame" not in summary and (args.refresh or not all(
            (directory / f).is_file() for f in ("roads.jsonl", "profiles.json", "links.json"))):
        print(json.dumps(extract(directory, Path(summary["instance"]), summary["run_id"]), indent=2))
    if (args.paths or args.source or args.config or args.sim_config_json or
            args.sim_prediction_model != "road"):
        with generator(args.source) as generate:
            print(viewer(directory, summary, args.waypoints, generate=generate, config=config,
                         output=args.output, source=args.source, sim_config_overrides=sim_config,
                         sim_prediction_model=args.sim_prediction_model))
    else:
        print(viewer(directory, summary, args.waypoints, output=args.output))


if __name__ == "__main__":
    main()
