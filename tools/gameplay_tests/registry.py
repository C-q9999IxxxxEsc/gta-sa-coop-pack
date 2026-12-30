"""Discover cases without a build, then validate the selected case's own evidence."""
from dataclasses import dataclass
from importlib import import_module
import json
from pathlib import Path
import re
from typing import Callable

from . import far_owner, manifests, temporal


@dataclass(frozen=True)
class Suite:
    trigger: str = "in-game"
    target: str | None = None
    plugin: str | None = None
    verify: Callable | None = None
    outputs: tuple[str, ...] = ()
    hot_reload: bool = False
    verify_pair: Callable | None = None
    deps: tuple[tuple[str, str], ...] = ()
    without_mod: frozenset[tuple[str, str]] = frozenset()  # (scenario, role) of clients that play without the mod


# Two-client cases of the co-op client alone, so no mod manifest names their verifier.
CORE_PAIRS = {"ambient/far-owner": Suite("scripted far civilian", verify_pair=far_owner.verify_pair)}


def load_suite(spec):
    try:
        module = import_module("." + spec.verifier, __package__)
        verify = module.verify
    except (ImportError, AttributeError) as exc:
        raise ValueError(f"cannot load verifier {spec.verifier}.verify: {exc}") from exc
    if not callable(verify):
        raise ValueError(f"{spec.verifier}.verify is not callable")
    paired = getattr(module, "verify_pair", None)
    if paired is not None and not callable(paired):
        raise ValueError(f"{spec.verifier}.verify_pair is not callable")
    return Suite(spec.trigger, spec.target, spec.plugin, verify, spec.outputs, spec.hot_reload,
                 paired, spec.deps, frozenset(getattr(module, "WITHOUT_MOD", ())))


def discover(root=Path(__file__).parent / "probe/cases", *, catalog=None):
    catalog = catalog or manifests.discover()
    suites = {name: load_suite(spec) for name, spec in catalog.live.items()}
    cases = {}
    for path in sorted(root.glob("*/*.cpp")):
        name = path.relative_to(root).with_suffix("").as_posix()
        if not re.fullmatch(r"[a-z0-9-]+/[a-z0-9-]+", name):
            raise ValueError(f"invalid gameplay case path: {path}")
        owner = path.parent.name
        if owner in catalog.mods and owner != "core" and owner not in suites:
            raise ValueError(f"{name}: missing live settings in {owner}/gameplay-tests.json")
        cases[name] = CORE_PAIRS.get(name) or suites.get(owner, Suite())
    return cases


def evidence(artifacts, run, scenario):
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
        return result, rows
    if result["verdict"] == "PASS":
        if (len(rows) < 3 or rows[-1]["event"] != "removed" or rows[-1]["step"] != "reset"
                or rows[-2]["step"] != result["step"] or rows[-2]["event"] != "all conditions satisfied"
                or not any(r["step"] == result["step"] and r["event"] == "enter" for r in rows[:-2])
                or any(r["world"] != result["world"] for r in rows if r["step"] != "ready")):
            raise ValueError("world changed or completion/reset missing")
    return result, rows


def check(artifacts, run, scenario, suite=None):
    suite = suite or discover()[scenario]
    result, rows = evidence(artifacts, run, scenario)
    if suite.verify and result["verdict"] != "SETUP_ERROR":
        try:
            suite.verify(artifacts, result, rows)
        except temporal.Violation as error:
            result.update(verdict="FAIL", step=error.details["assertion"], divergence=error.details,
                          expected=str(error.details["expected"]), actual=str(error))
    return result
