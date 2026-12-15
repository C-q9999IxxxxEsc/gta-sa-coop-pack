"""Discover cases without a build, then validate the selected case's own evidence."""
from dataclasses import dataclass
import json
from pathlib import Path
import re
from typing import Callable

from . import fair_police, gasoline


@dataclass(frozen=True)
class Suite:
    trigger: str = "in-game"
    target: str | None = None
    plugin: str | None = None
    verify: Callable | None = None


SUITES = {
    "fair-police": Suite("synthetic damage", "fair_police", "FairPolice", fair_police.verify),
    "gasoline": Suite("in-game fuel", "gasoline", "Gasoline", gasoline.verify),
}


def discover(root=Path(__file__).parent / "probe/cases"):
    cases = {}
    for path in sorted(root.glob("*/*.cpp")):
        name = path.relative_to(root).with_suffix("").as_posix()
        if not re.fullmatch(r"[a-z0-9-]+/[a-z0-9-]+", name):
            raise ValueError(f"invalid gameplay case path: {path}")
        cases[name] = SUITES.get(path.parent.name, Suite())
    return cases


def check(artifacts, run, scenario):
    suite = discover()[scenario]
    result = json.loads((artifacts / "result.json").read_text())
    if result["run_id"] != run or result["scenario"] != scenario:
        raise ValueError("stale or unrelated probe result")
    rows = [json.loads(line) for line in (artifacts / "timeline.jsonl").read_text().splitlines()]
    if not rows or any(row["run_id"] != run or row["scenario"] != scenario for row in rows):
        raise ValueError("missing, stale or unrelated timeline")
    if result["verdict"] not in ("PASS", "FAIL", "SETUP_ERROR"):
        raise ValueError("unknown probe verdict")
    result["startup_ms"] = result["elapsed_ms"] - result["scenario_ms"] - result["reset_ms"]
    result["clean"] = (rows[-1]["event"] == "removed" and rows[-1]["step"] == "reset"
                       and rows[-1]["world"] == result["world"] and result["verdict"] != "SETUP_ERROR")
    if result["verdict"] == "SETUP_ERROR":
        return result
    if result["verdict"] == "PASS":
        if (len(rows) < 3 or rows[-1]["event"] != "removed" or rows[-1]["step"] != "reset"
                or rows[-2]["step"] != result["step"] or rows[-2]["event"] != "all conditions satisfied"
                or not any(r["step"] == result["step"] and r["event"] == "enter" for r in rows[:-2])
                or any(r["world"] != result["world"] for r in rows if r["step"] != "ready")):
            raise ValueError("world changed or completion/reset missing")
    if suite.verify:
        suite.verify(artifacts, result, rows)
    return result
