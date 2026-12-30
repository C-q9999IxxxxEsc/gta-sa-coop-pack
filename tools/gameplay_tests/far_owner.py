"""Verdict of ambient/far-owner: population, authority and identity of a civilian far from the other player.

FAIL means the game contradicted the expected ownership rules, SETUP_ERROR that the run cannot tell.
"""
import re

from .temporal import Violation, exactly_once, in_order

# Observer step -> planned distance between the players and whether the guest leaves its street to the host.
# The guest stops making people within 60 m of the host and starts again at 90 m (Population.cpp).
BAND = {"far": (1000, False), "in-100": (100, False), "in-75": (75, False), "in-50": (50, True),
        "out-75": (75, True), "out-100": (100, False)}
TAIL_MS = 4000  # the end of each stay, when the street has settled
SLIP_S = .35    # tolerated difference between the clip and the animation time that passed
LOG = re.compile(r"\[(\d\d):(\d\d):(\d\d)\.(\d{3})\] \w+ (.*)")


def wrap(seconds, total):
    """Shortest signed distance on a looped clip."""
    return (seconds + total / 2) % total - total / 2


def change(before, after):
    """What happened to the tracked civilian between two rows of one client. Handles carry a slot and a generation."""
    if not after["live"]:
        return "missing"
    if after["handle"] != before["handle"]:
        return "slot-reused" if after["handle"] >> 8 == before["handle"] >> 8 else "replaced"
    if after["model"] != before["model"]:
        return "replaced"
    if after["owner"] != before["owner"]:
        return "new-owner"
    if after["net_id"] == before["net_id"]:
        return None
    return "announced" if not before["net_id"] else "withdrawn" if not after["net_id"] else "renumbered"


def follow(rows, allowed):
    """Check every identity change of one tracked copy. `allowed` maps a change to the events it must come after."""
    seen = []
    for before, after in zip(rows, rows[1:]):
        kind = change(before, after) if before["live"] else None
        if not kind:
            if not before["live"] and after["live"]:
                raise Violation(after, "actor-replaced", "no civilian after the old one left", after["handle"])
            continue
        gate = allowed.get(kind)
        if gate is None or kind in seen or (gate and not any(r["event"] == gate for r in rows[:rows.index(after)])):
            raise Violation(after, f"actor-{kind}", "the same civilian", f"{identity(before)} -> {identity(after)}")
        seen.append(kind)
    return seen


def identity(row):
    return f"{row['owner']}:{row['net_id']:04x}/{row['handle']}" if row["live"] else "none"


def continuous_clip(rows):
    """One looped clip without a stop, a restart or a second copy of it."""
    for row in rows:
        if not row["clip"] or row["clip_fading"]:
            raise Violation(row, "clip-running", "action playing", "no action")
    for before, after in zip(rows, rows[1:]):
        slip = wrap(after["clip_time"] - before["clip_time"] - (after["anim_clock"] - before["anim_clock"]),
                    after["clip_total"])
        if abs(slip) > SLIP_S or after["clip_instance"] != before["clip_instance"]:
            raise Violation(after, "clip-restarted", "continuous action",
                            f"{before['clip_time']:.2f} s -> {after['clip_time']:.2f} s, slip {slip:.2f} s")


def between(rows, first, last):
    return rows[rows.index(first):rows.index(last) + 1]


def named(rows, event):
    """The event if the run got that far, else None."""
    return exactly_once(rows, event) if any(r["event"] == event for r in rows) else None


def environment(rows):
    """A mission, a scene or an empty-street density would explain missing people by itself."""
    for role, trace in rows.items():
        for row in trace:
            for field in ("mission", "scene", "on_mission", "host_mission"):
                if row[field]:
                    raise ValueError(f"{role}: {field} active at {row['elapsed_ms']} ms, distance cannot be judged")
            if row["ped_density"] <= 0:
                raise ValueError(f"{role}: pedestrian density is {row['ped_density']} at {row['elapsed_ms']} ms")
            if row["asked_net"] == 0 and row["target"] in ("mirror", "handed"):
                raise ValueError(f"{role}: network lookup without an ID")


def generation(log):
    """(now_ms, handed over?) for each switch in the guest's coop.log, on the clock of the timelines."""
    base, switches = None, []
    for match in filter(None, map(LOG.match, log)):
        h, m, s, ms, text = match.groups()
        wall = ((int(h) * 60 + int(m)) * 60 + int(s)) * 1000 + int(ms)
        if clock := re.fullmatch(r"far-owner clock (\d+)", text):
            base = int(clock[1]) - wall
        elif text.startswith("Population generation "):
            switches.append((wall, text.startswith("Population generation handed over")))
    if base is None:
        raise ValueError("guest log has no clock marker")
    return [(wall + base, off) for wall, off in switches]


def population(report, rows, log):
    """Compare each client's own street at every distance; the same distance is visited on the way in and out."""
    switches = generation(log)
    guest = next(role for role, c in report["clients"].items() if c["side"] == "guest")
    table = report["population"] = {}
    for step, (distance, expected) in BAND.items():
        stay = [r for r in rows["observer"] if r["step"] == step]
        if not stay:
            return False  # the run ended before this distance
        end = stay[-1]["now_ms"]
        entry = table[step] = {}
        for role, trace in rows.items():
            tail = [r for r in trace if end - TAIL_MS <= r["now_ms"] <= end]
            if len(tail) < 5:
                raise ValueError(f"{role}: only {len(tail)} samples at {step}")
            if any(abs(r["players_m"] - distance) > max(6, distance * .02) for r in tail):
                raise ValueError(f"{role}: players not {distance} m apart at {step}")
            entry[role] = {k: round(sum(r[k] for r in tail) / len(tail), 1) for k in ("own", "own_announced", "theirs")}
            entry[role]["ped_density"] = tail[-1]["ped_density"]
        off = [state for at, state in switches if at <= end]
        entry["guest_makes_people"] = not (off and off[-1])
        row = stay[-1]
        if entry["guest_makes_people"] == expected:
            raise Violation(row, f"generation-{step}", "host covers the street" if expected else "guest makes people",
                            "guest makes people" if expected else "host covers the street")
        if step == "far":
            if entry[guest]["own"] <= 0:
                raise Violation(row, "far-population", "guest has its own people", entry[guest])
            for role in rows:
                if entry[role]["theirs"] or entry[role]["own_announced"]:
                    raise Violation(row, "far-isolation", "no shared people at 1000 m", f"{role}: {entry[role]}")
    return True


def authority(report, rows):
    """Initial announcement, continuity on both clients and the change of owner."""
    owner, observer = rows["owner"], rows["observer"]
    local = {role: report["clients"][role]["local"] for role in rows}
    mine = [r for r in owner if r["target"] == "own" and r["handle"] >= 0]
    while mine and not mine[0]["live"]:
        mine.pop(0)
    if not mine:
        return False
    follow(mine, {"announced": "", "missing": "transfer requested"})
    running = named(mine, "action running")
    if not running:
        return False
    if any(r["net_id"] or r["owner"] != local["owner"] for r in mine[:mine.index(running) + 1]):
        raise Violation(running, "far-identity", f"{local['owner']}:0000", identity(running))
    if running["players_m"] < 900:
        raise ValueError("action did not start far away")
    asked = named(mine, "transfer requested")
    held = between(mine, running, asked or [r for r in mine if r["live"]][-1])
    continuous_clip(held)
    announced = named(mine, "announcement")
    copy = [r for r in observer if r["target"] == "mirror"]
    if not announced or not copy:
        return False
    first = report["announced_id"] = announced["net_id"]
    found = exactly_once(copy, "mirror found")
    if (found["owner"], found["net_id"]) != (local["owner"], first) or found["model"] != announced["model"]:
        raise Violation(found, "mirror-identity", f"{local['owner']}:{first:04x}", identity(found))
    offered = named(copy, "transfer offered")
    follow(copy, {"new-owner": "transfer offered", "announced": "transfer offered", "renumbered": "transfer offered"})
    seen = [r for r in copy[:copy.index(offered) + 1] if r["clip"]] if offered else [r for r in copy if r["clip"]]
    if seen:
        watched = between(copy, seen[0], offered or [r for r in copy if r["live"]][-1])
        continuous_clip(watched)
        start = seen[0]
        lag = wrap(start["clip_time"] - start["sync_time"] - start["age_ms"] / 1000, start["clip_total"])
        report["mirror_clip_lag_s"] = round(lag, 2)
        if start["sync_time"] < 0 or abs(lag) > .75:
            raise Violation(start, "clip-restarted", "copy joins the running action", f"{lag:.2f} s off its owner")
    adopted = named(copy, "adopted")
    handed = named(owner, "handed copy")
    if not adopted or not handed:
        return False
    second = report["new_id"] = adopted["net_id"]
    if (adopted["owner"] != local["observer"] or not second or second == first or
            (handed["owner"], handed["net_id"]) != (local["observer"], second) or handed["model"] != adopted["model"]):
        raise Violation(adopted, "new-owner", f"{local['observer']} with a new ID", f"{identity(adopted)}, {identity(handed)}")
    follow([r for r in owner if r["target"] == "handed"], {})
    after = [r for r in copy[copy.index(adopted):] if r["live"]]
    walked = max(((r["pos"][0] - adopted["pos"][0]) ** 2 + (r["pos"][1] - adopted["pos"][1]) ** 2) ** .5 for r in after)
    # Reported, not judged: whether the pose ends belongs to the activity's own cleanup test.
    report["after_transfer"] = dict(walked_m=round(walked, 2), pose_kept=bool(after[-1]["clip"] and not after[-1]["clip_fading"]))
    in_order(owner, [(e, lambda r, e=e: r["event"] == e) for e in
                     ("action running", "announcement", "transfer requested", "handed copy")])
    return True


def compare(report, results, rows, log):
    # "ready" and "removed" rows have no scene details.
    rows = {role: [r for r in trace if "now_ms" in r] for role, trace in rows.items()}
    if not all(rows.values()):
        raise ValueError("a client recorded no samples")
    environment(rows)
    try:
        report["step"] = "population"
        complete = population(report, rows, log)
        report["step"] = "authority"
        complete = authority(report, rows) and complete
    except Violation as error:
        report.update(verdict="FAIL", step=error.details["assertion"], actual=str(error), divergence=error.details)
        return
    failed = [(role, r) for role, r in results.items() if r["verdict"] != "PASS"]
    if failed:
        role, result = failed[0]
        report.update(verdict="FAIL", step=result["step"], actual=f"{role}: {result['actual']}")
        return
    if not complete:
        raise ValueError("both probes passed but evidence is missing")
    end = report["after_transfer"]
    report.update(verdict="PASS", actual=(
        f"ID 0 -> {report['announced_id']:04x} on approach, {report['new_id']:04x} after transfer; then walked "
        f"{end['walked_m']} m, pose {'KEPT' if end['pose_kept'] else 'ended'}"))


def verify_pair(artifacts, report, results, rows):
    guest = next(role for role, c in report["clients"].items() if c["side"] == "guest")
    log = (artifacts / guest / "coop.log").read_text(encoding="utf-8-sig", errors="replace").splitlines()
    compare(report, results, rows, log)
