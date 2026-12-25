"""Compare planner settings over many short closed-loop windows cut from recordings.

One full drive is chaotic: a small change can meet a different gap in traffic. This cuts every
recording into windows, starts each at the recorded pose and speed, and compares settings on the
same windows. Whole recordings are held out, because neighbouring windows share their traffic.
"""
import argparse
from bisect import bisect_right
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass, replace
import hashlib
import json
import math
import os
from pathlib import Path
import pickle
import random
import statistics
import struct
import subprocess

from .ride_packet import RidePacket
from .ride_planner import CONFIG_FIELDS, merge_config_overrides, write_schedule
from .ride_predict import MODELS
from .ride_sim import (SIM_MODES, collect_static_objects, recorded_clock, route_schedule,
                       select_primary_route, sim_exe, TRAFFIC_MODES)
from .ride_snapshot import Recording

STEP = struct.Struct("<9f5B6fH")
TAIL = struct.Struct("<IIfI?")
ACTOR = struct.Struct("<ii6f")
CACHE_VERSION = 6
OVERLAP_M = 0.05    # same as the simulator's audit
SOLID_M = 0.15      # shallower contacts are scrapes: the boxes are a little larger than the cars
SWING_M = 2.0       # sideways travel that counts as a swing
SWING_MPS = 1.0     # slower sideways movement is drift
BEND_RAD = math.radians(20)  # road turning more than this around the car: sideways travel means nothing there
PLAN_AHEAD_SEC = 1.5
PLAN_JUMP_M = 1.5


def shipped():
    """Settings the INI ships, as overrides. Imported rides otherwise keep the settings they were made with."""
    from .native import ROOT
    values = {}
    for line in (ROOT / "modpack/mods/self-driving/SelfDriving.ini").read_text(encoding="utf-8").splitlines():
        if "=" in line and not line.lstrip().startswith(";"):
            key, value = line.split("=", 1)
            values[key.strip()] = value.strip()
    f = lambda key: float(values[key])
    b = lambda key: values[key] == "1"
    return {
        "path": dict(previewSeconds=f("HorizonSeconds"), roadsideM=f("RoadsideSearchMeters"), localPreviewM=56.0,
                     roadsideCandidateOffsetM=f("RoadsideCandidateOffsetMeters")),
        "prediction": dict(horizonSec=max(3.0, f("HorizonSeconds")), dtSec=0.2, maxRangeM=f("PredictionRangeMeters"),
                           forecastStops=b("ForecastStops"), forecastTurns=b("ForecastTurns")),
        "trajectory": dict(
            horizonSec=f("HorizonSeconds"), dtSec=0.1, desiredSpeedMps=f("HurrySpeedMps"),
            comfortLatAccelMps2=f("MaxLateralAccelMps2"), maxLatAccelMps2=max(11.0, f("MaxLateralAccelMps2")),
            comfortBrakeMps2=9.5, emergencyBrakeMps2=14.0, maxAccelMps2=f("MaxAccelerationMps2"),
            hardVehicleMarginM=f("HardVehicleMarginMeters"), hardPedMarginM=f("HardPedMarginMeters"),
            hardPredictedCollisions=b("HardPredictedCollisions"), hardStaticObstacles=b("HardStaticObstacles"),
            hardTrackingCutoff=b("HardTrackingCutoff"), maxTrackingErrorM=3.0,
            previousTailPenalty=f("PreviousTailPenalty"), wLane=f("LaneCenteringWeight"),
            wOpposingLane=f("OpposingLaneWeight"),
            softDynamicBufferM=f("DynamicRiskBufferMeters"), wDynamicRisk=f("DynamicRiskWeight"),
            wComfort=f("ComfortWeight"), wSpeed=f("SpeedWeight"), wProgress=f("ProgressWeight"),
            wStaticBuffer=f("StaticBufferWeight")),
        "follow": dict(crossTrackGain=f("FollowCrossTrackGain"), headingGain=f("FollowHeadingGain"),
                       speedKp=f("FollowSpeedKp")),
    }


def dotted(settings):
    """{"trajectory.wLane": 1} -> {"trajectory": {"wLane": 1}}; nested input passes through."""
    out = {}
    for key, value in settings.items():
        if isinstance(value, dict):
            out.setdefault(key, {}).update(value)
        else:
            section, name = key.split(".", 1)
            out.setdefault(section, {})[name] = value
    return out


@dataclass(frozen=True)
class Window:
    run: str
    start: int
    seconds: float
    incident: bool
    replan_ms: int
    arrival_m: float
    clock: tuple
    body: bytes      # everything after the settings
    route: tuple     # xy of the route the car starts on
    target: tuple
    recorded_m: float  # progress of the driver in the recording
    boxes: dict        # model -> (centre x, centre y, half width, half length)
    key: str


def progress(route, xy):
    """Distance along the route of the nearest point."""
    best, s = (1e9, 0.0), 0.0
    for a, b in zip(route, route[1:]):
        dx, dy = b[0] - a[0], b[1] - a[1]
        length = math.hypot(dx, dy)
        if length < .01:
            continue
        t = min(1.0, max(0.0, ((xy[0]-a[0])*dx + (xy[1]-a[1])*dy) / length**2))
        best = min(best, (math.hypot(xy[0]-a[0]-t*dx, xy[1]-a[1]-t*dy), s + t*length))
        s += length
    return best[1]


def sideways(route, track, lanes=None):
    """(time, sideways position, straight) of the car, + right, with bends and lane geometry left out.

    straight is false in bends, while turning round and off the route, where the position is held.
    track holds (time, x, y, heading) and lanes the offset from the lane centre, or None where unknown.
    Only movement across the road that also changes the offset counts, so neither following a shifted
    lane nor a lane starting elsewhere adds anything. The offset wraps when the nearest lane changes.
    """
    at, points = [0.0], [route[0]]
    for p in route[1:]:
        length = math.dist(points[-1], p)
        if length >= .01:
            at.append(at[-1] + length)
            points.append(p)
    if len(points) < 2:
        return [(row[0], 0.0, False) for row in track]

    def point(s):
        i = min(max(bisect_right(at, s) - 1, 0), len(at) - 2)
        t = (s - at[i]) / (at[i+1] - at[i])  # beyond an end, extend its segment
        return tuple(a + t * (b - a) for a, b in zip(points[i], points[i+1]))

    def direction(a, b):
        (x0, y0), (x1, y1) = point(a), point(b)
        return math.atan2(y1 - y0, x1 - x0)

    def nearest(xy, start, end):
        """Search only near the last position: the route can pass close to itself."""
        best = (1e9, start)
        for i in range(max(0, bisect_right(at, start) - 1), min(len(points) - 1, bisect_right(at, end))):
            (x0, y0), (x1, y1), length = points[i], points[i+1], at[i+1] - at[i]
            u = min(length, max(0.0, ((xy[0]-x0)*(x1-x0) + (xy[1]-y0)*(y1-y0)) / length))
            best = min(best, (math.hypot(xy[0]-x0-u*(x1-x0)/length, xy[1]-y0-u*(y1-y0)/length), at[i] + u))
        return best[1]

    out, y, s = [(track[0][0], 0.0, False)], 0.0, progress(points, track[0][1:3])
    for i, (a, b) in enumerate(zip(track, track[1:])):
        axis = direction(s - 8, s + 8)
        dx, dy = b[1] - a[1], b[2] - a[2]
        turn = (direction(s + 5, s + 20) - direction(s - 20, s - 5) + math.pi) % (2*math.pi) - math.pi
        along = -math.sin(a[3]) * math.cos(axis) + math.cos(a[3]) * math.sin(axis)
        # Turning round is not weaving either, and past the ends of the route there is no road to compare with.
        straight = 0 < s < at[-1] and abs(turn) < BEND_RAD and along > .7
        if straight:
            step = dx * math.sin(axis) - dy * math.cos(axis)
            if lanes and None not in lanes[i:i+2]:
                change = lanes[i+1] - lanes[i]
                if abs(change - step) < 1:
                    step = 0.0 if change * step <= 0 else min(step, change, key=abs)
            y += step
        s = nearest(b[1:3], s - math.hypot(dx, dy) - 5, s + math.hypot(dx, dy) + 15)
        out.append((b[0], y, straight))
    return out


def swings(path):
    """Sideways movements of SWING_M or more in one direction: start, end and signed size.

    The times leave out the first and last tenth, so driving straight before or after is not included.
    Slower movements than SWING_MPS are drift.
    """
    out, low, high, side = [], path[0], path[0], 0
    for now in path:
        if side >= 0 and now[1] > high[1]:
            high = now
        if side <= 0 and now[1] < low[1]:
            low = now
        if side > 0 and high[1] - now[1] >= SWING_M:
            out.append((low, high))
            side, low = -1, now
        elif side < 0 and now[1] - low[1] >= SWING_M:
            out.append((high, low))
            side, high = 1, now
        elif not side and now[1] - low[1] >= SWING_M:
            side, high = 1, now
        elif not side and high[1] - now[1] >= SWING_M:
            side, low = -1, now
    if side:
        out.append((low, high) if side > 0 else (high, low))
    found = []
    for a, b in out:
        size = b[1] - a[1]
        inside = [(t, (y - a[1]) / size) for t, y, _ in path if a[0] <= t <= b[0]]
        start = max(t for t, part in inside if part <= .1)
        end = min(t for t, part in inside if part >= .9 and t >= start)
        if .8 * abs(size) >= SWING_MPS * (end - start):
            found.append(dict(t=round(start, 2), end=round(end, 2), m=round(size, 1)))
    return found


def plan_jump(old, new, dt):
    """How far the planned position PLAN_AHEAD_SEC from now moved off the previous plan's path.

    Measured to the path and not the old position in time, so a change of speed alone does not count.
    """
    if len(old) < 2 or len(new) < 2:
        return 0.0
    x, y = new[min(round(PLAN_AHEAD_SEC / dt), len(new) - 1)][:2]
    ex, ey, eh = old[-1]
    line = [p[:2] for p in old] + [(ex - 60 * math.sin(eh), ey + 60 * math.cos(eh))]
    best = 1e9
    for a, b in zip(line, line[1:]):
        dx, dy = b[0] - a[0], b[1] - a[1]
        t = min(1.0, max(0.0, ((x-a[0])*dx + (y-a[1])*dy) / max(dx*dx + dy*dy, 1e-9)))
        best = min(best, math.hypot(x-a[0]-t*dx, y-a[1]-t*dy))
    return best


def windows(directory, seconds, stride, waypoints=20):
    recording = Recording(directory)
    snaps = list(recording.snapshots(waypoints))
    # Scenery ahead can come from anywhere in the recording: the simulated car may be faster.
    statics = collect_static_objects(snaps)
    settings = recording.planner_settings if recording.incident else {}
    boxes = {}
    for snap in snaps:
        for m in (snap.ego.profile, *(v.profile for v in snap.vehicles), *(p.model for p in snap.pedestrians)):
            if m.bounds and m.model_id not in boxes:
                (x0, y0, _), (x1, y1, _) = m.bounds.minimum, m.bounds.maximum
                boxes[m.model_id] = ((x0+x1)/2, (y0+y1)/2, (x1-x0)/2, (y1-y0)/2)
    out, i = [], 0
    while i < len(snaps) - 1:
        begin = snaps[i].elapsed_ms
        end = next((j for j in range(i, len(snaps)) if snaps[j].elapsed_ms - begin >= seconds * 1000), None)
        cut = snaps[i:end + 1] if end is not None else snaps[i:]
        length = (cut[-1].elapsed_ms - begin) / 1000
        following = next((j for j in range(i, len(snaps)) if snaps[j].elapsed_ms - begin >= stride * 1000), len(snaps))
        road = cut[0].road
        steady = (length >= min(seconds, 6) and len(road.waypoints) >= 2 and road.match and
                  (not recording.incident or all(s.road.revision == road.revision for s in cut)))
        route = select_primary_route(recording, cut[0]) if steady else None
        if route:
            changes = route_schedule(recording, cut, route)
            goal = math.dist(cut[0].ego.motion.pose.position[:2], route.target_xy)
            if len(changes) == 1 and goal > 60:
                packet = RidePacket()
                ego_model = cut[0].ego.profile.model_id
                packet.car(cut[0].ego)
                packet.put("I", 1)
                index, revision, current = changes[0]
                packet.put("II3f", index, revision, *current.target_xy, current.reach)
                packet.nodes(current.nodes)
                packet.objects(statics)
                packet.put("I", len(cut))
                for snap in cut:
                    packet.traffic(snap)
                line = tuple(tuple(n.position[:2]) for n in current.nodes)
                first = recording.incident or {}
                out.append(Window(
                    recording.run_id, cut[0].frame, length, bool(recording.incident),
                    first.get("replan_ms", 0), first.get("arrival_m", 18.0),
                    tuple(recorded_clock(recording, cut, length)), bytes(packet.data), line, route.target_xy,
                    progress(line, cut[-1].ego.motion.pose.position) - progress(line, cut[0].ego.motion.pose.position),
                    dict(boxes, ego=boxes[ego_model]), f"{recording.run_id[:22]}@{cut[0].frame}"))
        i = max(following, i + 1)
    return out


def load(directories, seconds, stride, cache):
    out = []
    cache.mkdir(parents=True, exist_ok=True)
    for directory in directories:
        directory = Path(directory)
        stamp = (directory / "world.jsonl").stat().st_mtime_ns
        name = hashlib.sha1(f"{CACHE_VERSION} {directory.resolve()} {stamp} {seconds} {stride}".encode()).hexdigest()[:16]
        path = cache / f"{name}.windows"
        if not path.exists():
            path.write_bytes(pickle.dumps(windows(directory, seconds, stride)))
        out += pickle.loads(path.read_bytes())
    return out


def run_window(window, settings, *, mode="reactive", grip=None, thrust=None, brake=1.0, predictor="road", exe=None,
               replan_ms=0, step_ms=None, stop_lines=()):
    traffic, nominal_grip, nominal_thrust, _ = SIM_MODES[mode]
    packet = RidePacket()
    packet.put("I?BBI6f", 5, window.incident, MODELS[predictor][0], TRAFFIC_MODES[traffic][0],
               replan_ms or window.replan_ms, (step_ms or 40) / 1000, window.seconds, window.arrival_m,
               nominal_grip if grip is None else grip, nominal_thrust if thrust is None else thrust, brake)
    clock = () if step_ms else window.clock
    packet.put(f"I{len(clock)}I", len(clock), *clock)
    write_schedule(packet, [(0, True, settings)])
    packet.data.extend(window.body)
    if stop_lines:
        packet.stop_lines(stop_lines)
    raw = subprocess.run([exe or sim_exe()], input=packet.finish(), stdout=subprocess.PIPE,
                         stderr=subprocess.PIPE, timeout=600)
    if raw.returncode:
        raise RuntimeError(f"{window.key}: {raw.stderr.decode(errors='replace')}")
    return measure(window, raw.stdout, settings["trajectory"]["dtSec"])


def separation(a, b):
    """Gap between two (box, x, y, heading) footprints, negative when they overlap, and its direction."""
    frames = []
    for (cx, cy, hx, hy), x, y, h in (a, b):
        c, s = math.cos(h), math.sin(h)
        frames.append(((x + c*cx - s*cy, y + s*cx + c*cy), ((c, s), (-s, c)), (hx, hy)))
    (p, pa, ph), (q, qa, qh) = frames
    dx, dy = q[0]-p[0], q[1]-p[1]
    best = (-1e9, (0, 0))
    for ax, ay in (*pa, *qa):
        reach = sum(h * abs(ux*ax + uy*ay) for axes, half in ((pa, ph), (qa, qh)) for (ux, uy), h in zip(axes, half))
        best = max(best, (abs(dx*ax + dy*ay) - reach, (ax, ay)))
    return best


def measure(window, raw, plan_dt=.1):
    count, arrived, arrival_sec, _, _ = struct.unpack_from("<IB3f", raw)
    pos = struct.calcsize("<IB3f")
    steps, jumps, plan = [], [], ()
    for i in range(count):
        step = STEP.unpack_from(raw, pos)
        pos += STEP.size
        if step[18] > 0:  # replanned on this step
            points = tuple(struct.iter_unpack("<3f", raw[pos:pos + 12 * step[-1]]))
            if step[11] == 7:
                points = ()  # reversing out is not a path choice
            if plan_jump(plan, points, plan_dt) > PLAN_JUMP_M:
                jumps.append(i)
            plan = points
        pos += 12 * step[-1]
        steps.append(step)
    pos += 4
    offsets, lanes, contacts, active, unmatched = [], [], [], {}, 0
    for i, st in enumerate(steps):
        _, _, lane, _, matched = TAIL.unpack_from(raw, pos)
        pos += TAIL.size
        offsets.append(lane)
        lanes.append(lane if matched and lane else None)  # exactly zero: no lanes here
        unmatched += not matched
        lists = []
        for _ in range(2):
            n, = struct.unpack_from("<I", raw, pos)
            lists.append((pos + 4, n))
            pos += 4 + n * ACTOR.size
        t = st[0]
        vx, vy = -math.sin(st[4]) * st[5], math.cos(st[4]) * st[5]
        now = {}
        if st[13] & 1:
            now["static"] = ("static", -st[16], abs(st[5]))
        if st[13] & 6:
            for kind, (at, n) in zip(("vehicle", "person"), lists):
                for a in ACTOR.iter_unpack(raw[at:at + n * ACTOR.size]):
                    if abs(a[2]-st[1]) > 20 or abs(a[3]-st[2]) > 20 or abs(a[4]-st[3]) > 3:
                        continue
                    box = window.boxes.get(a[0], (0, 0, .35, .35))
                    gap, (ax, ay) = separation((window.boxes["ego"], *st[1:3], st[4]), (box, a[2], a[3], a[5]))
                    if gap >= -OVERLAP_M:
                        continue
                    behind = math.cos(st[4]) * (a[3]-st[2]) - math.sin(st[4]) * (a[2]-st[1]) < -1.2
                    faster = a[7] * math.cos(st[4]) - a[6] * math.sin(st[4]) > st[5] + 1
                    now[kind, a[1]] = ("rear" if kind == "vehicle" and behind and faster else kind, -gap,
                                       abs((vx-a[6])*ax + (vy-a[7])*ay))
        for key, (kind, depth, impact) in now.items():
            # One hit per actor, unless they separate for a second. Overlaps present at the start are not ours.
            last, hit = active.get(key, (-9, None))
            if t - last > 1:
                hit = dict(t=round(t, 2), kind=kind, depth=0, impact=round(impact, 1), ego_mps=round(st[5], 1))
                if i:
                    contacts.append(hit)
            hit["depth"] = max(hit["depth"], round(depth, 2))
            active[key] = (t, hit)
    end = steps[-1]
    first = progress(window.route, steps[0][1:3])
    stop = next((s for s in steps if arrived and s[0] >= arrival_sec), end)
    seconds = max(stop[0], .1)
    speeds = [s[5] for s in steps if s[0] <= seconds]
    lateral = [abs((b[4]-a[4]+math.pi) % (2*math.pi) - math.pi) / (b[0]-a[0]) * abs(a[5])
               for a, b in zip(steps, steps[1:]) if b[0] > a[0]]
    # Quick left-right swaps of the wheel at speed: what weaving looks like.
    swaps = sum(1 for a, b in zip(steps, steps[1:]) if a[5] > 5 and a[6] * b[6] < 0 and abs(a[6] - b[6]) > .02)
    path = sideways(window.route, [(s[0], s[1], s[2], s[4]) for s in steps if s[0] <= seconds], lanes)
    return dict(
        progress_m=progress(window.route, stop[1:3]) - first, seconds=seconds, arrived=bool(arrived),
        contacts=contacts, top_mps=max(speeds), stopped_sec=sum(b[0]-a[0] for a, b in zip(steps, steps[1:])
                                                                if abs(a[5]) < .5 and b[0] <= seconds),
        off_lane_sec=sum(b[0]-a[0] for a, b, d in zip(steps, steps[1:], offsets) if abs(d) > 2.1 and b[0] <= seconds),
        reverse_sec=sum(b[0]-a[0] for a, b in zip(steps, steps[1:]) if a[11] == 7),
        lateral_p95=sorted(lateral)[int(.95 * (len(lateral)-1))] if lateral else 0, swaps=swaps,
        swings=swings(path), jumps=sum(i < len(path) and path[i][2] for i in jumps),
        plan_us=statistics.median([s[18] for s in steps if s[18] > 0] or [0]), unmatched=unmatched)


def crash(contact):
    return contact["impact"] > 3 and (contact["depth"] > SOLID_M or contact["kind"] == "person")


def cost(contact):
    """Seconds lost to a contact: little for a scrape or a push, more for a deep or fast hit."""
    solid = 1 if contact["kind"] == "person" else min(1, contact["depth"] / .3)
    if contact["impact"] < 1.5 and abs(contact["ego_mps"]) < 3:
        return .5  # nudging out of a jam
    # Replayed traffic behind us cannot steer away, so it counts half.
    return (.5 + 2 * solid + .4 * contact["impact"]) * (.5 if contact["kind"] == "rear" else 1)


def penalty(result):
    return sum(map(cost, result["contacts"]))


def score(result):
    """Effective speed: progress over the time taken, with contacts charged as lost time."""
    return result["progress_m"] / (result["seconds"] + penalty(result))


class Bench:
    """Runs settings over windows, in parallel, remembering finished runs on disk."""

    def __init__(self, cases, cache, jobs=None, stop_lines=()):
        self.cases, self.exe, self.stop_lines = cases, sim_exe(), stop_lines
        self.pool = ThreadPoolExecutor(jobs or os.cpu_count() or 4)
        self.store = cache / "results"
        self.store.mkdir(parents=True, exist_ok=True)
        self.build = hashlib.sha1(Path(self.exe).read_bytes()).hexdigest()[:12]

    def one(self, window, settings, options):
        # The scores can change without the simulation, so keep the measurements.
        body = hashlib.sha1(window.body).hexdigest()  # the same window can carry other scenery
        tag = json.dumps([CACHE_VERSION, self.build, window.key, body, window.seconds, settings, options, len(self.stop_lines)], sort_keys=True)
        path = self.store / (hashlib.sha1(tag.encode()).hexdigest() + ".json")
        if path.exists():
            return json.loads(path.read_text())
        result = run_window(window, settings, exe=self.exe, stop_lines=self.stop_lines, **options)
        path.write_text(json.dumps(result))
        return result

    def submit(self, settings, cases=None, **options):
        full = merge_config_overrides(shipped(), dotted(settings))
        return [self.pool.submit(self.one, w, full, options) for w in (self.cases if cases is None else cases)]

    def run(self, settings, cases=None, **options):
        return [f.result() for f in self.submit(settings, cases, **options)]


def summary(results):
    contacts = [c for r in results for c in r["contacts"]]
    km = sum(r["progress_m"] for r in results) / 1000
    seconds = sum(r["seconds"] for r in results)
    kinds = {k: sum(c["kind"] == k and crash(c) for c in contacts) for k in ("vehicle", "person", "static", "rear")}
    return dict(score=statistics.mean(map(score, results)), mps=1000 * km / seconds, km=km, **kinds,
                touch=sum(not crash(c) for c in contacts), lost=sum(map(penalty, results)),
                stopped=100 * sum(r["stopped_sec"] for r in results) / seconds,
                off_lane=100 * sum(r["off_lane_sec"] for r in results) / seconds,
                top=max(r["top_mps"] for r in results), lateral=statistics.median(r["lateral_p95"] for r in results),
                swaps=60 * sum(r["swaps"] for r in results) / seconds,
                swings=sum(len(r["swings"]) for r in results) / max(km, .001),
                jumps=sum(r["jumps"] for r in results) / seconds,
                plan_ms=statistics.median(r["plan_us"] for r in results) / 1000)


def paired(cases, base, other, rounds=4000, seed=1):
    """Mean score change with a 90% interval, resampling whole recordings."""
    groups = {}
    for window, a, b in zip(cases, base, other):
        groups.setdefault(window.run, []).append(score(b) - score(a))
    rng, names = random.Random(seed), list(groups)
    means = []
    for _ in range(rounds):
        rows = [d for n in rng.choices(names, k=len(names)) for d in rng.choices(groups[n], k=len(groups[n]))]
        means.append(statistics.mean(rows))
    means.sort()
    every = [d for rows in groups.values() for d in rows]
    return statistics.mean(every), means[int(.05 * rounds)], means[int(.95 * rounds)]


HEADER = (f"{'settings':<34}{'score':>6}{'change (90%)':>21}{'m/s':>6}{'veh':>4}{'ped':>4}{'wall':>5}{'rear':>5}"
          f"{'touch':>6}{'lost':>5}{'stop%':>6}{'off%':>6}{'top':>5}{'alat':>5}{'swap':>5}{'swing':>6}{'jump':>5}{'ms':>5}")


def line(name, cases, base, results):
    s, (mean, lo, hi) = summary(results), paired(cases, base, results)
    return (f"{name[:33]:<34}{s['score']:6.2f}{f'{mean:+.2f} [{lo:+.2f},{hi:+.2f}]':>21}{s['mps']:6.1f}{s['vehicle']:4d}"
            f"{s['person']:4d}{s['static']:5d}{s['rear']:5d}{s['touch']:6d}{s['lost']:5.0f}{s['stopped']:6.1f}{s['off_lane']:6.1f}"
            f"{s['top']:5.1f}{s['lateral']:5.1f}{s['swaps']:5.1f}{s['swings']:6.1f}{s['jumps']:5.2f}{s['plan_ms']:5.1f}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("runs", nargs="+", type=Path, help="recording directories")
    parser.add_argument("--settings", type=Path, required=True,
                        help='JSON object of named overrides, such as {"wide": {"trajectory.wLane": 0.3}}')
    parser.add_argument("--seconds", type=float, default=15)
    parser.add_argument("--stride", type=float, default=10, help="seconds between window starts")
    parser.add_argument("--modes", nargs="+", default=["reactive"], choices=list(SIM_MODES))
    parser.add_argument("--jobs", type=int)
    parser.add_argument("--cache", type=Path, default=Path("build/tune/cache"))
    parser.add_argument("--instance", type=Path, help="game folder to read the traffic lights from (without it: no lights)")
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()

    cases = load(args.runs, args.seconds, args.stride, args.cache)
    if not cases:
        parser.error("no usable windows in these recordings")
    lights = ()
    if args.instance:
        from .ride_assets import Archive, stop_lines
        with (args.instance / "models/gta3.img").open("rb") as stream:
            lights = stop_lines(Archive(stream))
    options = json.loads(args.settings.read_text(encoding="utf-8-sig"))
    for overrides in options.values():
        merge_config_overrides({}, dotted(overrides))
    bench, report = Bench(cases, args.cache, args.jobs, lights), {}
    for mode in args.modes:
        print(f"\n{mode}: {len(cases)} windows from {len({c.run for c in cases})} recordings\n{HEADER}", flush=True)
        base = bench.run({}, mode=mode)
        print(line("shipped", cases, base, base), flush=True)
        for name, overrides in options.items():
            results = bench.run(overrides, mode=mode)
            print(line(name, cases, base, results), flush=True)
            report.setdefault(mode, {})[name] = dict(summary(results), settings=overrides)
    if args.output:
        args.output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
