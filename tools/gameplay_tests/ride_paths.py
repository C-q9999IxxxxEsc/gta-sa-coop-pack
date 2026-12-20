"""Transport immutable snapshots to an optimized native generator for offline experiments."""
from base64 import b64encode
from contextlib import contextmanager
from dataclasses import dataclass
import math
from pathlib import Path
import struct
import subprocess

from .ride_model import WorldSnapshot


@dataclass(frozen=True)
class Overrides:
    # Absent fields use the defaults from path_generation.h.
    preview_seconds: float | None = None
    min_preview_m: float | None = None
    max_preview_m: float | None = None
    spacing_m: float | None = None
    lateral_step_m: float | None = None
    transition_m: tuple[float | None, ...] = (None, None, None)
    steer_rate_rad_s: float | None = None
    turn_degrees: tuple[float | None, ...] = (None,) * 4
    shift_degrees: tuple[float | None, ...] = (None,) * 2
    avoid_degrees: float | None = None
    clearance_m: float | None = None
    roadside_m: float | None = None
    local_preview_m: float | None = None

    def values(self):
        if len(self.transition_m) != 3:
            raise ValueError("expected three transition distances")
        if len(self.turn_degrees) != 4 or len(self.shift_degrees) != 2:
            raise ValueError("expected four turn angles and two shift angles")
        angles = (*self.turn_degrees, *self.shift_degrees, self.avoid_degrees)
        if any(a is not None and a > 180 for a in angles):
            raise ValueError("angles cannot exceed 180 degrees")
        values = (self.preview_seconds, self.min_preview_m, self.max_preview_m, self.spacing_m,
                  self.lateral_step_m, *self.transition_m, self.steer_rate_rad_s, *angles, self.clearance_m)
        if any(v is not None and (not math.isfinite(v) or v <= 0) for v in (*values, self.local_preview_m)):
            raise ValueError("generation parameters must be finite and positive")
        if self.roadside_m is not None and not 0 <= self.roadside_m <= 20:
            raise ValueError("roadside_m must be in [0, 20]")
        if self.spacing_m is not None and not .05 <= self.spacing_m <= 5:
            raise ValueError("spacing_m must be in [0.05, 5]")
        if (self.min_preview_m or 30) > (self.max_preview_m or 120) or (self.max_preview_m or 120) > 500:
            raise ValueError("expected min_preview_m <= max_preview_m <= 500")
        return (*values, self.roadside_m, self.local_preview_m)


def encode(s: WorldSnapshot, config=Overrides(), *, spline=False, local=False):
    """Version 4 packet. Keep this field order in sync with Reader in ride_paths.cpp."""
    data = bytearray()

    def put(fmt, *args):
        data.extend(struct.pack("<" + fmt, *args))

    def optional(value, fmt):
        put("?", value is not None)
        if value is not None:
            put(fmt, *(value if isinstance(value, tuple) else (value,)))

    def text(value):
        raw = (value or "").encode()
        put("I", len(raw))
        data.extend(raw)

    def shape(m):
        put("i", m.model_id)
        text(m.name)
        optional((*m.bounds.minimum, *m.bounds.maximum) if m.bounds else None, "6f")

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
        for value in (p.wheelbase_m, p.steering_lock_rad, p.estimated_radius_m, p.max_braking_mps2,
                      p.max_lateral_mps2, p.traction_multiplier, p.traction_loss, p.traction_bias,
                      p.brake_coefficient, p.brake_bias, p.rear_axle_y_m):
            optional(value, "f")
        motion(v.motion)
        put("4f??iI", v.steer_rad, v.gas, v.brake, v.health, v.has_driver, v.siren, v.status, len(v.autopilot_hints))
        for h in v.autopilot_hints:
            put("ii", h.link, h.lane)
            optional(h.anchor_xy, "2f")
            optional(h.direction_xy, "2f")
            put("iif", h.forward_lanes, h.opposite_lanes, h.median_half_width_m)

    put("IB", 4, 2 if local else int(spline))
    for value in config.values():
        optional(value, "f")
    text(s.run_id)
    put("III", s.frame, s.game_ms, s.elapsed_ms)
    optional(s.delta_ms, "I")
    car(s.ego)
    r, m = s.road, s.road.match
    put("II3f?", r.route_version, r.revision, *r.target_xy, r.reach, m is not None)
    if m:
        put("I7f", m.segment_index, *m.projected, m.fraction, m.distance_xy_m, m.lateral_m, m.elevation_error_m)
    put("I", len(r.waypoints))
    for node in r.waypoints:
        put("I3fI", node.node_id, *node.position, node.asset_flags)
        text(node.class_hint)
        put("i", node.traffic_level)
        optional(node.width_m, "f")
        optional(node.speed_limit_mps, "f")
        put("I", len(node.exits))
        for link in node.exits:
            put("I3fif", link.destination_id, *link.end, link.link_id, link.length_m)
            optional(link.direction_xy, "2f")
            put("?", link.lanes is not None)
            if link.lanes is not None:
                put("I", len(link.lanes))
                for lane in link.lanes:
                    put("ii3f", lane.index, lane.direction, *lane.anchor_xy, lane.offset_m)
    put("?", r.truncated)
    optional(r.available_m, "f")
    put("I", len(s.vehicles))
    for v in s.vehicles:
        car(v)
    put("I", len(s.pedestrians))
    for ped in s.pedestrians:
        put("i", ped.handle)
        shape(ped.model)
        motion(ped.motion)
        put("?", ped.is_player)
    put("I", len(s.objects))
    for obj in s.objects:
        shape(obj.model)
        pose(obj.pose)
        put("i?", obj.entity_type, obj.collision_enabled)
        optional(obj.velocity_mps, "3f")
        put("?", local and obj.solids is not None)
        if local and obj.solids is not None:
            put("I", len(obj.solids))
            for part in obj.solids:
                put("7f", *part)
    optional(s.rays_m, "7f")
    c = s.coverage
    put("3f?", c.vehicles_m, c.pedestrians_m, c.objects_m, c.objects_at_capacity)
    return struct.pack("<I", len(data)) + data


@dataclass(frozen=True)
class Candidate:
    family: int
    maneuver: int
    lane: int
    step: int
    variant: int
    offset: float
    transition: float
    peak: float
    fixed_gap: float
    traffic_gap: float
    occupied: bool
    samples: bytes  # float32 XYZ, heading, signed curvature, distance

    def points(self):
        return struct.iter_unpack("<6f", self.samples)

    def overlay(self, origin):
        # Compact only the plan view; native samples remain available at full precision.
        xyh = bytearray()
        for x, y, _, heading, _, distance in self.points():
            xyh.extend(struct.pack("<3h", round((x-origin.x)*50), round((y-origin.y)*50), round(heading*10000)))
        common = dict(peak=self.peak, length=distance, xyh=b64encode(xyh).decode())
        if self.family:
            family = ("lane", "straighten", "turn", "shift", "avoid", "follow", "bypass", "stop")[self.family]
            if self.family >= 5:
                common.update(offset=self.offset, fixedGap=self.fixed_gap, trafficGap=self.traffic_gap,
                              occupied=self.occupied)
            return dict(id=f"{family}:{self.maneuver}", family=family, maneuver=self.maneuver, **common)
        return dict(id=f"{self.lane}:{self.step}:{self.variant}", lane=self.lane, offset=self.offset,
                    transition=self.transition, **common)


@contextmanager
def generator(source: Path | None = None):
    """Swap in any .cpp implementing GeneratePaths. Compile once per experiment."""
    from . import native
    mod = native.ROOT / "modpack/mods/ask-for-ride"
    implementation = source.resolve() if source else mod / "path_generation.cpp"
    binary = native.compile_cached("ride_paths" + ("_comparison" if source else ""),
                                   [native.HERE / "ride_paths.cpp", implementation, mod / "spline_paths.cpp",
                                    mod / "local_paths.cpp"],
                                   [mod], optimized=True)
    with subprocess.Popen([binary], stdin=subprocess.PIPE, stdout=subprocess.PIPE) as proc:
        def read(fmt):
            raw = proc.stdout.read(struct.calcsize("<" + fmt))
            if len(raw) != struct.calcsize("<" + fmt):
                raise RuntimeError("native path generator closed the pipe")
            return struct.unpack("<" + fmt, raw)

        def generate(snapshot, config=Overrides(), *, spline=False, local=False):
            proc.stdin.write(encode(snapshot, config, spline=spline, local=local))
            proc.stdin.flush()
            frame, micros, count = read("IfI")
            if frame != snapshot.frame:
                raise RuntimeError("native path response out of order")
            paths = []
            for _ in range(count):
                *fields, n = read("5i5f?I")
                samples = proc.stdout.read(24*n)
                if n < 2 or len(samples) != 24*n:
                    raise RuntimeError("incomplete path")
                paths.append(Candidate(*fields, samples))
            if local:
                nodes, edges, obstacles = read("3I")
                debug = dict(nodes=[(round(x, 2), round(y, 2), status) for x, y, status in
                                    (read("ffi") for _ in range(nodes))],
                             edges=[read("3i") for _ in range(edges)],
                             solids=[tuple(round(n, 3) for n in (x, y, w, h, angle))
                                     for x, y, _, w, h, _, angle in (read("7f") for _ in range(obstacles))])
                return tuple(paths), micros, debug
            return tuple(paths), micros

        yield generate
