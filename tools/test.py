"""Run live gameplay cases or offline decision tests; see docs/gameplay-testing-roadmap.md."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys
import time
import uuid

from gameplay_tests import host, native, registry, reload, warm
from gameplay_tests.warm import atomic
from modpack import ROOT, read_json, sha


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    cases = registry.discover()
    parser.add_argument("scenario", choices=cases, nargs="?")
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--game", action="store_true")
    action.add_argument("--native", nargs="?", const="", metavar="FILTER", help="run named dispatch cases (substring)")
    action.add_argument("--list-native", action="store_true", help="list named dispatch cases")
    action.add_argument("--changed", action="store_true", help="run affected native suites since HEAD")
    action.add_argument("--replay", type=Path, help="replay a dispatch.fpf or its run directory without GTA")
    parser.add_argument("--dispatch-source", type=Path, help="compare another compatible dispatch.cpp during replay")
    parser.add_argument("--shrink", type=Path, help="save a reduced failing replay to a new file")
    action.add_argument("--list", action="store_true", help="list available scenarios without building or launching GTA")
    action.add_argument("--rerun-last", action="store_true", help="rebuild and rerun the previous case and inputs")
    action.add_argument("--close", action="store_true", help="close this checkout's warm test host")
    parser.add_argument("--keep-open", action="store_true", help="reuse GTA across commands (15 min idle timeout)")
    parser.add_argument("--repeat", type=int, default=1, help="run N times in one GTA process, stopping on failure")
    parser.add_argument("--instance", type=Path)
    parser.add_argument("--save", type=Path)
    parser.add_argument("--fair-police-asi", type=Path, help="compare an isolated FairPolice.asi instead of building it")
    parser.add_argument("--timeout", type=int, default=60, help="process deadline in seconds")
    args = parser.parse_args()
    if (args.shrink or args.dispatch_source) and not args.replay:
        parser.error("--shrink and --dispatch-source require --replay")
    if args.replay or args.native is not None or args.list_native or args.changed:
        if (args.scenario or args.keep_open or args.repeat != 1 or args.instance or args.save or args.fair_police_asi):
            parser.error("offline actions don't take a live case or game options")
        start = time.monotonic()
        with warm.exclusive():
            if args.replay:
                path = args.replay / "dispatch.fpf" if args.replay.is_dir() else args.replay
                if args.shrink and args.shrink.exists():
                    parser.error("--shrink requires a new output file")
                cmd = [native.police_binary(True, args.dispatch_source), path]
                if args.shrink:
                    cmd.append(args.shrink)
                status = subprocess.run(cmd, timeout=30).returncode
            elif args.changed:
                suites = list(native.changed())
                print("Affected suites:", ", ".join(suites) or "none", flush=True)
                results = [native.run_suite(name) for name in suites]
                status = int(any(results))
            else:
                status = native.run_suite("fair_police", "--list" if args.list_native else args.native)
        print(f"Offline total: {time.monotonic() - start:.3f}s")
        return status
    if args.list:
        print(*cases, sep="\n")
        return 0
    if args.repeat < 1 or args.timeout < 1:
        parser.error("--repeat and --timeout must be positive")
    with warm.exclusive():
        if args.close:
            warm.close()
            print("Warm gameplay session closed.")
            return 0
        if args.rerun_last:
            if args.scenario or not warm.LAST.is_file():
                parser.error("--rerun-last takes no case name and requires a previous run")
            last = read_json(warm.LAST)
            args.scenario = last["scenario"]
            args.keep_open |= last["keep_open"]
            for key in ("instance", "save", "fair_police_asi"):
                if last[key] and not getattr(args, key):
                    setattr(args, key, Path(last[key]))
        if args.scenario not in cases:
            parser.error("select an available scenario with --game")
        suite = cases[args.scenario]
        if args.fair_police_asi and suite.plugin != "FairPolice":
            parser.error("--fair-police-asi requires a Fair Police scenario")
        args.warm = args.keep_open or args.repeat > 1
        build = None
        keep = False
        try:
            for index in range(args.repeat):
                report = run_case(args, suite, build, index)
                build = report.get("build")
                if report["verdict"] != "PASS":
                    keep = args.keep_open and (report.get("clean", False) or report["step"] in ("inputs", "build"))
                    return 1
            keep = args.keep_open
            return 0
        finally:
            if args.warm and not keep:
                warm.close()


def deploy(game, report, suite, mod, hot):
    report["save_sha256"] = sha(game / "p" / host.SLOT)
    binaries = ["gta_sa.exe", "vorbisFile.dll", "coop.asi", "coop/coop-server.exe"]
    if suite.plugin:
        report[suite.target] = str(mod.resolve())
        if hot:
            binaries.append("scripts/DevHotReload.asi")
        else:
            binaries.append(f"scripts/{suite.plugin}.asi")
            shutil.copyfile(mod, game / binaries[-1])
            (game / f"scripts/{suite.plugin}.ini").write_text("[General]\nEnabled=1\nDebug=1\n")
    report["sha256"] = {name: sha(game / name) for name in binaries}


def warm_run(args, instance, save, artifacts, suite, mod, report, built):
    game, job, reused = warm.acquire(instance, save, suite.plugin, artifacts, report["iteration"] > 1)
    try:
        with host.evidence(game, artifacts, suite.plugin, reused):
            deploy(game, report, suite, mod, True)
            launched = time.monotonic()
            report.update(reused=reused, deploy_s=round(launched - built, 3), step="launch", expected="ready game")
            deadline = launched + args.timeout
            host.wait(game, job, deadline, "ready.json")
            pid = read_json(game / "ready.json")["pid"]
            if pid not in host.pids(job):
                raise ChildProcessError("probe PID not in test job")
            ready = time.monotonic()
            report.update(game_pid=pid, launch_ms=round((ready - launched) * 1000))
            try:
                if suite.plugin:
                    verify = reload.deploy(game, mod, suite.plugin, pid, report, deadline)
            finally:
                report["reload_ms"] = round((time.monotonic() - ready) * 1000)
            report.update(step="launch", expected="fresh probe result")
            atomic(game / "request.txt", f"{args.scenario} {report['run_id']} {report.get('shadow', '')}\n")
            host.wait(game, job, deadline, pid=pid)
            result = read_json(game / "result.json")
            if result["pid"] != pid or result["shadow"] != report.get("shadow", ""):
                raise ValueError("wrong game process or hot-reload shadow")
            if suite.plugin and verify() != report["shadow"]:
                raise ValueError("hot-reload generation changed during test")
    finally:
        job.Close()


def run_case(args, suite, build, index):
    run = uuid.uuid4().hex
    artifacts = ROOT / "build/test-runs" / run
    artifacts.mkdir(parents=True)
    start = time.monotonic()
    command = ["python", "tools/test.py", args.scenario, "--game"]
    if args.warm:
        command.append("--keep-open")
    for key in ("instance", "save", "fair_police_asi", "timeout"):
        if getattr(args, key):
            command.extend(["--" + key.replace("_", "-"), str(getattr(args, key))])
    rerun = subprocess.list2cmdline(command)
    report = dict(run_id=run, scenario=args.scenario, trigger=suite.trigger, seed=0, rerun=rerun,
                  iteration=index + 1, warm=args.warm, verdict="SETUP_ERROR", step="inputs",
                  expected="managed game and valid slot")
    try:
        instance, save = host.inputs(args.instance, args.save)
        if not index:
            last = dict(scenario=args.scenario, keep_open=args.keep_open, instance=str(instance), save=str(save),
                        fair_police_asi=str(args.fair_police_asi.resolve()) if args.fair_police_asi else None)
            atomic(warm.LAST, json.dumps(last))
        report.update(instance=str(instance), step="build", expected="successful incremental build (see build.log)")
        targets = [suite.target] if suite.target and not args.fair_police_asi else []
        if args.warm and suite.plugin:
            targets.append("hot_reload")
        report["build"] = build or host.build(artifacts, targets)
        built = time.monotonic()
        report.update(build_s=0 if build else round(built - start, 3), step="deploy", expected="isolated game and probe")
        mod = args.fair_police_asi or host.BIN / f"{suite.plugin}.asi"
        if args.warm:
            warm_run(args, instance, save, artifacts, suite, mod, report, built)
        else:
            with host.sandbox(instance, save) as game, host.evidence(game, artifacts, suite.plugin):
                deploy(game, report, suite, mod, False)
                atomic(game / "request.txt", f"{args.scenario} {run}\n")
                launched = time.monotonic()
                report.update(deploy_s=round(launched - built, 3), step="launch", expected="fresh probe result")
                with host.process(game) as job:
                    host.wait(game, job, launched + args.timeout)
        report.update(step="evidence", expected="matching result and scenario evidence")
        result = registry.check(artifacts, run, args.scenario)
        result["startup_ms"] += report.get("launch_ms", 0)
        report.update(result)
    except Exception as error:
        report["actual"] = str(error) or type(error).__name__
        if report["step"] == "launch" and (artifacts / "timeline.jsonl").exists():
            for line in (artifacts / "timeline.jsonl").read_text(errors="replace").splitlines():
                try:
                    row = json.loads(line)
                except json.JSONDecodeError:
                    break  # interrupted write
                if row.get("run_id") == run:
                    report["step"] = row["step"]
                    report["last_event"] = row["event"]
        if isinstance(error, (TimeoutError, subprocess.TimeoutExpired)):
            report["verdict"] = "TIMEOUT"
        if isinstance(error, ChildProcessError):
            report["verdict"] = "CRASH"
    elapsed = time.monotonic() - start
    report["total_s"] = round(elapsed, 3)
    (artifacts / "timeline.jsonl").touch(exist_ok=True)
    atomic(artifacts / "summary.json", json.dumps(report, indent=2) + "\n")
    print(f"[{index + 1}/{args.repeat}] {report['verdict']} {args.scenario} / {report['step']} ({elapsed:.2f}s)")
    if "game_pid" in report:
        print(f"GTA PID {report['game_pid']} | reused={report['reused']} | generation={report.get('generation', '-')}"
              f" | reload {report.get('reload_ms', '-')}ms")
    print(f"Expected: {report['expected']}\nActual:   {report['actual']}")
    if "startup_ms" in report:
        print(f"Build {report['build_s']}s | deploy {report['deploy_s']}s | probe startup {report['startup_ms']}ms"
              f" | scenario {report['scenario_ms']}ms | reset {report['reset_ms']}ms")
    print(f"Artifacts: {artifacts}\nRerun: {rerun}")
    if "capture" in report:
        print("Capture truncated" if report["capture"]["truncated"] else f'Replay: python tools/test.py --replay "{artifacts}"')
    return report


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (RuntimeError, OSError, subprocess.SubprocessError) as exc:
        sys.exit(str(exc))
