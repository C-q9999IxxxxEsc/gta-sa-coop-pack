"""Summarize controlled Admiral sweeps and compare with the unchanged native model."""
import argparse
from collections import Counter
from itertools import groupby, pairwise
import json
import math
from pathlib import Path

from . import ride_physics as physics
from .ask_for_ride import CALIBRATIONS
from .ride_snapshot import records


def forward(row):
    x, y, _ = row["vel_mps"]
    h = row["heading_rad"]
    return y*math.cos(h)-x*math.sin(h)


def lateral(row):
    x, y, _ = row["vel_mps"]
    h = row["heading_rad"]
    return x*math.cos(h)+y*math.sin(h)


def braking(rows):
    # Compare first vs subsequent full-brake ticks from the same pulse train.
    # Loss is total 3D speed loss per second, less calibrated aerodynamic drag.
    result = {}
    for label, held in (("onset", False), ("continued", True)):
        ticks = [(a, b) for a, b in pairwise(rows) if b["brake"] == 1 and (a["brake"] == 1) == held]
        if not ticks:
            continue
        losses = []
        for a, b in ticks:
            speed = math.hypot(*a["vel_mps"])
            losses.append((speed-math.hypot(*b["vel_mps"]))/b["dt_s"] - .001*speed**2)
        result[label] = dict(ticks=len(ticks), loss_mps2=physics.distribution(losses),
                             prior_locked=sum(3 in a["wheel_state"] for a, _ in ticks),
                             locked=sum(3 in b["wheel_state"] for _, b in ticks))
    return result


def steering(rows):
    active = [r for r in rows if r["steer_rad"]]
    delays = []
    runs = [list(g) for _, g in groupby(active, lambda r: r["steer_rad"] > 0)]
    for previous, segment in pairwise(runs):
        # An observation is at tick end. Count time from the first reversed
        # tick's start to the first sample with yaw in the new direction.
        if previous[-1]["yaw_rad_s"]*segment[0]["steer_rad"] >= 0:
            continue
        delay = 0
        for r in segment:
            delay += r["dt_s"]
            if r["yaw_rad_s"]*r["steer_rad"] > 0:
                delays.append(delay*1000)
                break
    # The bicycle model assumes no sideways motion at the rear axle.
    slip = [abs(lateral(r)+1.74265*r["yaw_rad_s"]) for r in active]
    return dict(active_ticks=len(active), skidding_ticks=sum(2 in r["wheel_state"] for r in active),
                left_s=sum(r["dt_s"] for r in active if r["steer_rad"] > 0),
                right_s=sum(r["dt_s"] for r in active if r["steer_rad"] < 0),
                start_mps=math.hypot(*active[0]["vel_mps"]), end_mps=math.hypot(*active[-1]["vel_mps"]),
                reversals=len(runs)-1, responded=len(delays),
                yaw_reversal_ms=physics.distribution(delays) if delays else None,
                rear_lateral_mps=physics.distribution(slip))


def incline(rows):
    # Work per unit mass over the powered phase. Integrating across the
    # whole climb avoids treating suspension movement as instant road grade.
    powered = [r for r in rows if r["gas"] > 0]
    a, b = rows[0], powered[-1]
    distance = sum(math.dist(x["pos"], y["pos"]) for x, y in pairwise([a, *powered]))
    rise = b["pos"][2]-a["pos"][2]
    dv2 = math.hypot(*b["vel_mps"])**2 - math.hypot(*a["vel_mps"])**2
    # Compare both directions in the same gear and speed band, after the
    # 1->2 shift and before any approach to 3rd. Keep grade as sin(pitch).
    samples = [(x, y) for x, y in pairwise(powered) if x["gear"] == y["gear"] == 2
               and 10 <= math.hypot(*x["vel_mps"]) < 16]
    band = None
    if samples:
        dt = sum(y["dt_s"] for x, y in samples)
        speed_gain = sum(math.hypot(*y["vel_mps"])-math.hypot(*x["vel_mps"]) for x, y in samples)
        drag = sum(.001*math.hypot(*x["vel_mps"])**2*y["dt_s"] for x, y in samples)
        pitch = sum(y["dt_s"]*y["vel_mps"][2]/math.hypot(*y["vel_mps"]) for x, y in samples)
        band = dict(ticks=len(samples), mean_sin_pitch=pitch/dt,
                    acceleration_mps2=speed_gain/dt, drag_corrected_mps2=(speed_gain+drag)/dt)
    return dict(gas=b["gas"], seconds=sum(r["dt_s"] for r in powered), path_m=distance, rise_m=rise,
                second_gear_10_to_16=band,
                end_speed_mps=math.hypot(*b["vel_mps"]), net_mps2=.5*dv2/distance,
                gravity_corrected_mps2=(.5*dv2 + 20*rise)/distance)


def reverse_response(rows):
    reverse = [r for r in rows if r["gas"] < 0]
    stop = next((r for r in rows if r["ms"] > reverse[-1]["ms"] and abs(forward(r)) < .1), None)
    result = dict(end_mps=forward(reverse[-1]), gas=reverse[-1]["gas"],
                  stop_ms=stop["ms"]-reverse[-1]["ms"] if stop else None)
    # Split the two observed clusters of drag-corrected acceleration at
    # their largest gap. Only report a speed bracket when they separate
    # in speed too. An overshoot on the last powered tick is expected.
    points = sorted(((forward(a)-forward(b))/b["dt_s"] + .001*forward(a)**2, -forward(a))
                    for a, b in pairwise(reverse))
    if len(points) > 1:
        split = max(range(1, len(points)), key=lambda i: points[i][0]-points[i-1][0])
        low, high = points[:split], points[split:]
        driven = max(v for _, v in high)
        coasting = min(v for _, v in low)
        result["low_cluster_max_mps2"] = low[-1][0]
        result["high_cluster_min_mps2"] = high[0][0]
        if driven < coasting:
            result["thrust_cutoff_bracket_mps"] = [driven, coasting]
    return result


def summarize(rows):
    name = rows[0]["trial"]
    speeds = list(map(forward, rows))
    states = Counter(w for r in rows for w in r.get("wheel_state", []))
    result = dict(samples=len(rows), min_mps=min(speeds), max_mps=max(speeds),
                  wheel_samples=dict(states))
    if "gear" in rows[0]:
        result["shifts"] = [dict(ms=b["ms"], before=a["gear"], after=b["gear"], speed_mps=forward(a),
                                 gas=b["gas"], brake=b["brake"])
                            for a, b in pairwise(rows) if a["gear"] != b["gear"]]
    if name.startswith("pulse-"):
        result["braking"] = braking(rows)
    if name.startswith("steer-"):
        result["steering"] = steering(rows)
    if name.startswith(("uphill-", "downhill-")):
        result["incline"] = incline(rows)
    if name.startswith("reverse-"):
        result["reverse"] = reverse_response(rows)
    return result


def analyze(directory):
    summary = json.loads((directory/"summary.json").read_text(encoding="utf-8"))
    if summary["scenario"] not in CALIBRATIONS or summary["verdict"] != "PASS":
        raise ValueError(f"{directory}: expected a successful calibration")
    rows = records(directory, "calibration.jsonl", summary["run_id"])
    groups = [(name, list(g)) for name, g in groupby(rows, lambda r: r["trial"])]
    if [name for name, _ in groups] != CALIBRATIONS[summary["scenario"]]:
        raise ValueError(f"{directory}: incomplete calibration")
    trials = {name: summarize(group) for name, group in groups}
    replay = physics.analyze(directory, summary)
    if not replay["every_tick"]:
        raise ValueError(f"{directory}: gap in calibration recording")
    for name, trial in trials.items():
        trial["replay"] = replay["trials"][name]
        pos = trial["replay"][1000]["position_m"]
        print(f"{name:18s} {trial['samples']:4d} ticks, speed {trial['min_mps']:6.2f} to "
              f"{trial['max_mps']:5.2f} m/s; 1 s median/p95 {pos['median']:.3f}/{pos['p95']:.3f} m")
    report = dict(run=summary["run_id"], scenario=summary["scenario"], trials=trials)
    if summary["scenario"] == "ask-for-ride/response-calibration":
        report["tick_steering"] = summary.get("tick_steering", False)
    if summary["scenario"] == "ask-for-ride/grade-calibration":
        # Fit a = F(pedal, gear) - k*sin(pitch) for each throttle pair.
        # k includes any drivetrain/load response; it is not a gravity measurement.
        report["grade_response_mps2"] = {}
        for pedal in ("partial", "full"):
            up, down = [trials[d+"-"+pedal]["incline"]["second_gear_10_to_16"] for d in ("uphill", "downhill")]
            if up and down and up["mean_sin_pitch"] > down["mean_sin_pitch"]:
                report["grade_response_mps2"][pedal] = (
                    (down["drag_corrected_mps2"]-up["drag_corrected_mps2"]) /
                    (up["mean_sin_pitch"]-down["mean_sin_pitch"]))
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runs", type=Path, nargs="+")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    reports = [analyze(directory) for directory in args.runs]
    args.output.write_text(json.dumps(reports, indent=2, allow_nan=False), encoding="utf-8")


if __name__ == "__main__":
    main()
