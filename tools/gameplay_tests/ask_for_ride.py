"""Evidence verifier for live AskForRide.asi autonomous driving probe scenarios."""
from math import hypot

from .temporal import expect, in_order


def verify(artifacts, result, rows):
    if result["verdict"] != "PASS":
        return
    scenario = result["scenario"]
    final = rows[-2]
    if scenario == "ask-for-ride/waypoint-ride-and-exit":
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
