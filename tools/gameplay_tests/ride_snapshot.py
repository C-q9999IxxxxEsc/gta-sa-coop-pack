"""Replay a recorded Downtown ride as immutable snapshots, optionally exporting one frame."""
import argparse
from dataclasses import asdict, replace
import json
import math
from pathlib import Path

from .ride_model import (Bounds, Coverage, Lane, Model, Motion, NavigationHint, Pedestrian, Pose,
                         RoadAhead, RoadLink, RoadMatch, Route, Vec3, Vehicle, VehicleProfile, Waypoint,
                         WorldObject, WorldSnapshot)


def reject_nonfinite(value):
    raise ValueError(f"non-finite sample value: {value}")


def records(directory, filename, run):
    with (directory / filename).open(encoding="utf-8") as stream:
        for i, line in enumerate(stream, 1):
            row = json.loads(line, parse_constant=reject_nonfinite)
            if row["run_id"] != run:
                raise ValueError(f"{filename}:{i}: wrong run")
            yield row


def pose(row):
    heading = row["heading_rad"]
    if "forward" in row:
        right, forward, up = (Vec3(*row[key]) for key in ("right", "forward", "up"))
    else:
        # CPlaceable without a matrix: GTA heading is positive west from north.
        c, s = math.cos(heading), math.sin(heading)
        right, forward, up = Vec3(c, s, 0), Vec3(-s, c, 0), Vec3(0, 0, 1)
    return Pose(Vec3(*row["pos"]), heading, right, forward, up)


def object_pose(row):
    """Older recordings stretched the horizontal part of a tilted object's axes to length 1. Undo that."""
    result = pose(row)

    def restore(axis):
        if axis.x**2 + axis.y**2 + axis.z**2 < 1.001:
            return axis
        scale = max(0, 1 - axis.z**2)**.5
        return Vec3(axis.x*scale, axis.y*scale, axis.z)

    return replace(result, right=restore(result.right), forward=restore(result.forward))


def motion(row):
    return Motion(pose(row), Vec3(*row["vel_mps"]), Vec3(*row["turn_rad_s"]))


def model(row):
    bounds = None
    if row["bounds"] is not None:
        bounds = Bounds(*(Vec3(*v) for v in row["bounds"]))
        if min(bounds.size) < 0:
            raise ValueError(f"inverted bounds for model {row['model']}")
    if "subclass" not in row:
        return Model(row["model"], row["name"], bounds)
    gears = row.get("transmission_gears") or ()
    if (gears and (len(gears) != 6 or any(len(g) != 3 for g in gears))) or (
            row.get("gear_count") is not None and row["gear_count"] not in range(1, 6)):
        raise ValueError("invalid transmission gear table")
    lock = row.get("steering_lock_deg")
    rear = [p[1] for name, p in row.get("wheel_positions", {}).items()
            if name in ("wheel_rb_dummy", "wheel_lb_dummy", "wheel_rear")]
    return VehicleProfile(
        model_id=row["model"], name=row["name"], bounds=bounds, subclass=row["subclass"], mass_kg=row["mass_kg"],
        wheelbase_m=row.get("wheelbase_m"), steering_lock_rad=math.radians(lock) if lock is not None else None,
        estimated_radius_m=row.get("estimated_radius_m"),
        max_braking_mps2=row.get("max_braking_mps2", (row["brake_coefficient"] * 10000
                                                      if row.get("brake_coefficient") else None)),
        max_lateral_mps2=row.get("max_lateral_mps2"), traction_multiplier=row.get("traction_multiplier"),
        traction_loss=row.get("traction_loss"), traction_bias=row.get("traction_bias"),
        brake_coefficient=row.get("brake_coefficient"), brake_bias=row.get("brake_bias"),
        rear_axle_y_m=sum(rear)/len(rear) if rear else row.get("rear_axle_y_m"),
        drag_multiplier=row.get("drag_multiplier"), engine_acceleration=row.get("engine_acceleration"),
        engine_inertia=row.get("engine_inertia"), max_velocity_mps=row.get("max_velocity_mps"),
        max_reverse_velocity_mps=row.get("max_reverse_velocity_mps"), drive_type=row.get("drive_type"),
        gear_count=row.get("gear_count"), boost_multiplier=row.get("boost_multiplier"),
        transmission_gears=tuple(tuple(gear) for gear in gears))


def road_link(row):
    nav = row["navigation"]
    lanes = direction = None
    if nav:
        direction = tuple(nav["direction_xy"])
        lanes = tuple(Lane(lane["index"], lane["direction"], tuple(lane["center_xy"]), lane["offset_m"])
                      for lane in nav["lanes"])
    return RoadLink(row["to"], Vec3(*row["pos"]), row["link"], row["length_m"], direction, lanes)


def waypoint(row):
    return Waypoint(row["id"], Vec3(*row["pos"]), row["asset_flags"], row["class_hint"], row["traffic_level"],
                    row["road_width_m"], row["speed_limit_mps"], tuple(map(road_link, row["exits"])))


def routes(rows, nodes):
    """Keep the plan identity through prefix trims. Compare IDs, never float positions."""
    result = {}
    revision = 0
    previous_ids, previous_target = (), None
    for r in rows:
        target = tuple(r["target"])
        ids = tuple(p["id"] for p in r["nodes"])
        trimmed = bool(ids) and previous_ids[-len(ids):] == ids
        if target != previous_target or (ids != previous_ids and not trimmed):
            revision += 1
        previous_ids, previous_target = ids, target
        points = tuple(nodes[k] for k in ids)
        if any(math.dist(p["pos"], node.position) > .01 for p, node in zip(r["nodes"], points)):
            raise ValueError(f"GPS/road geometry mismatch for route {r['route']}")
        if r["route"] in result:
            raise ValueError(f"duplicate GPS version {r['route']}")
        result[r["route"]] = Route(r["route"], revision, target, r["reach"], points)
    return result


class Recording:
    """Load shared geometry once per run; each iteration reads world.jsonl from the start."""

    def __init__(self, directory):
        self.directory = Path(directory)

        def read(name):
            return json.loads((self.directory / name).read_text(encoding="utf-8"), parse_constant=reject_nonfinite)

        summary = read("summary.json")
        self.run_id = summary["run_id"]
        self.scenario = summary.get("scenario")
        self.incident = summary if self.scenario in ("ask-for-ride/slowdown", "ask-for-ride/ride") else None
        self.solids = {}
        if (self.directory / "solids.json").exists():
            parts = read("solids.json")
            if parts["run_id"] != self.run_id:
                raise ValueError("unrelated collision geometry")
            self.solids = {int(k): tuple(map(tuple, v)) for k, v in parts["models"].items()}
        self.profiles = {}
        for key, row in read("profiles.json").items():
            if row["run_id"] != self.run_id or row["model"] != int(key):
                raise ValueError(f"unrelated profile {key}")
            self.profiles[int(key)] = model(row)
        self.links = {}
        for k, v in read("links.json").items():
            if not v:
                continue
            anchor = tuple(v["anchor_xy"]) if v.get("anchor_xy") is not None else None
            direction = tuple(v["direction_xy"]) if v.get("direction_xy") is not None else None
            counts = v["raw_flags"][0] if v.get("raw_flags") else 0
            width = v.get("width_byte", 0) or 0
            self.links[int(k)] = (anchor, direction, counts & 7, (counts >> 3) & 7, width / 16.0)
        self.anchors = {k: v[0] for k, v in self.links.items() if v[0] is not None}
        with (self.directory / "roads.jsonl").open(encoding="utf-8") as stream:
            nodes = [waypoint(json.loads(line, parse_constant=reject_nonfinite)) for line in stream]
        self.nodes = {n.node_id: n for n in nodes}
        self.routes = routes(records(self.directory, "routes.jsonl", self.run_id), self.nodes)

    def vehicle(self, row):
        profile = model(row["profile"]) if "profile" in row else self.profiles[row["model"]]
        if not isinstance(profile, VehicleProfile):
            raise ValueError(f"missing vehicle profile for {row['model']}")
        hints = []
        if raw := row.get("autopilot_raw"):
            for prefix in ("", "next_"):
                link = raw[prefix + "link"]
                anchor, direction, fwd, opp, half_w = self.links.get(link, (None, None, 0, 0, 0.0))
                hints.append(NavigationHint(link, raw[prefix + "lane"], anchor, direction, fwd, opp, half_w))
        return Vehicle(row["id"], profile, motion(row), row["steer_rad"], row["gas"], row["brake"],
                       row["health"], bool(row["driver"]), bool(row["siren"]), row["status"], tuple(hints),
                       row.get("gear", -1), row.get("transmission_inertia_ratio", 0.0),
                        row.get("transmission_accel_smooth", 1.0))

    def snapshot(self, row, delta_ms=None, waypoints=20) -> WorldSnapshot:
        if row["version"] != 1 or row["run_id"] != self.run_id:
            raise ValueError("unrelated or unsupported capture")
        ego = self.vehicle(row["ego"])
        route = self.routes[row["route"]]
        if live := row.get("live_road"):
            # The live preview is already projected and trimmed. Re-projecting
            # can pick another deck or discard the lead-in to a sharp turn.
            m = live["match"]
            match = RoadMatch(m[0], Vec3(*m[1:4]), *m[4:]) if m else None
            road = RoadAhead(route.version, live["version"], route.target_xy, route.reach,
                             match, route.nodes, live["truncated"], live["available_m"])
        else:
            road = route.ahead(ego.motion.pose.position, waypoints)
        vehicles = tuple(map(self.vehicle, row["vehicles"]))
        peds = tuple(Pedestrian(p["id"], self.profiles[p["model"]], motion(p), bool(p["player"]))
                     for p in row["pedestrians"])
        objects = tuple(WorldObject(self.profiles[o["model"]], object_pose(o), o["type"], bool(o["collision"]),
                                    Vec3(*o["vel_mps"]) if "vel_mps" in o else None,
                                    self.solids.get(o["model"])) for o in row["objects"])
        coverage = row["coverage"]
        rays = row["command"].get("rays_m")
        return WorldSnapshot(
            self.run_id, row["frame"], row["game_ms"], row["elapsed_ms"], delta_ms,
            ego, road, vehicles, peds, objects, tuple(rays) if rays is not None else None,
            Coverage(coverage["vehicles_m"], coverage["pedestrians_m"], coverage["objects_m"],
                     bool(coverage["objects_at_capacity"])))

    def observations(self, waypoints=20):
        """Pair each snapshot with the old driver's command for the diagnostic viewer only."""
        previous = None
        for i, row in enumerate(records(self.directory, "world.jsonl", self.run_id)):
            t = row["elapsed_ms"]
            if row["frame"] != i or (previous is not None and t <= previous):
                raise ValueError(f"out-of-order sample at frame {i}")
            yield self.snapshot(row, None if previous is None else t - previous, waypoints), row["command"]
            previous = t

    def snapshots(self, waypoints=20):
        for snapshot, _ in self.observations(waypoints):
            yield snapshot


def export(snapshot):
    """Self-contained JSON with derived dimensions, speeds and lane counts for inspection."""
    result = asdict(snapshot)
    for vehicle, data in zip((snapshot.ego, *snapshot.vehicles), (result["ego"], *result["vehicles"])):
        data["motion"].update(speed_mps=vehicle.motion.speed_mps, body_velocity_mps=vehicle.motion.body_velocity_mps)
        if bounds := vehicle.profile.bounds:
            width, length, height = bounds.size
            data["profile"].update(width_m=width, length_m=length, height_m=height)
    for node, data in zip(snapshot.road.waypoints, result["road"]["waypoints"]):
        for link, entry in zip(node.exits, data["exits"]):
            entry.update(lane_counts=link.lane_counts, flow=link.flow)
    return result


def replay(directory, waypoints=20, frame=None):
    recording = Recording(directory)
    count = matched = missing_route = unknown_segments = 0
    revisions = set()
    for snapshot in recording.snapshots(waypoints):
        count += 1
        road = snapshot.road
        if road.waypoints:
            revisions.add(road.revision)
        else:
            missing_route += 1
        matched += road.match is not None
        unknown_segments += sum(s is None or s.lanes is None for s in road.segments)
        if snapshot.frame == frame:
            path = recording.directory / f"snapshot-{frame}.json"
            path.write_text(json.dumps(export(snapshot), indent=2, allow_nan=False) + "\n", encoding="utf-8")
    if not count or (frame is not None and not 0 <= frame < count):
        raise ValueError(f"no such frame in recording ({count} frames)")
    return dict(run_id=recording.run_id, frames=count, route_revisions=len(revisions), matched=matched,
                no_route=missing_route, unmatched=count - matched - missing_route,
                segments_without_lanes=unknown_segments)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run", type=Path)
    parser.add_argument("--waypoints", type=int, default=20, help="maximum future GPS nodes beyond the segment start")
    parser.add_argument("--frame", type=int, help="write snapshot-N.json for a zero-based frame")
    args = parser.parse_args()
    try:
        print(json.dumps(replay(args.run, args.waypoints, args.frame), indent=2))
    except (ValueError, KeyError, OSError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
