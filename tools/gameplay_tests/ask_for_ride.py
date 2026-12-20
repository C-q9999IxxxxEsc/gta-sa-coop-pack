"""Evidence verifier for live AskForRide.asi autonomous driving probe scenarios."""
from itertools import groupby
from math import cos, hypot, sin

from .temporal import expect, in_order

CALIBRATIONS = {
    "ask-for-ride/vehicle-calibration": ["coast", "partial", "brake-low", "brake-high", "left-low",
                                         "left-high", "right-ramp", "turn-brake"],
    "ask-for-ride/response-calibration": ["pulse-coast", "pulse-gas", "pulse-held", "pulse-turn",
                                          "steer-fast", "steer-slow", "steer-grip", "reverse-partial",
                                          "reverse-full", "shift-cycle"],
    "ask-for-ride/grade-calibration": ["uphill-full", "downhill-full", "uphill-partial", "downhill-partial"],
}


def verify_calibration(artifacts, result, final):
    from .ride_snapshot import records
    expected = CALIBRATIONS[result["scenario"]]
    samples = list(records(artifacts, "calibration.jsonl", result["run_id"]))
    groups = [(name, list(group)) for name, group in groupby(samples, lambda r: r["trial"])]
    expect(final, "sample-count", final["samples"], len(samples))
    expect(final, "trial-count", len(expected), final["trials"])
    expect(final, "trial-coverage", expected, [name for name, _ in groups])
    expect(final, "clock", True, all(0 < r["dt_s"] < .2 for r in samples) and
           all(b["game_ms"] > a["game_ms"] for a, b in zip(samples, samples[1:])))
    for name, sweep in groups:
        expect(final, name+"-start", True, hypot(*sweep[0]["vel_mps"][:2]) < .5)
        expect(final, name+"-accelerate", True, any(r["gas"] > .4 for r in sweep))
        expect(final, name+"-continuity", True, all(
            abs(b["game_ms"]-a["game_ms"]-1000*b["dt_s"]) < 2 for a, b in zip(sweep, sweep[1:])))
        if result["scenario"] != "ask-for-ride/vehicle-calibration":
            expect(final, name+"-telemetry", True, all(
                0 <= r["gear"] <= 5 and len(r["wheel_state"]) == 4 and
                all(0 <= state <= 3 for state in r["wheel_state"]) for r in sweep))
        if name.startswith("pulse-"):
            widths = [len(list(g)) for on, g in groupby(sweep[1:], lambda r: r["brake"] > .9) if on]
            width = 3 if name in ("pulse-held", "pulse-turn") else 1
            expect(final, name+"-pulses", True, len(widths) >= 5 and all(w == width for w in widths[:-1]))
            active = sweep[next(i for i, r in enumerate(sweep[1:], 1) if r["brake"] > .9):]
            expect(final, name+"-release", True, any(r["brake"] == 0 for r in active) and
                   all(r["gas"] == (0 if name == "pulse-coast" else 1) for r in active if r["brake"] == 0))
            expect(final, name+"-steer", True, all(
                abs(r["steer_rad"]-(.08 if name == "pulse-turn" else 0)) < .001 for r in active))
        elif name.startswith("steer-"):
            widths = [len(list(g)) for _, g in groupby(r["steer_rad"] > 0 for r in sweep if abs(r["steer_rad"]) > .1)]
            expect(final, name+"-alternation", True, len(widths) >= (18 if name == "steer-fast" else 7))
            if final.get("tick_steering"):
                width = 4 if name == "steer-fast" else 10
                expect(final, name+"-duration", True, all(w == width for w in widths[:-1]))
            expect(final, name+"-angle", True, abs(max(abs(r["steer_rad"]) for r in sweep) -
                                                   (.30 if name == "steer-grip" else .11)) < .001)
        elif name.startswith("reverse-"):
            speeds = [r["vel_mps"][1]*cos(r["heading_rad"])-r["vel_mps"][0]*sin(r["heading_rad"]) for r in sweep]
            expect(final, name+"-directions", True, min(speeds) < -3 and speeds[-1] > 3 and
                   any(r["gear"] == 0 and r["gas"] < 0 for r in sweep))
            expect(final, name+"-stop", True, any(r["brake"] == 1 and abs(v) < .1
                                                   for r, v in zip(sweep[1:], speeds[1:])))
        elif name == "shift-cycle":
            gears = [k for k, _ in groupby(r["gear"] for r in sweep)]
            expect(final, name+"-shifts", True, max(gears) >= 3 and min(gears[gears.index(max(gears)):]) < gears[-1])
        elif "hill-" in name:
            dz = sweep[-1]["pos"][2]-sweep[0]["pos"][2]
            expect(final, name+"-rise", True, (dz if name.startswith("up") else -dz) > 3)
            expect(final, name+"-pedal", True, abs(max(r["gas"] for r in sweep) -
                                                   (1 if name.endswith("full") else .65)) < .001)
    if result["scenario"] == "ask-for-ride/vehicle-calibration":
        trials = dict(groups)
        expect(final, "coast", True, any(r["gas"] == r["brake"] == 0 for r in trials["coast"]))
        for name in ("partial", "brake-low", "brake-high"):
            expect(final, name+"-stop", True, hypot(*trials[name][-1]["vel_mps"][:2]) < .5)
        for name in ("left-low", "left-high"):
            expect(final, name+"-steer", True, any(r["steer_rad"] > .14 for r in trials[name]))
        expect(final, "ramp", True, any(r["steer_rad"] < -.45 for r in trials["right-ramp"]))
        expect(final, "combined", True, any(r["steer_rad"] < -.1 and r["brake"] > .4 for r in trials["turn-brake"]))


def verify(artifacts, result, rows):
    if result["verdict"] != "PASS":
        return
    scenario = result["scenario"]
    final = rows[-2]
    if scenario in CALIBRATIONS:
        verify_calibration(artifacts, result, final)
    elif scenario == "ask-for-ride/waypoint-ride-and-exit":
        in_order(rows, (
            ("ride accepted", lambda r: r["event"] == "ride accepted and boarding"),
            ("gps driving", lambda r: r["event"] == "driving on gps route"),
            ("hurry enabled", lambda r: r["event"] == "hurry toggled on"),
            ("pulled over", lambda r: r["event"] == "pulled over cleanly"),
            ("resumed", lambda r: r["event"] == "ride resumed"),
            ("arrived", lambda r: r["event"] == "arrived at waypoint"),
            ("exited cleanly", lambda r: r["event"] == "exited and driver released"),
        ))
        expect(final, "bound-to-host", 1, final["bound"])
        expect(final, "direct-physics-gps", 1, final["direct_physics"])
        expect(final, "saw-offer", 1, final["saw_offer"])
        expect(final, "saw-hurry", 1, final["saw_hurry"])
        expect(final, "saw-pull-over", 1, final["saw_pull_over"])
        expect(final, "saw-arrived", 1, final["saw_arrived"])
        if final.get("planner_enabled"):
            expect(final, "planner-active", 1, final["planner_active"])
            expect(final, "planner-generated-candidates", True, final["planner_candidates"] > 0)
    elif scenario == "ask-for-ride/obstacle-and-recovery":
        in_order(rows, (
            ("ped obstacle spawned", lambda r: r["event"] == "pedestrian obstacle spawned ahead"),
            ("avoided pedestrian", lambda r: r["event"] == "avoided pedestrian cleanly"),
            ("vehicle flipped", lambda r: r["event"] == "vehicle flipped for emergency recovery test"),
            ("emergency reposition", lambda r: r["event"] == "emergency reposition upright succeeded"),
        ))
        expect(final, "ped-hazard-detected", 1, final["saw_ped_hazard"])
        expect(final, "ped-survived", 1, final["ped_survived"])
        expect(final, "flipped-repositioned", 1, final["saw_reposition"])
    elif scenario == "ask-for-ride/san-fierro-hill-ride":
        in_order(rows, (
            ("driving sf", lambda r: r["event"] == "driving in san fierro"),
            ("arrived sf", lambda r: r["event"] == "arrived in san fierro"),
        ))
        expect(final, "arrived-in-sf", 1, final["saw_arrived"])
    elif scenario in ("ask-for-ride/downtown-traffic", "ask-for-ride/downtown-junction"):
        short = scenario.endswith("-junction")
        steps = [("Hurry", lambda r: r["event"] == "GPS driving" and r["hurry"] and
                  r["remaining_m"] > (230 if short else 1000))]
        if short:
            steps.extend([("first turn", lambda r: r["event"] == "junction entry" and r["z"] > 10
                           and hypot(r["x"] - 1769, r["y"] + 1470) < 12),
                          ("exit lane", lambda r: r["event"] == "junction exit" and r["z"] > 10
                           and hypot(r["x"] - 1749, r["y"] + 1440) < 12)])
        steps.append(("arrival", lambda r: r["event"] == "arrived downtown" and r["phase"] == 5))
        in_order(rows, steps)
        expect(final, "cross-traffic", True, final["moving_cars"] >= (4 if short else 10) and final["crossing_cars"] >= 1)
        expect(final, "timely-arrival", True, 0 < final["travel_ms"] <= (35000 if short else 120000)
               and final["remaining_m"] <= 31)
        expect(final, "no-reposition", 0, final["reposition_count"])
        expect(final, "vehicle-health", True, final["health"] >= 700)
    elif scenario == "ask-for-ride/dense-traffic":
        in_order(rows, (
            ("full queue", lambda r: r["event"] == "queue spawned" and r["blockers"] == 8),
            ("mid-pass", lambda r: r["event"] == "passed traffic" and 0 < r["passed"] < 8),
            ("queue cleared", lambda r: r["event"] == "passed traffic" and r["passed"] == 8),
            ("open road", lambda r: r["event"] == "open road" and r["x"] <= 2352),
        ))
        expect(final, "swift-pass", True, 0 < final["travel_ms"] <= 8500 and final["west_mps"] >= 14)
        expect(final, "cleared-cars", True, 2.1 <= final["clearance_m"] < 6)
        for key in ("gps_route_switches", "reverse_count", "reposition_count"):
            expect(final, key, 0, final[key])
    elif scenario == "ask-for-ride/overtake-stopped-car":
        in_order(rows, (
            ("blocker spawned", lambda r: r["event"] == "stopped car spawned ahead"),
            ("overtook cleanly", lambda r: r["event"] == "overtook stopped car cleanly"),
        ))
        expect(final, "overtook-cleanly", 1, final["overtook_cleanly"])
        expect(final, "zero-gps-switches", 0, final["gps_route_switches"])
        expect(final, "zero-reverses", 0, final["reverse_count"])
