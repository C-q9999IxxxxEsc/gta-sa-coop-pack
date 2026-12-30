"""Pass conditions for recorded incidents, applied to simulated drives and to single replanned decisions.

Contacts after the first have no physical response in the simulator, so only the first one of a drive is evidence.
"""
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass, replace
import math

from .ride_planner import rides
from .ride_sim import run_simulation
from .ride_trajectories import run_batch
from .ride_tune import OVERLAP_M, progress, separation, shipped

# A support whose top ends just under the road. Cars drive over it, but without heights above the ground
# (ride_ground.py) the planner takes it for a wall.
FALSE_WALL = 10754, (-1830., -40.), 60.
LEVEL_M = 3.0             # height difference of actors on another level, as in the simulator's audit
PEDESTRIAN = 0., 0., .35, .35


@dataclass(frozen=True)
class Contact:
    what: str
    t: float              # seconds on the recording's clock
    speed_mps: float
    depth_m: float

    def __str__(self):
        return f"{self.what} at {self.t:.1f} s, {self.speed_mps:.0f} m/s, {self.depth_m:.2f} m deep"


def tuning():
    """Shipped planner settings. The target speed stays as recorded: a ride can start before it switches to hurry."""
    settings = shipped()
    del settings["trajectory"]["desiredSpeedMps"]
    return settings


def without_false_wall(snapshots):
    model, centre, radius = FALSE_WALL
    return [replace(s, objects=tuple(o for o in s.objects if o.model.model_id != model or
                                     math.dist(o.pose.position[:2], centre) > radius)) for s in snapshots]


def footprints(snapshots):
    """model -> (centre x, centre y, half width, half length)"""
    out = {}
    for s in snapshots:
        for m in (s.ego.profile, *(v.profile for v in s.vehicles), *(p.model for p in s.pedestrians)):
            if m.bounds and m.model_id not in out:
                (x0, y0, _), (x1, y1, _) = m.bounds.minimum, m.bounds.maximum
                out[m.model_id] = (x0+x1)/2, (y0+y1)/2, (x1-x0)/2, (y1-y0)/2
    return out


def turn(a, b):
    """Smallest angle between two headings."""
    return abs((a - b + math.pi) % (2*math.pi) - math.pi)


def heading(a, b):
    return math.atan2(a[0] - b[0], b[1] - a[1])


@dataclass(frozen=True)
class Drive:
    recording: object
    snapshots: list       # from the start of the drive
    steps: tuple
    boxes: dict

    @property
    def begin(self):
        return self.snapshots[0].elapsed_ms / 1000

    def observed(self):
        """Each step with the latest recorded snapshot."""
        k = 0
        for step in self.steps:
            while (k + 1 < len(self.snapshots) and
                   self.snapshots[k+1].elapsed_ms <= self.snapshots[0].elapsed_ms + step.t_sec*1000 + 1):
                k += 1
            yield step, self.snapshots[k]

    def contact(self, seconds=math.inf):
        """First contact that we cause. Skips actors touching us at the start and faster cars hitting our rear."""
        ego = self.boxes[self.snapshots[0].ego.profile.model_id]
        touching = None
        for s in self.steps:
            if s.t_sec > seconds:
                break
            now = {}
            if s.collision_flags & 1:
                now["scenery"] = -s.min_static_gap_m
            fx, fy = -math.sin(s.heading_rad), math.cos(s.heading_rad)
            for kind, actors in (("car", s.vehicles), ("pedestrian", s.pedestrians)):
                for model, handle, x, y, z, h, vx, vy in actors:
                    if abs(z - s.z) > LEVEL_M or math.dist((x, y), (s.x, s.y)) > 25:
                        continue
                    box = self.boxes.get(model, PEDESTRIAN)
                    gap, _ = separation((ego, s.x, s.y, s.heading_rad), (box, x, y, h))
                    behind = (x - s.x)*fx + (y - s.y)*fy < -1.2 and vx*fx + vy*fy > s.speed_mps + 1
                    if gap < -OVERLAP_M and not (kind == "car" and behind):
                        now[f"{kind} #{handle}"] = -gap
            if touching is None:
                touching = set(now)
            touching &= set(now)
            if new := {k: v for k, v in now.items() if k not in touching}:
                what = max(new, key=new.get)
                return Contact(what, self.begin + s.t_sec, s.speed_mps, new[what])
        return None

    def over_centre(self):
        """Longest time in seconds, and when it began, more than 1 m past the centre line of a two-way road.

        Turning through a junction and overtaking do not count: the car must point along the road within 15
        degrees, with no bend over 25 degrees within 15 m and no car in our own lane from 12 m behind to 45 m ahead.
        """
        best, since, history = (0., None), None, []
        for s, snap in self.observed():
            wrong = False
            nodes = self.recording.routes[snap.road.route_version].nodes[:80]
            near = min(((*_across(a.position, b.position, s), i) for i, (a, b) in enumerate(zip(nodes, nodes[1:]))),
                       default=None)
            if near and near[0] < 30:
                _, along, side, i = near
                a, b = nodes[i], nodes[i+1]
                road = heading(a.position, b.position)
                here = s.x, s.y
                history = [(p, h) for p, h in history if math.dist(p, here) < 15] + [(here, road)]
                bend = any(turn(h, road) > math.radians(25) for _, h in history)
                ahead, j = math.dist(a.position[:2], b.position[:2]) - along, i + 1
                while ahead < 15 and j + 1 < len(nodes):
                    p, q = nodes[j].position, nodes[j+1].position
                    bend |= turn(heading(p, q), road) > math.radians(25)
                    ahead += math.dist(p[:2], q[:2])
                    j += 1
                link = a.link_to(b)
                two_way = bool(link and link.lanes) and any(lane.direction < 0 for lane in link.lanes)
                wrong = (two_way and side < -1 and s.speed_mps > 5 and not bend and
                         turn(s.heading_rad, road) < math.radians(15) and not self._car_in_lane(s, road, side))
            if wrong:
                since = s.t_sec if since is None else since
                best = max(best, (s.t_sec - since, self.begin + since), key=lambda r: r[0])
            else:
                since = None
        return best

    @staticmethod
    def _car_in_lane(s, road, side):
        c, n = math.cos(road), math.sin(road)
        for _, _, x, y, z, *_ in s.vehicles:
            dx, dy = x - s.x, y - s.y
            if abs(z - s.z) < 8 and -12 < dy*c - dx*n < 45 and .3 < side + dx*c + dy*n < 5:
                return True
        return False

    def off_route(self):
        """(time, angle in degrees between the car and the route, speed) for every step near a known route."""
        for s, snap in self.observed():
            points = [w.position for w in snap.road.waypoints]
            if len(points) > 1:
                i = min(range(len(points) - 1), key=lambda i: math.dist(points[i][:2], (s.x, s.y)))
                yield s.t_sec, math.degrees(turn(heading(points[i], points[i+1]), s.heading_rad)), s.speed_mps

    def reach(self, seconds):
        """Farthest distance from the start within this time."""
        first = self.steps[0]
        return max(math.dist((s.x, s.y), (first.x, first.y)) for s in self.steps if s.t_sec <= seconds)

    def progress(self):
        """Metres along the first route: ours and the recorded driver's."""
        line = [n.position[:2] for n in self.recording.routes[self.snapshots[0].road.route_version].nodes]
        at = [progress(line, xy) for xy in ((self.steps[0].x, self.steps[0].y), (self.steps[-1].x, self.steps[-1].y),
                                            self.snapshots[-1].ego.motion.pose.position[:2])]
        return at[1] - at[0], at[2] - at[0]


def _across(a, b, s):
    """Distance to a road segment, position along it, and side of its line (+ right)."""
    dx, dy = b[0] - a[0], b[1] - a[1]
    length = max(math.hypot(dx, dy), 1e-3)
    along = min(length, max(0., ((s.x-a[0])*dx + (s.y-a[1])*dy) / length))
    return (math.hypot(s.x - a[0] - along*dx/length, s.y - a[1] - along*dy/length), along,
            ((s.x-a[0])*dy - (s.y-a[1])*dx) / length)


def nearest(snapshots, second):
    """Index of the snapshot at this time on the recording's clock."""
    i = min(range(len(snapshots)), key=lambda i: abs(snapshots[i].elapsed_ms/1000 - second))
    if abs(snapshots[i].elapsed_ms/1000 - second) > .1:
        raise ValueError(f"no snapshot at {second:.2f} s")
    return i


def drive(recording, starts):
    """Simulate from each start to the end of the clip, with full steering and yielding traffic."""
    snapshots = list(recording.snapshots())
    boxes, settings = footprints(snapshots), tuning()
    exe = rides()  # once: parallel drives must not build it together

    def one(second):
        window = snapshots[nearest(snapshots, second):]
        return Drive(recording, window, run_simulation(recording, window, config_overrides=settings, exe=exe).steps, boxes)

    with ThreadPoolExecutor(4) as pool:
        return dict(zip(starts, pool.map(one, starts)))


def track(snapshots, handle):
    """Where a recorded car really was: (time, x, y, heading)."""
    return [(s.elapsed_ms/1000, *v.motion.pose.position[:2], v.motion.pose.heading_rad)
            for s in snapshots for v in s.vehicles if v.handle == handle]


def _pose(path, t):
    for a, b in zip(path, path[1:]):
        if a[0] - 1e-6 <= t <= b[0] + 1e-6 and b[0] - a[0] < .4:
            u = (t - a[0]) / (b[0] - a[0])
            return a[1] + u*(b[1]-a[1]), a[2] + u*(b[2]-a[2]), a[3] + u*((b[3]-a[3]+math.pi) % (2*math.pi) - math.pi)
    return None


def planned_hit(candidate, begin, path, ego, box, limit=3.):
    """Seconds until this plan overlaps the car's real position, or None."""
    points = [(p[0], p[1], p[2], p[4]) for p in candidate.points()]
    for k in range(2*len(points) - 2):  # the samples and halfway between them
        t = points[k//2][0] + (k % 2)*(points[k//2+1][0] - points[k//2][0])/2
        if t > limit:
            break
        car = _pose(path, begin + t)
        if car and separation((ego, *_pose(points, t)), (box, *car))[0] < -OVERLAP_M:
            return t
    return None


@dataclass(frozen=True)
class Decision:
    t: float              # seconds on the recording's clock
    hit: float | None     # when the chosen plan meets the car's real position
    clear: int            # candidates that never do
    candidates: int


def decisions(recording, handle, start, end):
    """Replan on the recorded poses, with planner history from the start of the clip, and compare with what happened."""
    snapshots = list(recording.snapshots())
    boxes, path = footprints(snapshots), track(snapshots, handle)
    model = next(v.profile.model_id for s in snapshots for v in s.vehicles if v.handle == handle)
    ego = boxes[snapshots[0].ego.profile.model_id]
    out = []
    for s, plan in zip(snapshots, run_batch(snapshots, recording=recording, config_overrides=tuning())):
        t = s.elapsed_ms / 1000
        if start <= t <= end:
            hits = [planned_hit(c, t, path, ego, boxes[model]) for c in plan.candidates]
            out.append(Decision(t, hits[plan.selected] if plan.selected >= 0 else None, hits.count(None), len(hits)))
    return out


def lost_options(recording):
    """(time, candidates, candidates without the false wall) for every replan in the clip."""
    snapshots = list(recording.snapshots())
    plans = [run_batch(s, recording=recording, config_overrides=tuning())
             for s in (snapshots, without_false_wall(snapshots))]
    return [(s.elapsed_ms/1000, len(a.candidates), len(b.candidates)) for s, a, b in zip(snapshots, *plans)]
