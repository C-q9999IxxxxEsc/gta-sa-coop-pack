"""Drive a list of routes in one GTA process. A lost game is replaced; the first bad drive ends the batch.

python -m tools.gameplay_tests.route_batch ride.ride 43.4 build/hill.json --cars 560 507

writes a route that starts 10 s before second 43.4 of a recording and ends shortly after that place.
"""
import argparse
from contextlib import redirect_stdout
import io
import json
import math
from pathlib import Path
import re
import shutil
import statistics
import tempfile
import time
import uuid

from . import warm
from .ride_incidents import Reader

CASE = "self-driving/route-drive"
MINUTES = 5  # the user's limit for one live batch, including starting GTA
START_S = 30  # a new game until it takes a request
CASE_S = 13  # 8 s for traffic to fill in, seating the player and cleaning up
BASE_S, PACE_MPS = 40, 12  # time limit of a drive; one of 63 recorded arrivals, a car stuck on the way, took longer
SETUP_SLACK_S = 110  # a drive's process deadline beyond its own limit: a hung game, not a slow one
PAST_M = 60  # how far a short start drives beyond the problem
BAD_HEALTH = 700  # of 1000; 60 of 63 recorded arrivals ended above 900
MAX_LOST = 3  # drives in a row without a measurement: the setup is broken, not the driving
FIELDS = ("run_id", "verdict", "step", "outcome", "travel_ms", "damage_events", "health", "remaining_m", "driven_m", "top_mps",
          "game_pid", "reused", "generation", "scenario_ms", "total_s")


def load(path, repeat=1):
    """[{"name", "cars": [model], "start": [x, y, z], "heading", "pin": [x, y]}], repeats interleaved.

    Optional: "speed" in m/s at the start, and "drive_m" to end the drive after that many metres.
    """
    return expand(json.loads(path.read_text(encoding="utf-8")), repeat)


def expand(routes, repeat=1):
    if not isinstance(routes, list) or not routes:
        raise ValueError("expected a non-empty list of routes")
    names = set()
    for route in routes:
        needed = {"name", "cars", "start", "heading", "pin"}
        if not isinstance(route, dict) or not needed <= set(route) <= needed | {"speed", "drive_m"}:
            raise ValueError(f"a route needs name, cars, start, heading and pin, and may have speed and drive_m: {route}")
        name = route["name"]
        if not isinstance(name, str) or not name.replace("-", "").isalnum() or name in names:
            raise ValueError(f"invalid or repeated route name: {name!r}")
        names.add(name)
        cars, start, pin = route["cars"], route["start"], route["pin"]
        if not isinstance(cars, list) or not cars or any(type(c) is not int or not 400 <= c <= 611 for c in cars):
            raise ValueError(f"{name}: cars must be vehicle model IDs")
        if not isinstance(start, list) or not isinstance(pin, list) or len(start) != 3 or len(pin) != 2 or any(
                type(n) not in (int, float) or not math.isfinite(n) for n in (*start, *pin, route["heading"])):
            raise ValueError(f"{name}: start is [x, y, z], pin is [x, y], heading is degrees")
        if any(type(n) not in (int, float) or not 0 <= n < math.inf
               for n in (route.get("speed", 0), route.get("drive_m", 0))):
            raise ValueError(f"{name}: speed is m/s and drive_m is metres, neither below 0")
    return [dict(name=f"{r['name']}-{car}-{n}", group=f"{r['name']}-{car}", route=dict(r, cars=[car]), limit_s=limit(r),
                 args=" ".join(map(str, (car, *r["start"], r["heading"], *r["pin"], r.get("speed", 0),
                                         r.get("drive_m", 0), limit(r)))))
            for n in range(1, repeat + 1) for r in routes for car in r["cars"]]


def limit(route):
    """Seconds a drive may last: its length is drive_m, or the straight line to the pin."""
    return round(BASE_S + (route.get("drive_m") or math.dist(route["start"][:2], route["pin"])) / PACE_MPS, 1)


def longest(drives, fresh=False):
    """Seconds from starting GTA until the last drive ends, if every one uses its whole time limit."""
    return START_S * (len(drives) if fresh else 1) + sum(CASE_S + d["limit_s"] for d in drives)


def over_budget(drives, minutes, fresh):
    seconds = longest(drives, fresh)
    if seconds > minutes * 60:
        return (f"{len(drives)} drives can take {seconds / 60:.1f} minutes, over the budget of {minutes:g}. Use fewer "
                "routes, cars or repeats, start near the problem (see route_batch.py), or ask the user and add --minutes N")


def failure(row):
    """Why the batch should stop here, if this drive was measured and went wrong."""
    if not row.get("outcome"):
        return None
    if row["outcome"] != "arrived":
        return row["outcome"]
    return f"badly crashed, health {row['health']:.0f}" if row["health"] < BAD_HEALTH else None


def short_start(ride, seconds, cars=None, before=10, name=None):
    """A route from `before` seconds ahead of a problem in a .ride file, at the recorded position and speed."""
    _, _, worlds, roads, _ = Reader(ride.read_bytes(), ride.stem).read(inputs_only=True)
    if not 0 <= seconds <= worlds[-1]["elapsed_ms"] / 1000:
        raise ValueError(f"the recording lasts {worlds[-1]['elapsed_ms'] / 1000:.1f} s")
    first = next(i for i, w in enumerate(worlds) if w["elapsed_ms"] >= (seconds - before) * 1000)
    until = next(i for i, w in enumerate(worlds) if w["elapsed_ms"] >= seconds * 1000)
    ego = worlds[first]["ego"]
    path = [w["ego"]["pos"][:2] for w in worlds[first:until + 1]]
    return dict(name=name or re.sub(r"[\W_]", "-", f"{ride.stem}-{seconds:g}s"), cars=cars or [ego["model"]],
                start=[round(v, 2) for v in ego["pos"]], heading=round(math.degrees(ego["heading_rad"]), 1),
                pin=[round(v, 2) for v in roads[first]["target"]],
                speed=round(max(0, sum(v * f for v, f in zip(ego["vel_mps"], ego["forward"]))), 1),
                drive_m=round(sum(map(math.dist, path, path[1:])) + PAST_M))


def keep_rides(artifacts, name, pid, since, source=None):
    """Move only the recordings this game made during this drive; other games write to the same folder."""
    source = source or Path(tempfile.gettempdir()) / "SelfDriving"
    # Ten seconds of slack for clock rounding; earlier drives' files have already been moved.
    found = [f for f in source.glob(f"*-{pid}.ride") if f.stat().st_mtime >= since - 10] if pid else []
    found.sort(key=lambda f: f.stat().st_size, reverse=True)
    moved = []
    for i, file in enumerate(found):
        target = artifacts / (f"{name}.ride" if not i else f"{name}-part{i + 1}.ride")
        shutil.move(file, target)
        moved.append(str(target))
    return moved


def summarize(rows):
    groups = {}
    for row in rows:
        groups.setdefault(row["group"], []).append(row)
    table = {}
    for name, drives in groups.items():
        outcomes = [d.get("outcome") or "no result" for d in drives]
        times = [d["travel_ms"] / 1000 for d in drives if d.get("outcome") == "arrived"]
        table[name] = dict(drives=len(drives), outcomes={o: outcomes.count(o) for o in sorted(set(outcomes))},
                           median_arrival_s=round(statistics.median(times), 2) if times else None,
                           hits=sum(d.get("damage_events", 0) for d in drives))
    return table


def run(args, suite, drives, run_case):
    """Returns (exit status, whether the last game may be reused)."""
    start = time.monotonic()
    batch = warm.ROOT / "build/test-runs" / uuid.uuid4().hex
    batch.mkdir(parents=True)
    output = batch / "batch.json"
    rows, build, lost, clean, stopped = [], None, 0, False, None
    args.repeat, timeout = len(drives), args.timeout
    minutes = args.minutes or MINUTES
    args.budget_s = minutes * 60  # run_case starts this clock once the build is done

    def save(complete):
        measured = sum(bool(r.get("outcome")) for r in rows)
        report = dict(kind="route-batch", routes=str(args.routes.resolve()), fresh=args.fresh, planned=len(drives),
                      measured=measured, complete=complete, stopped=stopped, minutes=minutes,
                      games=len({r["game_pid"] for r in rows if r["game_pid"]}),
                      total_s=round(time.monotonic() - start, 1), summary=summarize(rows), runs=rows)
        warm.atomic(output, json.dumps(report, indent=2) + "\n")
        return report

    print(f"{len(drives)} drives, at most {longest(drives, args.fresh) / 60:.1f} minutes | {output}", flush=True)
    for index, drive in enumerate(drives):
        if args.deadline and time.monotonic() + longest([drive]) - START_S * (args.warm and clean) > args.deadline:
            stopped = f"{minutes:g} minutes are used up"
            break
        args.timeout = timeout or math.ceil(drive["limit_s"]) + SETUP_SLACK_S
        args.case_args = f"{drive['args']} {int(args.record_ride)}"
        args.route_file = batch / f"{drive['name']}.json"
        args.route_file.write_text(json.dumps([drive["route"]]), encoding="utf-8")
        since = time.time()
        with redirect_stdout(io.StringIO()):  # its details are in summary.json; one line per drive is enough here
            report = run_case(args, suite, build, index)
        build = report.get("build")
        clean = report.get("clean", False)
        if args.warm and not clean:
            warm.close()  # stop its recorder before moving the file; the next drive starts a new game
        artifacts = warm.ROOT / "build/test-runs" / report["run_id"]
        row = dict(name=drive["name"], group=drive["group"], **{k: report[k] for k in FIELDS if k in report})
        if not row.get("outcome"):
            row["error"] = report.get("actual")
        row.setdefault("game_pid", report.get("pid"))  # a cold run learns it from the probe's result
        row["rides"] = keep_rides(artifacts, drive["name"], row["game_pid"], since) if args.record_ride else []
        rows.append(row)
        save(False)
        print(f"[{index + 1}/{len(drives)}] {row['name']}: {row.get('outcome') or report['verdict']}"
              + (f", {row['travel_ms'] / 1000:.1f} s, {row['damage_events']} hits, health {row['health']:.0f}, "
                 f"{row['remaining_m']:.0f} m left" if row.get("outcome") else f" ({row['error']})")
              + f" | {row['total_s']:.0f} s total, PID {row['game_pid']}, {artifacts.name}", flush=True)
        if report["step"] in ("inputs", "build"):
            stopped = f"{report['step']} failed"
            break
        if (reason := failure(row)) and not args.keep_going and index + 1 < len(drives):
            stopped = f"{row['name']}: {reason}. Reproduce it offline before driving again"
            break
        lost = 0 if row.get("outcome") else lost + 1
        if lost == MAX_LOST:
            stopped = f"{MAX_LOST} drives in a row without a measurement"
            break
    args.timeout = timeout
    if stopped:
        print("Stopped:", stopped, flush=True)
    report = save(len(rows) == len(drives))
    for name, line in report["summary"].items():
        print(f"{name}: {line['outcomes']}, median arrival {line['median_arrival_s']} s, {line['hits']} hits")
    print(f"{report['measured']}/{len(drives)} measured in {report['total_s']} s, {report['games']} game(s) | {output}")
    return (0 if report["measured"] == len(drives) else 1), clean


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("ride", type=Path)
    parser.add_argument("seconds", type=float, help="when the problem begins, from the first frame of the recording")
    parser.add_argument("routes", type=Path, help="new file for tools/test.py --routes")
    parser.add_argument("--cars", type=int, nargs="+", metavar="MODEL", help="default: the recorded car")
    parser.add_argument("--before", type=float, default=10, metavar="S", help="start this long before (default 10)")
    parser.add_argument("--name", help="default: the recording and time")
    args = parser.parse_args()
    try:
        route = short_start(args.ride, args.seconds, args.cars, args.before, args.name)
        drives = expand([route])
        with args.routes.open("x", encoding="utf-8") as file:
            file.write(json.dumps([route]) + "\n")
    except (ValueError, OSError) as exc:
        parser.error(str(exc))
    print(f"{args.routes}: {route}\n{len(drives)} drives, at most {longest(drives) / 60:.1f} minutes")


if __name__ == "__main__":
    main()
