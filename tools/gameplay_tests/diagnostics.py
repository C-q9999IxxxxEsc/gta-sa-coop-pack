"""Compact, read-only failure context for a saved run. Never execute recorded commands."""
from collections import Counter
import json
import subprocess

from . import native


DECISIONS = ("cruise", "approach", "yield", "commit", "clear", "queue", "recover")
CONFLICTS = ("clear", "traffic", "crossing", "pedestrian", "wall", "rear", "bend")


def traffic_stop(rows):
    """Keep the scene before recovery moves the car or the ride gets released."""
    for i in reversed(range(len(rows))):
        row = rows[i]
        if not (row["event"] in ("stalled", "driver left the ride", "passenger left the ride",
                                 "lost ride before arrival") or
                (row["event"] == "recovery change" and row.get("recovery") == 1)):
            continue
        if "nearby" not in row:
            continue
        closest = sorted(row["nearby"], key=lambda ob: ob["ahead"]**2 + ob["right"]**2)[:6]
        tracked = {(ob["kind"], ob["id"]) for ob in closest}
        history = []
        for j in range(i, -1, -1):
            sample = rows[j]
            if row["game_ms"] - sample["game_ms"] > 2000:
                break
            if "nearby" not in sample:
                continue
            positions = {f"{ob['kind']}:{ob['id']}": [round(ob["ahead"], 2), round(ob["right"], 2)]
                         for ob in sample["nearby"] if (ob["kind"], ob["id"]) in tracked}
            decision = sample.get("decision")
            history.append(dict(line=j + 1, ms=sample["game_ms"] - row["game_ms"], speed=sample["speed_mps"],
                                target=sample["target_mps"], ahead_right=positions,
                                decision=DECISIONS[decision] if decision in range(len(DECISIONS)) else decision,
                                front=sample.get("rays", [None] * 3)[2]))
        paths = {side: dict(meters=distance, conflict=CONFLICTS[reason] if reason in range(len(CONFLICTS)) else reason)
                 for side, (distance, reason) in zip(("lane", "left", "right"), row.get("candidates", []))}
        return {"stop": dict(line=i + 1, event=row["event"], history=history[::-1], closest=closest,
                             rays=row.get("rays"), candidates=paths, pursuit=row.get("pursuit"),
                             shift=row.get("shift"), lane_shift=row.get("lane_shift"))}
    return {}


def timeline(path, summary):
    rows = []
    with path.open(encoding="utf-8") as file:
        for line, text in enumerate(file, 1):
            try:
                row = json.loads(text)
            except json.JSONDecodeError:
                if summary["verdict"] in ("CRASH", "TIMEOUT") and not text.endswith("\n"):
                    break
                raise
            if row["run_id"] != summary["run_id"] or row["scenario"] != summary["scenario"]:
                raise ValueError(f"unrelated timeline at line {line}")
            rows.append(row)
    if failure := summary.get("divergence"):
        matches = [i for i, row in enumerate(rows)
                   if all(row.get(key) == failure[key] for key in ("elapsed_ms", "event", "tick"))]
        if len(matches) != 1:
            raise ValueError("missing or ambiguous divergence in timeline")
        focus, label = matches[0], "divergence_line"
    else:
        focus = next((i for i in reversed(range(len(rows))) if rows[i]["step"] != "reset"), None)
        if focus is None:
            return {}
        label = "last_event_line"
    # Show changes around the event, retaining identifiers and clock readings.
    context = []
    previous = {}
    for i in range(max(0, focus - 3), min(len(rows), focus + 2)):
        row = rows[i]
        fields = {k: v for k, v in row.items() if k not in ("run_id", "scenario", "nearby")
                  and (k in ("tick", "event", "step", "elapsed_ms") or previous.get(k) != v)}
        context.append(dict(line=i + 1, **fields))
        previous = row
    result = {label: focus + 1, "timeline_changes": context}
    if summary["scenario"].startswith("ask-for-ride/downtown-"):
        result.update(traffic_stop(rows[:focus + 1]))
    return result


def describe(directory):
    summary = json.loads((directory / "summary.json").read_text(encoding="utf-8"))
    result = {k: summary[k] for k in ("run_id", "verdict", "seed")}
    if "checks" in summary:
        checks = summary["checks"]
        result.update(kind=summary["kind"], trials=summary["trials"],
                      counts=dict(Counter(c["status"] for c in checks)),
                      checks=[c for c in checks if c["status"] != "PASS"])
        return result
    for key in ("scenario", "step", "expected", "actual", "divergence", "rerun", "build", "clean", "capture"):
        if key in summary:
            result[key] = summary[key]
    if summary.get("kind") == "coop":
        result.update({k: summary[k] for k in ("kind", "observer", "clients", "sender", "sequence", "officer_owner",
                                              "officer_net_id", "suspect_net_id", "owner_age_ms", "network",
                                              "identity_change")
                       if k in summary})
        for role, client in result.get("clients", {}).items():
            if role not in ("observer", "owner"):
                raise ValueError("unknown paired role")
            folder = directory / role
            if (folder / "timeline.jsonl").exists():
                context = timeline(folder / "timeline.jsonl", {**summary, "divergence": None})
                if "last_event_line" in context:
                    client["last_event_line"] = context["last_event_line"]
            replay_command(folder, client)
        return result
    result.update(timeline(directory / "timeline.jsonl", summary))
    replay_command(directory, result)
    return result


def replay_command(directory, result):
    capture = result.get("capture")
    if capture and not capture["truncated"]:
        path = directory / capture["file"]
        if path.parent != directory or native.digest(path) != capture["sha256"]:
            raise ValueError("capture differs from verified run")
        if capture.get("triggered", True):
            result["replay_current_source"] = subprocess.list2cmdline(["python", "tools/test.py", "--replay", str(path)])
