"""Compare grade and speed assumptions over identical moving-start Downtown windows.

Only the measured-* diagnostics consume motion after the start of the rollout.
"""
import argparse
from bisect import bisect_left
from collections import defaultdict
from itertools import groupby, pairwise
import json
import math
from pathlib import Path

from . import ride_physics as physics


def residual(sim, obs):
    dx, dy = sim[0]-obs[0], sim[1]-obs[1]
    c, s = math.cos(obs[2]), math.sin(obs[2])
    return dict(position_m=math.hypot(dx, dy), forward_m=dy*c-dx*s, right_m=dx*c+dy*s,
                speed_mps=sim[3]-obs[3], heading_deg=math.degrees(math.remainder(sim[2]-obs[2], math.tau)))


def braking(samples):
    """Measure strong brake pulses on nearly straight, level forward runs.

    These filters select observations for comparison; they are never applied
    in the simulator. The drag and gravity terms use the Admiral estimates.
    """
    groups = defaultdict(list)
    for a, b in pairwise(samples):
        if (a.segment != b.segment or a.health != b.health or b.controls[2] < .9
                or abs(b.controls[0]) > .1 or abs(a.vertical_speed) > .25
                or min(a.state[3], b.state[3]) < 2):
            continue
        loss = (a.speed_3d-b.speed_3d)/b.dt - 20*b.vertical_speed/b.speed_3d - .001*a.speed_3d**2
        groups["continued" if a.controls[2] >= .9 else "onset"].append(loss)
    return {name: dict(count=len(values), deceleration_mps2=physics.distribution(values))
            for name, values in groups.items()}


def windows(directory, run, samples=None, *, compare=False):
    roads = physics.grade_routes(directory, run)
    exe = physics.simulator()
    offset = 0
    if samples is None:
        samples = physics.ticks(directory, run)
    for _, group in groupby(samples, key=lambda t: t.segment):
        segment = list(group)
        if not physics.every_tick(segment):
            raise ValueError("use an every-tick capture to separate grade from missing controls")
        times = [t.ms for t in segment]
        modes = (None, "flat", "route-grade", "route-surface",
                 "measured-grade", "measured-surface", "measured-speed")
        streams = {m or "held": physics.replay(segment, exe, grade_mode=m, roads=roads) for m in modes}
        if compare:
            for mode in (None, "route-grade", "route-surface"):
                streams["axles-"+(mode or "held")] = physics.replay(
                    segment, exe, grade_mode=mode, roads=roads, axles=True)
        for i, (start, *traces) in enumerate(zip(segment, *streams.values(), strict=True)):
            if abs(start.state[3]) < 1:
                continue
            for ms in (500, 1000, 2000, 3000):
                if ms > len(traces[0])*100:
                    break
                j = bisect_left(times, start.ms+ms)
                frame = offset+i
                fraction = (start.ms+ms-times[j-1])/(times[j]-times[j-1])
                z = segment[j-1].z + fraction*(segment[j].z-segment[j-1].z)
                results = {m: residual(*trace[ms//100-1]) for m, trace in zip(streams, traces)}
                yield dict(frame=frame, ms=ms, start_speed_mps=start.state[3],
                           height_change_m=z-start.z,
                           damage=start.health-segment[j].health,
                           reverse=any(t.state[3] < -.5 for t in segment[i:j+1]),
                           max_steer_rad=max(abs(t.controls[0]) for t in segment[i:j+1]),
                           results=results)
        offset += len(segment)


def summarize(rows):
    result = {}
    for mode in rows[0]["results"]:
        # Compare axle predictions against V1 with the same terrain input.
        reference = mode.removeprefix("axles-") if mode.startswith("axles-") else "held"
        base = [r["results"][reference]["position_m"] for r in rows]
        residuals = [r["results"][mode] for r in rows]
        errors = [r["position_m"] for r in residuals]
        result[mode] = dict(position_m=physics.distribution(errors),
                            heading_deg=physics.distribution(abs(r["heading_deg"]) for r in residuals),
                            speed_mps=physics.distribution(abs(r["speed_mps"]) for r in residuals),
                            over_2m=sum(e > 2 for e in errors),
                            improved=sum(e < b for e, b in zip(errors, base)),
                            worst_frame=rows[errors.index(max(errors))]["frame"])
    return dict(count=len(rows), modes=result)


def investigate(directory, *, compare=False):
    run = json.loads((directory/"summary.json").read_text(encoding="utf-8"))["run_id"]
    samples = list(physics.ticks(directory, run))
    cases = list(windows(directory, run, samples, compare=compare))
    stats = {}
    for ms in (500, 1000, 2000, 3000):
        rows = [r for r in cases if r["ms"] == ms]
        if not rows:
            continue
        stats[ms] = summarize(rows)
        undamaged = [r for r in rows if r["damage"] == 0]
        if undamaged:
            stats[ms]["no_health_loss"] = summarize(undamaged)
        print(run[:8], ms, "ms", len(rows), "moving starts; position median / p95 / max (m), count >2m")
        for mode, summary in stats[ms]["modes"].items():
            e = summary["position_m"]
            print(f"  {mode:16} {e['median']:.3f} / {e['p95']:.3f} / {e['maximum']:.3f}   {summary['over_2m']}")
    return dict(run=run, summary=stats, braking=braking(samples), windows=cases)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runs", type=Path, nargs="+")
    parser.add_argument("--output", type=Path)
    parser.add_argument("--compare", action="store_true", help="pair V2 with V1 for each predictive grade mode")
    args = parser.parse_args()
    reports = [investigate(directory, compare=args.compare) for directory in args.runs]
    if args.output:
        args.output.write_text(json.dumps(reports, allow_nan=False, separators=(",", ":")), encoding="utf-8")


if __name__ == "__main__":
    main()
