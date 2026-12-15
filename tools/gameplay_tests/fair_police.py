"""Cross-check driver response cases against the real ASI's dispatch log."""
import hashlib
import struct

MODELS = {"fair-police/bike-response": 523, "fair-police/car-response": 596}
HEADER = struct.Struct("<8s32s4i2I")  # Flight.h, v1


def capture(path, run, hit):
    data = path.read_bytes()
    if len(data) < HEADER.size + 4:
        raise ValueError("incomplete dispatch capture")
    magic, source, model, victim, suspect, officer, truncated, ticks = HEADER.unpack_from(data)
    if (magic != b"FPFLT001" or source != run.encode("ascii") or model != hit["vehicle_model"]
            or [victim, suspect, officer] != [hit[role]["handle"] for role in ("victim", "suspect", "officer")]
            or not 1 <= ticks <= 4096):
        raise ValueError("stale or unrelated dispatch capture")
    return dict(file=path.name, ticks=ticks, truncated=bool(truncated), sha256=hashlib.sha256(data).hexdigest())


def verify(artifacts, result, rows):
    hits = [row for row in rows if row["event"] == "synthetic damage"]
    if len(hits) != 1 or hits[0]["world"] != result["world"]:
        raise ValueError("expected one trigger in the tested world")
    hit = hits[0]
    model = MODELS.get(result["scenario"])
    if (model is not None and hit["vehicle_model"] != model) or hit["seat"] != -1 or not hit["patrol_seat"]:
        raise ValueError("wrong patrol vehicle or driver")
    cop, suspect, victim = (hit[key]["handle"] for key in ("officer", "suspect", "victim"))
    result["capture"] = capture(artifacts / "dispatch.fpf", result["run_id"], hit)
    log = (artifacts / "FairPolice.log").read_text()
    lines = [line for line in log.splitlines() if f"/{victim} suspect=" in line and f"/{suspect} cop=" in line]
    result["dispatch"] = lines
    if result["verdict"] == "FAIL":
        if result["step"] == "selection" and not result["assignments"] and lines:
            result["actual"] = lines[-1].split("status=")[-1].partition(" ")[2]
        elif rows[-1]["step"] == "reset":
            last = rows[-2]
            result["actual"] += (f"; slots={last['slots']} child={last['child']} seat={last['seat']}"
                                 f" target={last['target']} walk={last['walk_m']:.2f}m")
        return

    # A successful script command, even with a matching log, is not a gameplay pass.
    assignments = [r for r in rows if r["event"] == "assign"]
    if (len(assignments) != 1 or result["assignments"] != 1 or assignments[0]["selected"] != cop
            or assignments[0]["assigned_target"] != suspect or not assignments[0]["token"]):
        raise ValueError("missing, wrong or duplicate assignment")
    if (len({line.split()[0] for line in lines}) != 1 or any(f"/{cop} branch=" not in line for line in lines)
            or [line.split()[-1] for line in lines if not line.endswith(" streaming")] != ["issued", "confirmed", "finished"]):
        raise ValueError("incomplete or conflicting dispatch log")
    evidence = iter(rows)
    for label, matches in (
        ("baseline", lambda r: r["event"] == "seeded" and r["seat"] == -1 and r["patrol_seat"]),
        ("trigger", lambda r: r is hit),
        ("assignment", lambda r: r is assignments[0]),
        ("exit", lambda r: r["slots"][3] == 1000 and r["child"] == 704 and r["target"] == suspect),
        ("dismount", lambda r: r["slots"][3:] == [1000, 912] and r["target"] == suspect and r["foot"] and r["seat"] == -2),
        ("release", lambda r: r["event"] == "retire" and r["retire_mode"] == 2),
        ("patrol", lambda r: r is rows[-2] and r["step"] == "patrol"
         and r["slots"] == [-1, -1, -1, -1, 912] and r["walk_m"] >= 1.5),
    ):
        if not any(matches(row) for row in evidence):
            raise ValueError(f"missing or out-of-order {label} evidence")
    starts = [i for i, row in enumerate(rows) if row["event"] == "walk start" and row["step"] == "patrol"]
    if not starts or rows[-2]["game_ms"] - rows[starts[-1]]["game_ms"] < 800:
        raise ValueError("missing sustained patrol movement")
    for row in rows[starts[-1]:-1]:
        if (row["slots"] != [-1, -1, -1, -1, 912] or not row["foot"] or row["busy"]
                or row["move"] != 4 or not row["eligible"] or row["status"] != 7):
            raise ValueError("interrupted patrol movement")
