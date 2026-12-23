"""Import self-driving recordings and legacy slowdown clips for replay."""
import argparse
from collections import Counter
from dataclasses import asdict
import json
import math
import os
from pathlib import Path
import struct
import tempfile

from .ride_ground import height_key
from .ride_predict import PredSample, build_ground_truth_segments, interpolate_gt, interpolate_pred
from .ride_snapshot import Recording
from .ride_trajectories import EvalCand, STATUSES


TRIGGERS = {1: "slowdown", 2: "stopped", 3: "crawl", 4: "ride"}
VIOLATIONS = ("empty", "static", "dynamic", "tracking", "terminal_stop")
CONFIG = {
    "path": "previewSeconds localPreviewM roadsideM roadsideCandidateOffsetM",
    "prediction": "horizonSec dtSec maxRangeM",
    "trajectory": ("horizonSec dtSec desiredSpeedMps comfortLatAccelMps2 maxLatAccelMps2 "
                   "comfortBrakeMps2 emergencyBrakeMps2 maxAccelMps2 hardVehicleMarginM hardPedMarginM wProgress"),
    "follow": "crossTrackGain headingGain speedKp",
}


class Reader:
    """RIDELOG versions 1–C, written by recorder.cpp on the game thread."""
    def __init__(self, data, run):
        self.data = memoryview(data)
        self.pos = 0
        self.run = run
        self.version = 0
        self.models = {}
        self.solids = {}
        self.heights = {}
        self.nodes = []

    def block(self, size):
        start = self.pos
        self.pos += size
        if self.pos > len(self.data):
            raise ValueError(f"incomplete record at byte {start}")
        return self.data[start:self.pos]

    def take(self, fmt):
        return struct.unpack("<" + fmt, self.block(struct.calcsize("<" + fmt)))

    def count(self):
        return self.take("I")[0]

    def pose(self, moving=False):
        row = dict(pos=self.take("3f"), heading_rad=self.take("f")[0],
                   right=self.take("3f"), forward=self.take("3f"), up=self.take("3f"))
        if moving:
            row.update(vel_mps=self.take("3f"), turn_rad_s=self.take("3f"))
        return row

    def shape(self):
        mid, = self.take("i")
        return dict(run_id=self.run, model=mid, name=f"model {mid}",
                    bounds=[self.take("3f"), self.take("3f")])

    def model(self):
        shape = self.shape()
        self.models.setdefault(shape["model"], shape)
        return shape["model"]

    def car(self):
        handle, = self.take("i")
        # Ego is read first. Preserve its model default if a nearby car
        # shares its model ID but has different effective handling.
        profile = self.shape()
        mid = profile["model"]
        subclass, mass, wheelbase, lock, radius, axle = self.take("i5f")
        profile.update(subclass=subclass, mass_kg=mass, wheelbase_m=wheelbase,
                       steering_lock_deg=math.degrees(lock), estimated_radius_m=radius,
                       rear_axle_y_m=axle)
        row = self.pose(True)
        steer, gas, brake, health, driver, siren, status = self.take("4f??i")
        car = dict(row, id=handle, model=mid, steer_rad=steer, gas=gas, brake=brake,
                   health=health, driver=driver, siren=siren, status=status,
                   speed_mps=math.hypot(*row["vel_mps"][:2]))
        if self.version >= 9:
            has_transmission, = self.take("?")
            values = self.take("10f3i")
            gears = [self.take("3f") for _ in range(6)]
            (gear, inertia_ratio, inertia_smooth) = self.take("iff")
            if values[5] > 0:
                profile.update(brake_coefficient=values[5], brake_bias=values[6],
                               max_braking_mps2=values[5] * 10000)
            for key, value in zip(("traction_multiplier", "traction_loss", "traction_bias"), values[7:10]):
                if value > 0:
                    profile[key] = value
            if has_transmission:
                if not 1 <= values[11] < len(gears) or not -1 <= gear <= values[11]:
                    raise ValueError("invalid incident gear")
                keys = ("drag_multiplier", "engine_acceleration", "engine_inertia", "max_velocity_mps",
                        "max_reverse_velocity_mps", "drive_type", "gear_count", "boost_multiplier")
                profile.update(zip(keys, values[:5] + values[10:]))
                profile["transmission_gears"] = gears
            car.update(gear=gear, transmission_inertia_ratio=inertia_ratio,
                       transmission_accel_smooth=inertia_smooth)
        if self.version >= 10:
            car["player_driven"], = self.take("?")
        if "subclass" not in self.models.get(mid, {}):
            self.models[mid] = profile
        elif self.models[mid] != profile:
            car["profile"] = profile
        return car

    def pedestrian(self):
        handle, = self.take("i")
        mid = self.model()
        return dict(self.pose(True), id=handle, model=mid, player=self.take("?")[0])

    def obj(self):
        mid = self.model()
        row = self.pose()
        kind, collision, moving = self.take("i??")
        if moving:
            row["vel_mps"] = self.take("3f")
        if self.take("?")[0]:
            parts = [self.take("9f" if self.version >= 12 else "7f") for _ in range(self.count())]
            self.solids[mid] = [p[:7] for p in parts]
            if self.version >= 12 and any(p[7] >= 0 for p in parts):
                rows = self.heights.setdefault(height_key(mid, row["pos"]), [])
                heights = [p[7:] for p in parts]
                if not rows or rows[-1][1] != heights:
                    rows.append([self.game_ms, heights])
        return dict(row, model=mid, type=kind, collision=collision)

    def road(self, frame):
        version, tx, ty, reach, truncated, available, matched = self.take("I3f?f?")
        match = self.take("I7f") if matched else None
        # Live node IDs are local to the trimmed preview. Give each preview a
        # separate namespace and retain the original GPS match in world.jsonl.
        base = len(self.nodes)
        points = []
        for _ in range(self.count()):
            node_id = base + self.count()
            pos = self.take("3f")
            exits = []
            for _ in range(self.count()):
                dest = base + self.count()
                end = self.take("3f")
                link, length, dx, dy, has_lanes = self.take("i3f?")
                nav = None
                if has_lanes:
                    lanes = []
                    for _ in range(self.count()):
                        i, sign, x, y, offset = self.take("ii3f")
                        lanes.append(dict(index=i, direction=sign, center_xy=[x, y], offset_m=offset))
                    nav = dict(direction_xy=[dx, dy], lanes=lanes)
                exits.append(dict(to=dest, pos=end, link=link, length_m=length, navigation=nav))
            points.append(dict(id=node_id, pos=pos))
            self.nodes.append(dict(id=node_id, pos=pos, asset_flags=0, class_hint=None, traffic_level=0,
                                   road_width_m=None, speed_limit_mps=None, exits=exits))
        return (dict(run_id=self.run, route=frame, target=[tx, ty], reach=reach, nodes=points),
                dict(version=version, match=match, truncated=truncated, available_m=available))

    def prediction(self):
        kind, handle, model = self.take("Bii")
        modes = []
        for _ in range(self.count()):
            flags, probability = self.take("Bf")
            modes.append(dict(flags=flags, probability=probability,
                              samples=[self.take("9f") for _ in range(self.count())]))
        return dict(kind=kind, handle=handle, model=model, modes=modes)

    def candidate(self, version):
        lane, step, transition, clear = self.take("iiif")
        tracking = self.take("f")[0] if version >= 3 else 0.0
        reuse = self.take("f")[0] if version >= 4 else 0.0
        *fields, n = self.take("iiB3fiI5fiB8fI")
        c = EvalCand(*fields, bytes(self.block(48 * n)))
        pts = list(c.points())
        return dict(asdict(c), samples=pts, label=c.label, lane=lane, lateral_step=step, cost_tracking=tracking,
                    cost_previous_tail=reuse, transition=transition, remaining_clear_m=clear,
                    distance_m=pts[-1][-1] if pts else 0,
                    rejected=[name for i, name in enumerate(VIOLATIONS) if c.violations & (1 << i)])

    def tick(self):
        ms, speed, target, steer, gas, brake, hand, lateral, heading, expired = self.take("I5f?2f?")
        rays = self.take("7f")
        guard, final, steer_out, gas_out, brake_out, hand_out, accepted = self.take("B4f??")
        return dict(game_ms=ms, speed_mps=speed, follower_target_mps=target, follower_steer_rad=steer,
                    follower_gas=gas, follower_brake=brake, follower_handbrake=hand,
                    lateral_error_m=lateral, heading_error_rad=heading, expired=expired,
                    rays_m=rays, guard=("none", "speed_cap", "hard_stop", "none", "none")[guard],
                    takeover=("none", "none", "none", "manual_input", "shortcut")[guard],
                    target_mps=final, steer_rad=steer_out, gas=gas_out, brake=brake_out,
                    handbrake=hand_out, override_accepted=accepted)

    def controls(self, size):
        end = self.pos + size
        ticks = []
        while self.pos < end:
            ticks.append(self.tick())
        if self.pos != end:
            raise ValueError("invalid control timeline")
        return ticks

    def read(self, *, inputs_only=False):
        magic, trigger_ms, event = self.take("8sII")
        if magic[:7] != b"RIDELOG" or magic[7:] not in b"123456789ABC" or event not in TRIGGERS:
            raise ValueError("unsupported incident file")
        version = self.version = int(magic[-1:], 16)
        worlds, routes, decisions = [], [], []
        segment = 0
        while self.pos < len(self.data):
            size, ms = self.take("II")
            if size == 0 and event == 4 and decisions:
                # End of planner control: the second word is the byte count
                # of the last commands before a hold, toggle or arrival.
                decisions[-1]["ticks"].extend(self.controls(ms))
                segment += 1
                continue
            end = self.pos + size
            ticks = self.controls(self.count())
            if not ticks or ticks[-1]["game_ms"] != ms:
                raise ValueError("invalid control timeline")
            frame = len(worlds)
            if not frame:
                start = ms
            elif ms <= worlds[-1]["game_ms"]:
                raise ValueError("non-increasing game clock")
            elif worlds[-1]["control_segment"] == segment:
                # Intervening commands followed the previous plan.
                decisions[-1]["ticks"].extend(ticks[:-1])
            ticks = ticks[-1:]
            self.game_ms = ms
            live_frame, vehicles, peds, objs, full = self.take("I3f?")
            coverage = dict(vehicles_m=vehicles, pedestrians_m=peds, objects_m=objs, objects_at_capacity=full)
            world = dict(version=1, run_id=self.run, frame=frame, game_ms=ms, elapsed_ms=ms-start,
                         route=frame, control_segment=segment, coverage=coverage, ego=self.car(),
                         vehicles=[self.car() for _ in range(self.count())],
                         pedestrians=[self.pedestrian() for _ in range(self.count())],
                         objects=[self.obj() for _ in range(self.count())], command=ticks[-1])
            route, world["live_road"] = self.road(frame)
            routes.append(route)
            worlds.append(world)
            hurry, interval, arrival = self.take("?If")
            config = {section: {key: self.take("f")[0] for key in keys.split()}
                      for section, keys in CONFIG.items()}
            config["trajectory"]["hardPredictedCollisions"] = version == 1 or self.take("?")[0]
            config["trajectory"]["hardStaticObstacles"] = True
            if version >= 7:
                config["trajectory"]["hardStaticObstacles"] = self.take("?")[0]
            if version >= 3:
                hard, threshold = self.take("?f")
                config["trajectory"].update(hardTrackingCutoff=hard, maxTrackingErrorM=threshold)
            if version >= 4:
                reuse, lane, buffer, risk = self.take("4f")
                config["trajectory"].update(previousTailPenalty=reuse, wLane=lane,
                                            softDynamicBufferM=buffer, wDynamicRisk=risk)
            if version >= 5:
                config["trajectory"]["wComfort"] = self.take("f")[0]
            if version >= 6:
                config["trajectory"]["wSpeed"] = self.take("f")[0]
            if version >= 10:
                config["trajectory"]["wStaticBuffer"], = self.take("f")
            elif version >= 8:
                self.take("f")  # retired clearance budget
            decision = dict(run_id=self.run, frame=frame, live_frame=live_frame, game_ms=ms,
                            relative_ms=ms-trigger_ms, hurry=hurry, replan_ms=interval, arrival_m=arrival,
                            config=config, ticks=ticks)
            decisions.append(decision)
            if inputs_only:
                # The remaining payload is planner output. Still read the next
                # record: its leading controls belong to this decision.
                if end < self.pos:
                    raise ValueError(f"invalid record size at frame {frame}")
                self.block(end - self.pos)
                continue
            predictions = [self.prediction() for _ in range(self.count())]
            status, selected, count = self.take("BiI")
            candidates = [self.candidate(version) for _ in range(count)]
            if self.pos != end or not -1 <= selected < count or status >= len(STATUSES):
                raise ValueError(f"invalid decision at frame {frame}")
            decision.update(predictions=predictions, status=STATUSES[status], selected=selected, candidates=candidates)
        trigger = next((d for d in decisions if d["relative_ms"] == 0), None)
        if not trigger:
            raise ValueError("missing trigger frame")
        return TRIGGERS[event], trigger, worlds, routes, decisions


def explain(d, tracks, start_ms):
    """Use actual scores and actual control arbitration, including rejected fallbacks."""
    cmd = d["ticks"][0]
    candidates = d["candidates"]
    chosen = candidates[d["selected"]] if d["selected"] >= 0 else None
    predicted = {(a["kind"], a["handle"]): a for a in d["predictions"]}
    rejected = Counter()
    for c in candidates:
        rejected.update(c["rejected"])
        if c.get("first_dynamic_t", -1) < 0:
            continue
        key = c["conflict_kind"], c["conflict_handle"]
        track = tracks.get((*key, d["frame"]))
        actor = predicted.get(key)
        t = c["first_dynamic_t"]
        if not track or not actor or not actor["modes"] or t <= 0:
            continue
        observed = interpolate_gt(*track, d["game_ms"] - start_ms + t * 1000)
        samples = actor["modes"][0]["samples"]
        if observed and samples and t <= samples[-1][0]:
            pred = interpolate_pred([PredSample(*s) for s in samples], t)
            c["conflict_prediction_error_m"] = math.hypot(observed[0]-pred.x, observed[1]-pred.y)
            c["predicted_xy"] = [pred.x, pred.y]
            c["observed_xy"] = observed[:2]
    if cmd.get("takeover", "none") != "none":
        reason = f"player driving (took over with {cmd['takeover'].replace('_', ' ')})"
    elif not cmd["override_accepted"]:
        reason = "physics override refused"
    elif cmd["guard"] != "none":
        reason = "wall sensor " + cmd["guard"]
    elif not chosen:
        reason = "no candidates: brake"
    elif d["status"] != "feasible":
        reason = "no feasible trajectory: brake (fallback withheld)"
    elif cmd["expired"]:
        reason = "plan expired: brake"
    else:
        reason = f"{chosen['label']} lowest feasible cost {chosen['cost_total']:.3f}"
        if cmd["brake"] > 0:
            reason += "; follower braking"
    d["reason"] = reason
    conflicts = Counter((c["conflict_kind"], c["conflict_handle"]) for c in candidates
                        if c.get("first_dynamic_t", -1) >= 0)
    if conflicts:
        (kind, handle), count = conflicts.most_common(1)[0]
        group = [c for c in candidates if (c["conflict_kind"], c["conflict_handle"]) == (kind, handle)]
        misses = [c["conflict_prediction_error_m"] for c in group if "conflict_prediction_error_m" in c]
        d["top_conflict"] = dict(actor="ped" if kind else "vehicle", handle=handle, count=count,
                                 first_s=min(c["first_dynamic_t"] for c in group),
                                 max_error_m=max(misses, default=None))
    d["rejections"] = dict(rejected)
    d["feasible_count"] = sum(not c["violations"] for c in candidates)
    if chosen and d["status"] == "feasible":
        farther = [(c["cost_total"], i) for i, c in enumerate(candidates)
                   if not c["violations"] and c["distance_m"] > chosen["distance_m"] + .5]
        if farther:
            cost, i = min(farther)
            deltas = {key[5:]: candidates[i][key] - value for key, value in chosen.items()
                      if key.startswith("cost_") and key != "cost_total"}
            d["farther_alternative"] = dict(index=i, extra_cost=cost-chosen["cost_total"],
                                             extra_travel_m=candidates[i]["distance_m"]-chosen["distance_m"],
                                             cost_deltas=deltas)


def import_log(path, root):
    run = path.stem
    reader = Reader(path.read_bytes(), run)
    event, trigger, worlds, routes, decisions = reader.read()
    out = root / run
    out.mkdir(parents=True, exist_ok=True)

    def write(name, value):
        rows = value if name.endswith(".jsonl") else [value]
        with (out / name).open("w", encoding="utf-8") as f:
            for row in rows:
                f.write(json.dumps(row, allow_nan=False, separators=(",", ":")) + "\n")

    scenario = "ask-for-ride/ride" if event == "ride" else "ask-for-ride/slowdown"
    summary = dict(run_id=run, scenario=scenario, verdict="CAPTURE", recording_version=reader.version,
                   event=event, trigger_frame=trigger["frame"], frames=len(worlds),
                   replan_ms=trigger["replan_ms"], arrival_m=trigger["arrival_m"], config=trigger["config"])
    write("profiles.json", reader.models)
    write("solids.json", dict(run_id=run, models=reader.solids, heights=reader.heights))
    write("links.json", {})
    write("roads.jsonl", reader.nodes)
    write("routes.jsonl", routes)
    write("world.jsonl", worlds)
    write("summary.json", summary)
    tracks = build_ground_truth_segments(list(Recording(out).snapshots()))
    timeline = []
    for d, w in zip(decisions, worlds):
        explain(d, tracks, worlds[0]["game_ms"])
        cmd = w["command"]
        cmd["reason"] = d["reason"]
        text = (f"{d['frame']:3} {d['relative_ms']/1000:+6.2f}s {cmd['speed_mps']:5.2f} m/s "
                f"target {cmd['target_mps']:5.2f} brake {cmd['brake']:.2f} | {d['reason']} | "
                f"{d['feasible_count']}/{len(d['candidates'])} feasible; rejected {d['rejections']}")
        if conflict := d.get("top_conflict"):
            text += (f" | {conflict['actor']} #{conflict['handle']} first conflict for {conflict['count']}"
                     f" at +{conflict['first_s']:.1f}s or later")
            if conflict["max_error_m"] is not None:
                text += f", max forecast miss {conflict['max_error_m']:.1f} m"
        if alt := d.get("farther_alternative"):
            costs = alt["cost_deltas"]
            key = max(costs, key=costs.get)
            text += (f" | #{alt['index']} travels +{alt['extra_travel_m']:.1f} m for +{alt['extra_cost']:.3f} cost"
                     f" (largest penalty: {key} {costs[key]:+.3f})")
        for tick in d["ticks"][1:]:
            if tick["guard"] != "none" and tick["guard"] != cmd["guard"]:
                text += f" | wall sensor {tick['guard']} after {tick['game_ms']-d['game_ms']} ms"
                break
        timeline.append(text)
    # A stop can already be clearing by the time the dwell threshold fires.
    braking = [d for d in decisions if -2000 <= d["relative_ms"] <= 0 and d["ticks"][0]["brake"] > 0]
    focus = max(braking, key=lambda d: d["ticks"][0]["brake"], default=trigger)
    summary["focus_frame"] = focus["frame"]
    summary["actual"] = f"{event} at frame {trigger['frame']}; frame {focus['frame']}: {focus['reason']}"
    if event == "ride":
        seconds = (decisions[-1]["ticks"][-1]["game_ms"] - worlds[0]["game_ms"]) / 1000
        summary["actual"] = f"ride: {len(worlds)} replans over {seconds:.2f} s"
    write("summary.json", summary)
    write("world.jsonl", worlds)
    write("decisions.jsonl", decisions)
    (out / "timeline.txt").write_text("\n".join(timeline) + "\n", encoding="utf-8")
    return out, summary


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("logs", nargs="*", type=Path, help="files or directories; default: %%TEMP%%/SelfDriving")
    parser.add_argument("--out", type=Path, default=Path("build/ride-incidents"))
    parser.add_argument("--view", action="store_true", help="also build a standalone paths.html per case")
    args = parser.parse_args()
    paths = args.logs or [Path(os.environ.get("TEMP", tempfile.gettempdir())) / "SelfDriving"]
    files = [p for path in paths for p in (sorted(path.glob("*.ride")) if path.is_dir() else [path])]
    if not files:
        parser.error("no .ride logs found")
    failed = False
    for path in files:
        try:
            out, summary = import_log(path, args.out)
            print(f"{out}: {summary['actual']}")
            if args.view:
                from .ride_world import viewer
                from .ride_paths import generator
                with generator() as generate:
                    print(viewer(out, summary, generate=generate))
        except (ValueError, KeyError, IndexError, OSError, struct.error) as exc:
            print(f"{path}: {exc}")
            failed = True
    return int(failed)


if __name__ == "__main__":
    raise SystemExit(main())
