"""Cross-check driver response cases against the real ASI's dispatch log."""
import math
import re
import struct

from . import capture as flight
from .temporal import exactly_once, in_order

MODELS = {"fair-police/bike-response": 523, "fair-police/car-response": 596}


def capture(path, run, hit, *, role=None, require_complete=True):
    label = f"{role}/{path.name}" if role else path.name
    info, identity, payload = flight.read(path, run, b"FPFLT001")
    # Flight.h: frame, marker, token and six list lengths even for an empty pool.
    if len(payload) < info["ticks"] * (120 + 8 + 6 * 4):
        raise ValueError(f"{label}: incomplete dispatch capture")
    if identity != [hit["vehicle_model"], *(hit[k]["handle"] for k in ("victim", "suspect", "officer"))]:
        raise ValueError(f"{label}: stale or unrelated dispatch capture")
    if require_complete:
        if info["truncated"]:
            raise ValueError(f"{label}: truncated dispatch capture")
        meta = flight.validate("fair_police", path, role=role)
        expected_role = role or "solo"
        if meta["role"] != expected_role:
            raise ValueError(f"{label}: expected capture role {expected_role!r}, observed {meta['role']!r}")
        if meta["world"] != hit["world"]:
            raise ValueError(f"{label}: capture world {meta['world']} disagrees with timeline world {hit['world']}")
        if "local" in hit and meta["local"] != hit["local"]:
            raise ValueError(f"{label}: capture local player {meta['local']} disagrees with timeline {hit['local']}")
        if meta["ticks"] != info["ticks"]:
            raise ValueError(f"{label}: capture tick count mismatch")
        if role:
            for key in ("victim", "suspect", "officer"):
                ent = hit.get(key)
                if not ent:
                    continue
                if "owner" in ent and meta[f"{key}_owner"] != ent["owner"]:
                    raise ValueError(f"{label}: capture {key} owner mismatch")
                if key != "victim" and "net_id" in ent and meta[f"{key}_net_id"] != ent["net_id"]:
                    raise ValueError(f"{label}: capture {key} net_id mismatch")
        info["metadata"] = meta
    return info


def verify(artifacts, result, rows):
    hits = [row for row in rows if row["event"] == "synthetic damage"]
    if len(hits) != 1 or hits[0]["world"] != result["world"]:
        raise ValueError("expected one trigger in the tested world")
    hit = hits[0]
    model = MODELS.get(result["scenario"])
    if (model is not None and hit["vehicle_model"] != model) or hit["seat"] != -1 or not hit["patrol_seat"]:
        raise ValueError("wrong patrol vehicle or driver")
    cop, suspect, victim = (hit[key]["handle"] for key in ("officer", "suspect", "victim"))
    passed = result["verdict"] == "PASS"
    result["capture"] = capture(artifacts / "dispatch.fpf", result["run_id"], hit, require_complete=passed)
    log = (artifacts / "FairPolice.log").read_text()
    lines = [line for line in log.splitlines() if f"/{victim} suspect=" in line and f"/{suspect} cop=" in line]
    result["dispatch"] = lines
    if not passed:
        if result["step"] == "selection" and not result["assignments"] and lines:
            result["actual"] = lines[-1].split("status=")[-1].partition(" ")[2]
        elif rows[-1]["step"] == "reset":
            last = rows[-2]
            result["actual"] += (f"; slots={last['slots']} child={last['child']} seat={last['seat']}"
                                 f" target={last['target']} walk={last['walk_m']:.2f}m")
        return

    verify_response(result, rows, hit, lines, rows[-2])


def verify_response(result, rows, hit, lines, patrol):
    cop, suspect = (hit[key]["handle"] for key in ("officer", "suspect"))
    # A successful script command, even with a matching log, is not a gameplay pass.
    assignments = [r for r in rows if r["event"] == "assign"]
    if (len(assignments) != 1 or result["assignments"] != 1 or assignments[0]["selected"] != cop
            or assignments[0]["assigned_target"] != suspect or not assignments[0]["token"]):
        raise ValueError("missing, wrong or duplicate assignment")
    if (len({line.split()[0] for line in lines}) != 1 or any(f"/{cop} branch=" not in line for line in lines)
            or [line.split()[-1] for line in lines if not line.endswith(" streaming")] != ["issued", "confirmed", "finished"]):
        raise ValueError("incomplete or conflicting dispatch log")
    in_order(rows, (
        ("baseline", lambda r: r["event"] == "seeded" and r["seat"] == -1 and r["patrol_seat"]),
        ("trigger", lambda r: r is hit),
        ("assignment", lambda r: r is assignments[0]),
        ("exit", lambda r: r["slots"][3] == 1000 and r["child"] == 704 and r["target"] == suspect),
        ("dismount", lambda r: r["slots"][3:] == [1000, 912] and r["target"] == suspect and r["foot"] and r["seat"] == -2),
        ("release", lambda r: r["event"] == "retire" and r["retire_mode"] == 2),
        ("patrol", lambda r: r is patrol and r["step"] == "patrol"
         and r["slots"] == [-1, -1, -1, -1, 912] and r["walk_m"] >= 1.5),
    ))
    finish = rows.index(patrol)
    release = max(i for i, r in enumerate(rows[:finish]) if r["event"] == "retire" and r["retire_mode"] == 2)
    starts = [i for i in range(release + 1, finish) if rows[i]["event"] == "walk start" and rows[i]["step"] == "patrol"]
    if not starts or patrol["game_ms"] - rows[starts[-1]]["game_ms"] < 800:
        raise ValueError("missing sustained patrol movement")
    origin = rows[starts[-1]]
    for row in rows[starts[-1]:finish + 1]:
        if (row["slots"] != [-1, -1, -1, -1, 912] or not row["foot"] or row["busy"]
                or row["move"] != 4 or not row["eligible"] or row["status"] != 7):
            raise ValueError("interrupted patrol movement")

    def officer_xy(row):
        officer = row.get("officer")
        if not isinstance(officer, dict) or officer.get("handle") != cop:
            raise ValueError("patrol endpoint does not belong to the assigned officer")
        pos = officer.get("pos")
        if (not isinstance(pos, (list, tuple)) or len(pos) < 2
                or not all(isinstance(v, (int, float)) and not isinstance(v, bool) and math.isfinite(v) for v in pos[:2])):
            raise ValueError("invalid or non-finite patrol officer position")
        return pos[:2]

    moved = math.dist(officer_xy(origin), officer_xy(patrol))
    # Coordinates on Grove Street are rounded to centimetres in the JSON stream.
    if moved + 0.03 < 1.5 or not math.isclose(moved, patrol["walk_m"], abs_tol=.03):
        raise ValueError("patrol distance disagrees with officer positions")
    return origin


def verify_pair(artifacts, report, results, rows):
    logs = {}
    clients = report["clients"]
    for role in results:
        folder = artifacts / role
        logs[role] = (folder / "FairPolice.log").read_text().splitlines()
        anchor = exactly_once(rows[role], "synthetic damage" if role == "observer" else "pair announced")
        receipts = [r for r in rows[role] if r["event"] == "nomination received"]
        triggered = role == "observer" or bool(receipts)
        info = capture(folder / "dispatch.fpf", report["run_id"], anchor, role=role, require_complete=triggered)
        if info["truncated"]:
            raise ValueError(f"{role}/dispatch.fpf: truncated dispatch capture")
        if role == "owner" and triggered:
            if len(receipts) != 1:
                raise ValueError(f"owner/dispatch.fpf: expected one receipt, observed {len(receipts)}")
            meta = info["metadata"]
            receipt = receipts[0]
            if (not meta["has_receipt"] or meta["sender"] != receipt["sender"]
                    or meta["packet"] != receipt["packet"]
                    or meta["received_ms"] != receipt["received_ms"]):
                raise ValueError("owner/dispatch.fpf: decoded receipt disagrees with timeline")
        info["triggered"] = triggered
        clients[role]["capture"] = info
    try:
        compare_pair(report, results, rows, logs)
    except ValueError as exc:
        traces = {role: c["timeline"] for role, c in clients.items()}
        report.update(verdict="FAIL", actual=str(exc),
                      divergence=dict(assertion=report["step"], actual=str(exc), traces=traces))
        return
    if not clients["owner"]["capture"]["triggered"]:
        raise ValueError("owner/dispatch.fpf: untriggered capture on passing paired run")


def compare_pair(report, results, rows, logs):
    """Correlate by sender, sequence and (owner, net_id), never cross-client handles or clocks."""
    observer, owner = rows["observer"], rows["owner"]
    clients = report["clients"]
    sender, recipient = clients["observer"]["local"], clients["owner"]["local"]
    report["step"] = "pair-identity"
    announced = exactly_once(owner, "pair announced")
    resolved = exactly_once(observer, "pair resolved")
    hit = exactly_once(observer, "synthetic damage")
    suspect, cop = (announced[k]["net_id"] for k in ("suspect", "officer"))
    if not suspect or not cop or suspect == cop:
        raise ValueError("missing or duplicate network NPC IDs")
    entities = dict(victim=(sender, 0), suspect=(recipient, suspect), officer=(recipient, cop))
    for role, anchor in (("owner", announced), ("observer", hit)):
        if anchor["vehicle_model"] != MODELS[report["scenario"]] or anchor["seat"] != -1 or not anchor["patrol_seat"]:
            raise ValueError(f"{role}: expected stable driver")
        for key, identity in entities.items():
            entity = anchor[key]
            if (entity["owner"], entity["net_id"]) != identity or not entity["alive"]:
                raise ValueError(f"{role}: wrong {key} at trigger")
    in_order(observer, (("resolved", lambda r: r is resolved), ("seeded", lambda r: r["event"] == "seeded"),
                        ("trigger", lambda r: r is hit)))

    def check_identity(trace, start, row, key):
        entity = row.get(key)
        if not entity:
            raise ValueError(f"{key} missing at {row['event']}")
        current = entity["owner"], entity["net_id"]
        if current != entities[key]:
            role = "owner" if trace is owner else "observer"
            report["identity_change"] = dict(role=role, line=trace.index(row) + 1, entity=key,
                                             before=entities[key], after=current)
            raise ValueError(f"{role}: {key} changed from {entities[key]} to {current} at {row['event']}")
        if entity["handle"] != start[key]["handle"]:
            raise ValueError(f"{key} handle changed at {row['event']}")

    def same_entities(trace, start, end):
        if trace.index(start) > trace.index(end):
            raise ValueError(f"{start['event']} after {end['event']}")
        for row in trace[trace.index(start):trace.index(end) + 1]:
            for key in entities:
                check_identity(trace, start, row, key)

    same_entities(observer, resolved, hit)
    report.update(sender=sender, officer_owner=recipient, officer_net_id=cop, suspect_net_id=suspect)

    def prefix(anchor):
        def ref(key):
            ent = anchor[key]
            return f"{ent['owner']}:{ent['net_id']:04x}/{ent['handle']}"
        return f"victim={ref('victim')} suspect={ref('suspect')} cop={ref('officer')} branch=short "

    report["step"] = "nomination"
    decisions = [line for line in logs["observer"] if f"victim={sender}:0000/{hit['victim']['handle']} " in line]
    nominations = [line for line in decisions if line.endswith(" nominated")]
    if len(nominations) != 1 or prefix(hit) not in nominations[0]:
        raise ValueError(f"expected one nomination for {recipient}:{cop:04x}, observed {decisions}")
    match = re.fullmatch(r"seq=(\d+) .*", nominations[0])
    if not match:
        raise ValueError("missing nomination sequence")
    sequence = int(match.group(1))
    report["sequence"] = sequence
    report["step"] = "receipt"
    receipt = exactly_once(owner, "nomination received")
    observed = hit["officer"]["state_ms"]
    expected = struct.pack("<BBIHHHIBB", 1, recipient, sequence, 0, suspect, cop, observed, recipient, 0)
    if receipt["sender"] != sender or receipt["packet"] != list(expected):
        raise ValueError(f"FPOL mismatch for sender={sender} seq={sequence}")
    age = report["owner_age_ms"] = (receipt["received_ms"] - observed) & 0xFFFFFFFF
    if age > 1000 and not report.get("network"):
        raise ValueError(f"stale nomination: owner measured {age} ms")
    report["step"] = "owner-decision"
    same_entities(owner, announced, receipt)
    lines = [line for line in logs["owner"] if line.startswith(f"seq={sequence} ")]
    if age > 1000:
        if len(lines) != 1 or not lines[0].endswith(" stale or unresolved"):
            raise ValueError(f"expected rejection at age {age} ms, observed {lines}")
        report["step"] = "stale-recovery"
        notice = exactly_once(observer, "expired notification")
        end = exactly_once(observer, "mirror still seated")
        in_order(observer, (("trigger", lambda r: r is hit), ("notice", lambda r: r is notice),
                            ("recovery", lambda r: r is end)))
        if end["elapsed_ms"] - notice["elapsed_ms"] < 1500 or end["officer"]["age_ms"] > 500:
            raise ValueError("missing fresh mirror state after recovery window")
        for role, anchor in (("owner", announced), ("observer", hit)):
            trace = rows[role]
            same_entities(trace, anchor, trace[-2])
            if (results[role]["verdict"] != "PASS" or results[role]["assignments"] or
                    any(r["event"] == "assign" or r["seat"] != -1 or not r["patrol_seat"] or r["foot"]
                        for r in trace[trace.index(anchor):-1])):
                raise ValueError(f"{role}: expected no assignment or exit after expiry")
        report.update(verdict="PASS", actual=f"seq={sequence}, owner age {age} ms, rejected, both stayed seated")
        return
    if not lines or prefix(announced) not in lines[0] or not lines[0].endswith((" issued", " streaming", " not recorded")):
        raise ValueError(f"missing or conflicting owner decision: {lines[:1]}")
    report["step"] = "assignment"
    if results["observer"]["assignments"] or any(r["event"] == "assign" for r in observer):
        raise ValueError("observer assigned a mirror")
    assignment = exactly_once(owner, "assign")
    same_entities(owner, receipt, assignment)
    in_order(owner, (("announcement", lambda r: r is announced), ("receipt", lambda r: r is receipt),
                     ("assignment", lambda r: r is assignment)))
    if (results["owner"]["assignments"] != 1 or assignment["selected"] != announced["officer"]["handle"]
            or not assignment["token"]
            or assignment["assigned_target"] != announced["suspect"]["handle"]):
        raise ValueError("wrong assignment target or token")
    if any(prefix(announced) not in line for line in lines):
        raise ValueError("missing or conflicting owner decision")
    report["step"] = "ownership"
    for role, anchor in (("observer", hit), ("owner", announced)):
        trace = rows[role]
        for row in trace[trace.index(anchor):-1]:
            check_identity(trace, anchor, row, "officer")
    report["step"] = "owner-exit"
    target = announced["suspect"]["handle"]
    in_order(owner[:-1], (("assignment", lambda r: r is assignment),
                          ("leave task", lambda r: r["slots"][3] == 1000 and r["child"] == 704 and r["target"] == target),
                          ("owner on foot", lambda r: r["seat"] == -2 and r["foot"] and
                           r["slots"][3:] == [1000, 912] and r["target"] == target)))
    report["step"] = "mirror-exit"
    exited = exactly_once(observer, "mirror exited")
    if exited["seat"] != -2 or not exited["foot"] or not 0 < exited["elapsed_ms"] - hit["elapsed_ms"] <= 10000:
        raise ValueError("mirror did not exit after trigger")
    report["step"] = "retirement"
    if exactly_once(owner, "retire")["retire_mode"] != 2:
        raise ValueError("owner failed to resume patrol")
    report["step"] = "patrol"
    patrol = exactly_once(owner, "patrol confirmed")
    verify_response(results["owner"], owner, receipt, lines, patrol)
    report["step"] = "convergence"
    start = exactly_once(observer, "mirror walk start")
    end = exactly_once(observer, "mirror converged")
    in_order(observer, (("exit", lambda r: r is exited), ("start", lambda r: r is start), ("end", lambda r: r is end)))
    walked = math.dist(start["officer"]["pos"][:2], end["officer"]["pos"][:2])
    separation = math.dist(end["officer"]["pos"], owner[-2]["officer"]["pos"])
    if (end["game_ms"] - start["game_ms"] < 600 or end["walk_m"] < 1
            or not math.isclose(walked, end["walk_m"], abs_tol=.03)
            or not separation <= 3 or end["officer"]["age_ms"] > 500 or
            any(r["seat"] != -2 or not r["foot"] for r in observer[observer.index(start):-1])):
        raise ValueError("mirror movement or final position failed to converge")
    if any(r["verdict"] != "PASS" for r in results.values()):
        raise ValueError("incomplete two-client run")
    report.update(verdict="PASS", separation_m=round(separation, 3), actual=(
        f"seq={sequence}, owner age {age} ms, one assignment, patrol {patrol['walk_m']:.2f}m, "
        f"mirror {walked:.2f}m, final separation {separation:.2f}m"))
