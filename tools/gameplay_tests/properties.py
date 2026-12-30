"""Seeded native properties and isolated single-edit mutation checks."""
from dataclasses import replace
import json
import subprocess

from . import native


def variant(spec, directory):
    """Keep edits out of the source tree. Refuse ambiguous or obsolete anchors."""
    data = spec.source.read_bytes()
    before = spec.before.encode()
    if data.count(before) != 1:
        raise ValueError(f"{spec.name}: expected exactly one occurrence of {spec.before!r} in {spec.source}")
    line = data.count(b"\n", 0, data.index(before)) + 1
    directory.mkdir(parents=True, exist_ok=True)
    path = directory / spec.source.name
    mutated = data.replace(before, spec.after.encode())
    if not path.exists() or path.read_bytes() != mutated:
        path.write_bytes(mutated)
    return path, line


def execute(exe, case, seed, trials):
    """An exit code alone is never evidence that a specific property failed."""
    proc = subprocess.run([exe, "--property", case, str(seed), str(trials)], timeout=120,
                          capture_output=True, text=True, errors="replace")
    if proc.returncode not in (0, 1):
        raise RuntimeError(f"property exit {proc.returncode}: {proc.stderr[-1000:]}")
    data = json.loads(proc.stdout)
    if (proc.returncode == 0 and data == dict(case=case, seed=seed, trials=trials)
            and type(data["seed"]) is int and type(data["trials"]) is int):
        return None
    if (proc.returncode != 1 or not isinstance(data, dict) or data.get("case") != case
            or not all(type(data.get(k)) is int for k in ("seed", "expected", "actual"))
            or not seed <= data["seed"] < seed + trials or data["expected"] == data["actual"]
            or not isinstance(data.get("assertion"), str) or not data["assertion"]
            or not isinstance(data.get("inputs"), dict) or not data["inputs"]
            or not all(type(v) is int for v in data["inputs"].values())):
        raise ValueError(f"invalid property result: {proc.stdout[:500]}")
    return data


def check(name, suite, case, mutation, seed, trials):
    label = name.replace("_", "-") + "/" + (mutation.name if mutation else case.removeprefix("property-"))
    command = f"python tools/test.py {'--mutations' if mutation else '--properties'} {label}"
    entry = native.TESTS / 'driving/src/cases.rs' if name == 'self_driving' else suite.entry
    result = dict(name=label, case=case, test=entry.relative_to(native.ROOT).as_posix(),
                  rerun=f"{command} --seed {seed} --trials {trials}")
    try:
        exe = native.program(name, suite, case)
        failure = execute(exe, case, seed, trials)
        baseline_failed = mutation and failure
        if baseline_failed:
            command = f"python tools/test.py --properties {name.replace('_', '-')}/{case.removeprefix('property-')}"
        elif mutation:
            key = f"mutant_{name}_{mutation.name}"
            path, line = variant(mutation, native.OUT / key / "source")
            result.update(source=mutation.source.relative_to(native.ROOT).as_posix(), line=line,
                          before=mutation.before, after=mutation.after, expected_assertion=mutation.assertion,
                          variant=path.relative_to(native.ROOT).as_posix(), sha256=native.digest(path))
            if mutation.source.suffix == '.rs':
                exe = native.build.planner_rust.mutant_lab(mutation.source, path)
            else:
                sources = tuple(path if p == mutation.source else p for p in suite.sources)
                exe = native.binary(key, replace(suite, sources=sources))
            failure = execute(exe, case, seed, trials)
        if not failure:
            return result | dict(status="SURVIVED" if mutation else "PASS")
        result.update(divergence=failure, rerun=f"{command} --seed {failure['seed']} --trials 1")
        if execute(exe, case, failure["seed"], 1) != failure:
            raise RuntimeError("counterexample did not reproduce in a fresh process")
        if baseline_failed:
            return result | dict(status="BASELINE_FAILED")
        if not mutation:
            return result | dict(status="FAIL")
        return result | dict(status="DETECTED" if failure["assertion"] == mutation.assertion else "WRONG_FAILURE")
    except (ValueError, RuntimeError, OSError, subprocess.SubprocessError) as exc:
        return result | dict(status="SETUP_ERROR", error=str(exc))


def run(catalog, selector, mutations, seed, trials):
    if not (1 <= trials <= 10000 and 0 <= seed <= 2**32 - trials):
        raise ValueError("use 1..10000 trials and a non-wrapping unsigned 32-bit seed range")
    checks = []
    for name, suite in catalog.items():
        slug = name.replace("_", "-")
        if not suite.named or (selector and selector.partition("/")[0] != slug):
            continue
        if mutations:
            cases = [(m.name, m.case, m) for m in suite.mutations]
        else:
            names = native.case_names(name, suite, include_surveys='/' in selector)
            cases = [(case.removeprefix("property-"), case, None) for case in names if case.startswith("property-")]
        for short, case, mutation in cases:
            if selector in ("", slug, f"{slug}/{short}"):
                checks.append(check(name, suite, case, mutation, seed, trials))
    if not checks:
        raise ValueError(f"no {'mutations' if mutations else 'properties'} matching {selector!r}")
    verdict = "PASS"
    if any(c["status"] not in ("PASS", "DETECTED") for c in checks):
        verdict = "FAIL"
    if any(c["status"] == "SETUP_ERROR" for c in checks):
        verdict = "SETUP_ERROR"
    return dict(kind="mutations" if mutations else "properties", seed=seed, trials=trials,
                verdict=verdict, checks=checks)
