"""Immutable inputs for offline Ask for Ride experiments. No game or recording dependencies."""
from dataclasses import dataclass
import math
from typing import NamedTuple


class Vec3(NamedTuple):
    x: float
    y: float
    z: float

    def __sub__(self, other):
        return Vec3(self.x - other.x, self.y - other.y, self.z - other.z)

    def dot(self, other):
        return self.x * other.x + self.y * other.y + self.z * other.z


@dataclass(frozen=True, slots=True)
class Pose:
    position: Vec3
    heading_rad: float
    right: Vec3
    forward: Vec3
    up: Vec3

    def world_point(self, local: Vec3) -> Vec3:
        """Local model axes: +X right, +Y forward, +Z up."""
        return Vec3(*(p + local.x * r + local.y * f + local.z * u
                      for p, r, f, u in zip(self.position, self.right, self.forward, self.up)))

    def local_vector(self, v: Vec3) -> Vec3:
        return Vec3(v.dot(self.right), v.dot(self.forward), v.dot(self.up))

    def local_point(self, p: Vec3) -> Vec3:
        return self.local_vector(p - self.position)


@dataclass(frozen=True, slots=True)
class Bounds:
    minimum: Vec3
    maximum: Vec3

    @property
    def size(self) -> Vec3:
        """Width, length and height. The model origin need not be the box center."""
        return self.maximum - self.minimum

    def corners(self, pose: Pose) -> tuple[Vec3, ...]:
        lo, hi = self.minimum, self.maximum
        return tuple(pose.world_point(Vec3(x, y, z)) for z in (lo.z, hi.z)
                     for x, y in ((lo.x, lo.y), (hi.x, lo.y), (hi.x, hi.y), (lo.x, hi.y)))


@dataclass(frozen=True, slots=True)
class Motion:
    pose: Pose
    velocity_mps: Vec3
    angular_velocity_rad_s: Vec3

    @property
    def speed_mps(self) -> float:
        return math.hypot(self.velocity_mps.x, self.velocity_mps.y)

    @property
    def body_velocity_mps(self) -> Vec3:
        """Signed lateral, forward and vertical speed in the vehicle's tilted frame."""
        return self.pose.local_vector(self.velocity_mps)


@dataclass(frozen=True, slots=True)
class Model:
    model_id: int
    name: str | None
    bounds: Bounds | None


@dataclass(frozen=True, slots=True)
class VehicleProfile(Model):
    subclass: int
    mass_kg: float
    wheelbase_m: float | None
    steering_lock_rad: float | None
    estimated_radius_m: float | None
    max_braking_mps2: float | None
    max_lateral_mps2: float | None
    traction_multiplier: float | None
    traction_loss: float | None
    traction_bias: float | None
    brake_coefficient: float | None
    brake_bias: float | None
    rear_axle_y_m: float | None = None
    drag_multiplier: float | None = None
    engine_acceleration: float | None = None
    engine_inertia: float | None = None
    max_velocity_mps: float | None = None
    max_reverse_velocity_mps: float | None = None
    drive_type: int | None = None
    gear_count: int | None = None
    boost_multiplier: int | None = None
    transmission_gears: tuple[tuple[float, float, float], ...] = ()


@dataclass(frozen=True, slots=True)
class NavigationHint:
    link: int
    lane: int
    anchor_xy: tuple[float, float] | None
    direction_xy: tuple[float, float] | None = None
    forward_lanes: int = 0
    opposite_lanes: int = 0
    median_half_width_m: float = 0.0


@dataclass(frozen=True, slots=True)
class Vehicle:
    handle: int
    profile: VehicleProfile
    motion: Motion
    steer_rad: float
    gas: float
    brake: float
    health: float
    has_driver: bool
    siren: bool
    status: int
    # Current and next, if observed. May be stale even with a driver.
    autopilot_hints: tuple[NavigationHint, ...]
    gear: int = -1
    transmission_inertia_ratio: float = 0.0
    transmission_accel_smooth: float = 1.0
    player_driven: bool = False


@dataclass(frozen=True, slots=True)
class Pedestrian:
    handle: int
    model: Model
    motion: Motion
    is_player: bool


@dataclass(frozen=True, slots=True)
class WorldObject:
    model: Model
    pose: Pose
    entity_type: int
    collision_enabled: bool
    velocity_mps: Vec3 | None
    # Local center, half extents, yaw and, once measured, height above the lowest and highest side.
    # None = no detailed collision model.
    solids: tuple[tuple[float, ...], ...] | None = None


@dataclass(frozen=True, slots=True)
class Lane:
    index: int
    direction: int  # +1 along the link, -1 against it
    anchor_xy: tuple[float, float]
    offset_m: float


@dataclass(frozen=True, slots=True)
class RoadLink:
    destination_id: int
    end: Vec3
    link_id: int
    length_m: float
    direction_xy: tuple[float, float] | None
    lanes: tuple[Lane, ...] | None  # None when no native lane counts were available

    @property
    def lane_counts(self) -> tuple[int, int] | None:
        if self.lanes is None:
            return None
        forward = sum(lane.direction == 1 for lane in self.lanes)
        return forward, len(self.lanes) - forward

    @property
    def flow(self) -> str | None:
        counts = self.lane_counts
        if not counts or not any(counts):
            return None
        forward, opposite = counts
        if not forward:
            return "opposite_only"
        return "two_way" if opposite else "one_way"


@dataclass(frozen=True, slots=True)
class Waypoint:
    node_id: int
    position: Vec3
    asset_flags: int
    class_hint: str | None
    traffic_level: int
    width_m: float | None
    speed_limit_mps: float | None
    exits: tuple[RoadLink, ...]

    @property
    def is_junction(self) -> bool:
        return len(self.exits) > 2

    def link_to(self, other: "Waypoint") -> RoadLink | None:
        return next((e for e in self.exits if e.destination_id == other.node_id), None)


@dataclass(frozen=True, slots=True)
class RoadMatch:
    segment_index: int  # index into the untrimmed recorded GPS list for this sample
    projected: Vec3
    fraction: float
    distance_xy_m: float
    lateral_m: float  # signed, positive right of route
    elevation_error_m: float


@dataclass(frozen=True, slots=True)
class RoadAhead:
    route_version: int  # original recording key, changes on GPS trim
    revision: int       # stable while the recorded route only loses a prefix
    target_xy: tuple[float, float]
    reach: float
    match: RoadMatch | None
    waypoints: tuple[Waypoint, ...]  # current segment start, then up to N destinations
    truncated: bool
    available_m: float | None

    @property
    def segments(self) -> tuple[RoadLink | None, ...]:
        return tuple(a.link_to(b) for a, b in zip(self.waypoints, self.waypoints[1:]))


@dataclass(frozen=True, slots=True)
class Route:
    version: int
    revision: int
    target_xy: tuple[float, float]
    reach: float
    nodes: tuple[Waypoint, ...]

    def project(self, pos: Vec3) -> RoadMatch | None:
        """Use the GPS TrimOnRoute search window and limits. Skip other decks entirely."""
        best = None
        for i in range(min(16, len(self.nodes) - 1)):
            start = self.nodes[i].position
            d = self.nodes[i + 1].position - start
            length = math.hypot(d.x, d.y)
            if length < .001:
                continue
            rel = pos - start
            fraction = min(1., max(0., (rel.x * d.x + rel.y * d.y) / (length * length)))
            point = Vec3(*(a + fraction * b for a, b in zip(start, d)))
            dz = pos.z - point.z
            distance = math.hypot(pos.x - point.x, pos.y - point.y)
            if abs(dz) > 3.5 or distance > 32:
                continue
            # Overlapping ramp segments can both pass the deck threshold.
            if best and (distance, abs(dz)) >= (best.distance_xy_m, abs(best.elevation_error_m)):
                continue
            lateral = (rel.x * d.y - rel.y * d.x) / length
            best = RoadMatch(i, point, fraction, distance, lateral, dz)
        return best

    def ahead(self, pos: Vec3, count: int) -> RoadAhead:
        if count < 1:
            raise ValueError("waypoint count must be positive")
        match = self.project(pos)
        start = match.segment_index if match else 0
        nodes = self.nodes[start:start + count + 1]
        distance = None
        if match:
            distance = math.dist(match.projected, nodes[1].position)
            distance += sum(math.dist(a.position, b.position) for a, b in zip(nodes[1:], nodes[2:]))
        return RoadAhead(self.version, self.revision, self.target_xy, self.reach, match, nodes,
                         start + len(nodes) < len(self.nodes), distance)


@dataclass(frozen=True, slots=True)
class Coverage:
    vehicles_m: float
    pedestrians_m: float
    objects_m: float
    objects_at_capacity: bool


@dataclass(frozen=True, slots=True)
class WorldSnapshot:
    run_id: str
    frame: int
    game_ms: int
    elapsed_ms: int
    delta_ms: int | None
    ego: Vehicle
    road: RoadAhead
    vehicles: tuple[Vehicle, ...]
    pedestrians: tuple[Pedestrian, ...]
    objects: tuple[WorldObject, ...]
    rays_m: tuple[float, ...] | None
    coverage: Coverage
