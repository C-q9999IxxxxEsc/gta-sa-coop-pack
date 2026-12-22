"""Evidence verifier for live SelfDriving.asi scenarios."""
from .temporal import expect, in_order


def verify(artifacts, result, rows):
    if result["verdict"] != "PASS":
        return
    in_order(rows, [(event, lambda r, event=event: r["event"] == event) for event in (
        "driving my car", "took over", "recording ended", "driving again", "stopped at waypoint")])
    final = rows[-2]
    expect(final, "drove", True, final["max_driven_m"] > 180)
    expect(final, "recorded after takeover", True, 9500 <= final["recorded_after_ms"] <= 11500)
    expect(final, "still driving", 1, final["seated"])
