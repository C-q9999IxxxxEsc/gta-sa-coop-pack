"""Evidence verifier for live PedRobbery.asi gameplay probe scenarios."""
from .temporal import expect, in_order


def verify(artifacts, result, rows):
    if result["verdict"] != "PASS":
        return
    in_order(rows, (
        ("driver prompt decoupled", lambda r: r["event"] == "driver prompt decoupled"),
        ("civilian greeted", lambda r: r["event"] == "civilian greeted friendly"),
        ("robbery reaction", lambda r: r["event"] == "robbery reaction triggered"),
        ("interaction clean", lambda r: r["event"] == "ped-robbery interaction clean"),
    ))
    final = rows[-2]
    expect(final, "standalone-no-extensions", 0, final["ext_count"])
    expect(final, "driver-decoupled", 1, final["saw_driver_no_ride"])
    expect(final, "civilian-friendly", 1, final["saw_friendly"])
    expect(final, "robbery-triggered", 1, final["saw_rob_reaction"])
