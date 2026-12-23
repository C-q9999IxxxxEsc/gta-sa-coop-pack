"""Drive a list of routes in one GTA process. A drive that fails is a result; a lost game is replaced."""
from contextlib import redirect_stdout
import io
import json
import math
from pathlib import Path
import shutil
import statistics
import tempfile
import time
import uuid

from . import warm

CASE = "self-driving/route-drive"
TIMEOUT = 290
MAX_LOST = 3  # drives in a row without a measurement: the setup is broken, not the driving
FIELDS = ("run_id", "verdict", "step", "outcome", "travel_ms", "damage_events", "health", "remaining_m", "top_mps",
          "game_pid", "reused", "generation", "scenario_ms", "total_s")


def load(path, repeat=1):
    """[{"name", "cars": [model], "start": [x, y, z], "heading", "pin": [x, y]}], repeats interleaved."""
    routes = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(routes, list) or not routes:
        raise ValueError("expected a non-empty list of routes")
    names = set()
    for route in routes:
        if not isinstance(route, dict) or set(route) != {"name", "cars", "start", "heading", "pin"}:
            raise ValueError(f"a route needs exactly name, cars, start, heading and pin: {route}")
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
    return [dict(name=f"{r['name']}-{car}-{n}", group=f"{r['name']}-{car}", route=dict(r, cars=[car]),
                 args=" ".join(map(str, (car, *r["start"], r["heading"], *r["pin"]))))
            for n in range(1, repeat + 1) for r in routes for car in r["cars"]]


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
    rows, build, lost, clean = [], None, 0, False
    args.repeat = len(drives)

    def save(complete):
        measured = sum(bool(r.get("outcome")) for r in rows)
        report = dict(kind="route-batch", routes=str(args.routes.resolve()), fresh=args.fresh, planned=len(drives),
                      measured=measured, complete=complete, games=len({r["game_pid"] for r in rows if r["game_pid"]}),
                      total_s=round(time.monotonic() - start, 1), summary=summarize(rows), runs=rows)
        warm.atomic(output, json.dumps(report, indent=2) + "\n")
        return report

    print(f"{len(drives)} drives | {output}", flush=True)
    for index, drive in enumerate(drives):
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
            break
        lost = 0 if row.get("outcome") else lost + 1
        if lost == MAX_LOST:
            print(f"Stopped: {MAX_LOST} drives in a row without a measurement", flush=True)
            break
    report = save(len(rows) == len(drives))
    for name, line in report["summary"].items():
        print(f"{name}: {line['outcomes']}, median arrival {line['median_arrival_s']} s, {line['hits']} hits")
    print(f"{report['measured']}/{len(drives)} measured in {report['total_s']} s, {report['games']} game(s) | {output}")
    return (0 if report["measured"] == len(drives) else 1), clean
