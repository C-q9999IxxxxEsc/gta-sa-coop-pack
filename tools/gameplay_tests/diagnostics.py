"""Compact, read-only failure context for a saved run. Never execute recorded commands."""
from collections import Counter
import json
import subprocess

from . import native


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
        fields = {k: v for k, v in row.items() if k not in ("run_id", "scenario")
                  and (k in ("tick", "event", "step", "elapsed_ms") or previous.get(k) != v)}
        context.append(dict(line=i + 1, **fields))
        previous = row
    return {label: focus + 1, "timeline_changes": context}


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
