"""Run live gameplay cases or offline decision tests; see docs/gameplay-testing-roadmap.md."""
import argparse
import json
from pathlib import Path
import shutil
import statistics
import subprocess
import sys
import time
import uuid

if __package__:
    from .gameplay_tests import (diagnostics, host, native, network, pair, properties, registry, reload, ride_world,
                                 route_batch, warm)
    from .modpack import ROOT, read_json, sha
else:
    from gameplay_tests import (diagnostics, host, native, network, pair, properties, registry, reload, ride_world,
                                route_batch, warm)
    from modpack import ROOT, read_json, sha

atomic = warm.atomic

DOWNTOWN = "ask-for-ride/downtown-traffic"
JUNCTION = "ask-for-ride/downtown-junction"
RIDE_TIMEOUTS = {DOWNTOWN: 190, JUNCTION: 95, route_batch.CASE: route_batch.TIMEOUT}
RECORDABLE_WORLD = {DOWNTOWN, JUNCTION} | {"ask-for-ride/waypoint-ride-and-exit"}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("scenario", nargs="?")
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--game", action="store_true")
    action.add_argument("--coop", action="store_true", help="run a two-client fixture on loopback")
    parser.add_argument("--observer", choices=("host", "guest"), help="client triggering the paired case (default host)")
    parser.add_argument("--network", choices=network.PROFILES, help="one-way loopback impairment after paired setup")
    parser.add_argument("--direction", choices=network.DIRECTIONS, help="default: along the nomination path")
    action.add_argument("--native", nargs="?", const="", metavar="SUITE_OR_FILTER",
                        help="run all suites, a suite, suite/case substring, or a case substring across suites")
    action.add_argument("--list-native", action="store_true", help="list native suites and qualified cases")
    action.add_argument("--changed", action="store_true", help="run affected offline suites since HEAD")
    action.add_argument("--blood", nargs="?", const="", metavar="FILTER",
                        help="full self-driving checks, or Blood's native seeded tests matching FILTER")
    action.add_argument("--diagnose", type=Path, metavar="RUN_DIR", help="print compact evidence and reruns as JSON")
    action.add_argument("--properties", nargs="?", const="", metavar="SUITE[/NAME]",
                        help="run generated native checks, optionally selecting a suite or property")
    action.add_argument("--mutations", nargs="?", const="", metavar="SUITE[/NAME]",
                        help="verify that generated checks detect isolated changes")
    action.add_argument("--survey", metavar="TEST", help="run a self-driving property on every seed and count its failures, e.g. gauntlet")
    parser.add_argument("--seed", type=int, help="first property seed or network seed (default 0)")
    parser.add_argument("--trials", type=int, help="number of consecutive property seeds (default 128)")
    action.add_argument("--replay", type=Path, help="replay a capture file or run directory without GTA")
    source = parser.add_mutually_exclusive_group()
    source.add_argument("--replay-source", type=Path, help="compare an alternate implementation of the adapter's source")
    source.add_argument("--dispatch-source", type=Path, help="legacy Fair Police alias for --replay-source")
    parser.add_argument("--shrink", type=Path, help="save a reduced failing replay to a new file")
    action.add_argument("--list", action="store_true", help="list available scenarios without building or launching GTA")
    action.add_argument("--rerun-last", action="store_true", help="rebuild and rerun the previous case and inputs")
    action.add_argument("--close", action="store_true", help="close this checkout's warm test host")
    parser.add_argument("--keep-open", action="store_true", help="reuse GTA across commands (15 min idle timeout)")
    parser.add_argument("--repeat", type=int, default=1, help="run N times in one GTA process, stopping on failure")
    parser.add_argument("--routes", type=Path, metavar="FILE",
                        help=f"with {route_batch.CASE}: drive every route and car in FILE, --repeat times")
    parser.add_argument("--fresh", action="store_true", help="with --routes: start GTA again for every drive")
    parser.add_argument("--benchmark", action="store_true", help="five Downtown traffic rides; require four arrivals")
    parser.add_argument("--record-world", action="store_true", help="capture supported live ride worlds every game tick")
    parser.add_argument("--planner", action="store_true",
                        help="require an active AskForRide planner for waypoint or Downtown rides")
    parser.add_argument("--record-ride", action="store_true",
                        help="capture a continuous .ride log with --planner, or one per drive with --routes")
    parser.add_argument("--planner-settings", type=Path, metavar="FILE",
                        help="[Planner] lines to put in SelfDriving.ini, to compare settings (cold runs)")
    parser.add_argument("--instance", type=Path)
    parser.add_argument("--save", type=Path, help="load this save instead of the generated clean one")
    binary = parser.add_mutually_exclusive_group()
    binary.add_argument("--asi", type=Path, help="compare an isolated plugin binary instead of building it")
    binary.add_argument("--fair-police-asi", type=Path, help="legacy Fair Police alias for --asi")
    parser.add_argument("--timeout", type=int, help="process deadline in seconds (60 solo, 90 paired, 95 junction, 190 Downtown)")
    parser.set_defaults(case_args="", route_file=None)  # set per drive by route_batch
    args = parser.parse_args()
    if args.record_world and not (args.rerun_last or (args.game and args.scenario in RECORDABLE_WORLD)):
        parser.error("--record-world requires a supported ride --game")
    if args.benchmark:
        if not args.game or args.scenario not in (DOWNTOWN, JUNCTION) or args.repeat != 1 or args.keep_open:
            parser.error("--benchmark requires a Downtown ride --game without --repeat or --keep-open")
        args.repeat = 5
    if args.planner_settings and (args.keep_open or not args.game or
                                  not args.fresh and (args.repeat != 1 or args.routes)):
        parser.error("--planner-settings requires --game without --benchmark, --repeat or --keep-open; "
                     "add --fresh with --routes")
    if args.routes and not (args.game and args.scenario == route_batch.CASE):
        parser.error(f"--routes requires {route_batch.CASE} --game")
    if args.fresh and (args.keep_open or not (args.routes or args.rerun_last)):
        parser.error("--fresh requires --routes without --keep-open")
    if args.observer and not args.coop:
        parser.error("--observer requires --coop")
    if args.network and not args.coop:
        parser.error("--network requires --coop")
    if args.direction and not args.network:
        parser.error("--direction requires --network")
    if (args.shrink or args.dispatch_source or args.replay_source) and not args.replay:
        parser.error("--shrink and source overrides require --replay")
    generated = args.properties is not None or args.mutations is not None
    if not generated and args.blood is None and args.survey is None and (args.trials is not None or (args.seed is not None and not args.network)):
        parser.error("--trials requires generated checks; --seed requires generated checks or --network")
    if args.replay or args.native is not None or args.list_native or args.changed or args.blood is not None or args.survey or generated or args.diagnose:
        if (args.scenario or args.keep_open or args.repeat != 1 or args.instance or args.save or args.asi or
                args.fair_police_asi or args.planner or args.record_ride):
            parser.error("offline actions don't take a live case or game options")
        if args.diagnose:
            try:
                print(json.dumps(diagnostics.describe(args.diagnose), indent=2))
            except (ValueError, KeyError, TypeError, OSError) as exc:
                parser.error(f"SETUP_ERROR: {exc}")
            return 0
        start = time.monotonic()
        with warm.exclusive():
            if args.survey:
                try:
                    native.survey(args.survey, args.seed or 0, args.trials or 500)
                except (ValueError, RuntimeError, OSError, subprocess.SubprocessError) as exc:
                    parser.error(f"SETUP_ERROR: {exc}")
                status = 0
            elif args.blood is not None and (args.blood or args.seed is not None or args.trials is not None):
                try:
                    native.blood_selection(args.blood, args.seed, args.trials)
                except (ValueError, RuntimeError, OSError, subprocess.SubprocessError) as exc:
                    print(f"Blood tests failed: {exc}", file=sys.stderr)
                    return 1
                status = 0
            elif generated:
                try:
                    report = properties.run(native.suites(), args.properties or args.mutations or "",
                                            args.mutations is not None, args.seed if args.seed is not None else 0,
                                            args.trials if args.trials is not None else 128)
                except (ValueError, RuntimeError, OSError, subprocess.SubprocessError) as exc:
                    parser.error(f"SETUP_ERROR: {exc}")
                status = publish_checks(report, start)
            elif args.replay:
                try:
                    catalog = native.suites()
                    name, path = native.resolve_capture(args.replay, catalog)
                    if args.dispatch_source and name != "fair_police":
                        raise ValueError("--dispatch-source requires a Fair Police replay")
                    if args.shrink and (args.shrink.exists() or args.shrink.suffix.lower() != path.suffix.lower()):
                        raise ValueError(f"--shrink requires a new {path.suffix} file")
                    comparison = args.replay_source or args.dispatch_source
                    if comparison and not comparison.is_file():
                        raise ValueError(f"missing comparison source: {comparison}")
                    exe = native.binary(name, catalog[name], replay=True, source=comparison)
                    cmd = [exe, path]
                    if args.shrink:
                        cmd.append(args.shrink)
                    status = subprocess.run(cmd, timeout=30).returncode
                except (ValueError, RuntimeError, OSError, subprocess.SubprocessError) as exc:
                    parser.error(f"SETUP_ERROR: {exc}")
            elif args.list_native:
                print(*native.list_native(native.suites()), sep="\n")
                return 0
            else:
                catalog = native.suites()
                if args.blood is not None:
                    selected = [("self_driving", ""), ("blood_checks", "")]
                elif args.changed:
                    selected = [(name, "") for name in native.changed(catalog)]
                    print("Affected suites:", ", ".join(name for name, _ in selected) or "none", flush=True)
                else:
                    selected = native.select(catalog, args.native)
                status = 0
                for name, case in selected:
                    print(f"[{name.replace('_', '-')}]", flush=True)
                    if native.run_suite(name, case, catalog=catalog):
                        status = 1
        print(f"Offline total: {time.monotonic() - start:.3f}s")
        return status
    if args.list:
        print(*registry.discover(), sep="\n")
        return 0
    if args.repeat < 1 or (args.timeout is not None and args.timeout < 1):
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
            args.record_world |= last.get("record_world", False)
            args.planner |= last.get("planner", False)
            if args.record_world and args.scenario not in RECORDABLE_WORLD:
                parser.error("--record-world requires a supported ride")
            if last.get("coop"):
                args.coop = True
                for key in ("observer", "network", "direction", "seed", "timeout"):
                    setattr(args, key, last[key])
            args.keep_open |= last["keep_open"]
            args.fresh |= last.get("fresh", False)
            for key in ("instance", "save", "routes"):
                if last.get(key) and not getattr(args, key):
                    setattr(args, key, Path(last[key]))
            previous = last.get("asi") or last.get("fair_police_asi")
            if previous and not (args.asi or args.fair_police_asi):
                args.asi = Path(previous)
        if args.timeout is None:
            args.timeout = RIDE_TIMEOUTS.get(args.scenario, 150 if args.scenario in ride_world.CALIBRATIONS
                                            else 90 if args.coop else 60)
        cases = registry.discover()
        if args.scenario not in cases:
            parser.error("select an available scenario with --game or --coop; use --list")
        suite = cases[args.scenario]
        if args.planner and args.scenario not in RECORDABLE_WORLD:
            parser.error("--planner requires a waypoint or Downtown ride")
        if args.record_ride and not (args.planner or args.routes):
            parser.error("--record-ride requires --planner or --routes")
        if args.fair_police_asi and suite.plugin != "FairPolice":
            parser.error("--fair-police-asi requires a Fair Police scenario")
        args.asi = args.asi or args.fair_police_asi
        if args.asi and not suite.plugin:
            parser.error("--asi requires a plugin scenario")
        if args.coop:
            if args.keep_open or args.repeat != 1:
                parser.error("--coop requires a cold run")
            if not suite.verify_pair:
                parser.error("this suite has no two-client fixture")
            warm.close()
            return paired_case(args, suite)
        if args.scenario == route_batch.CASE and not args.routes:
            parser.error(f"{route_batch.CASE} requires --routes FILE")
        try:
            drives = route_batch.load(args.routes, args.repeat) if args.routes else []
        except (ValueError, OSError) as exc:
            parser.error(f"--routes: {exc}")
        args.warm = not args.fresh if args.routes else args.keep_open or args.repeat > 1
        if args.warm and suite.plugin and not suite.hot_reload:
            parser.error(f"{suite.plugin} does not support hot reload; use a cold run")
        build = None
        keep = False
        try:
            if args.benchmark:
                return benchmark(args, suite)
            if args.routes:
                status, clean = route_batch.run(args, suite, drives, run_case)
                keep = args.keep_open and clean
                return status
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


def benchmark(args, suite):
    reports = []
    start = time.monotonic()
    args.deadline = start + (300 if args.scenario == JUNCTION else 720)
    args.timeout = min(args.timeout, RIDE_TIMEOUTS[args.scenario])
    for index in range(args.repeat):
        if reports and time.monotonic() >= args.deadline:
            break
        report = run_case(args, suite, reports[0].get("build") if reports else None, index)
        reports.append(report)
        if not report.get("clean") or report["verdict"] not in ("PASS", "FAIL"):
            break
    times = [r["travel_ms"] for r in reports if r["verdict"] == "PASS"]
    complete = len(reports) == args.repeat and all(r.get("clean") for r in reports)
    ok = complete and len(times) >= 4
    fields = ("run_id", "verdict", "actual", "travel_ms", "remaining_m", "stationary_ms", "damage_events", "health",
              "moving_cars", "crossing_cars", "passed", "gps_route_switches")
    summary = dict(verdict="PASS" if ok else "FAIL", scenario=args.scenario, attempts=len(reports),
                   arrivals=len(times), median_ms=statistics.median(times) if times else None,
                   total_s=round(time.monotonic() - start, 2), complete=complete,
                   runs=[{k: r[k] for k in fields if k in r} for r in reports])
    output = ROOT / "build/test-runs" / reports[0]["run_id"] / "benchmark.json"
    atomic(output, json.dumps(summary, indent=2) + "\n")
    median = f"{summary['median_ms'] / 1000:.2f}s" if times else "n/a"
    print(f"{summary['verdict']} {len(times)}/5 arrivals | median {median} | {output}")
    return 0 if ok else 1


def paired_case(args, suite):
    start = time.monotonic()
    run = uuid.uuid4().hex
    artifacts = ROOT / "build/test-runs" / run
    artifacts.mkdir(parents=True)
    observer = args.observer or "host"
    command = ["python", "tools/test.py", args.scenario, "--coop", "--observer", observer]
    seed = args.seed or 0
    direction = args.direction or ("to-guest" if observer == "host" else "from-guest")
    if args.network:
        command.extend(["--network", args.network, "--direction", direction, "--seed", str(seed)])
    for key in ("instance", "save", "asi", "timeout"):
        if getattr(args, key):
            command.extend(["--" + key, str(getattr(args, key))])
    report = dict(kind="coop", run_id=run, scenario=args.scenario, trigger=suite.trigger, observer=observer, seed=seed,
                  rerun=subprocess.list2cmdline(command), verdict="SETUP_ERROR", step="inputs")
    if args.network:
        report["network"] = dict(profile=args.network, direction=direction, seed=seed)
    try:
        instance, save = host.inputs(args.instance, args.save)
        last = dict(scenario=args.scenario, coop=True, keep_open=False, instance=str(instance),
                    save=str(save) if args.save else None,
                    observer=observer, network=args.network, direction=direction, seed=seed, timeout=args.timeout,
                    asi=str(args.asi.resolve()) if args.asi else None)
        atomic(warm.LAST, json.dumps(last))
        report["step"] = "build"
        report["build"] = host.build(artifacts, [] if args.asi else [suite.target])
        mod = args.asi or host.BIN / f"{suite.plugin}.asi"
        report["sha256"] = {"game": sha(instance / "gta_sa.exe"), "loader": sha(instance / "vorbisFile.dll"),
                            "plugin": sha(mod), "save": sha(save), "client": sha(host.BIN / "coop.dll"),
                            "server": sha(host.BIN / "coop-server.exe")}
        pair.launch(instance, save, suite, mod, artifacts, report, args.timeout)
        report["step"] = "evidence"
        pair.verify(artifacts, report, suite)
    except Exception as exc:
        report.update(verdict="TIMEOUT" if isinstance(exc, (TimeoutError, subprocess.TimeoutExpired))
                      else "CRASH" if isinstance(exc, ChildProcessError) else "SETUP_ERROR", actual=str(exc))
    report["total_s"] = round(time.monotonic() - start, 3)
    atomic(artifacts / "summary.json", json.dumps(report, indent=2) + "\n")
    print(f"{report['verdict']} {args.scenario} / {report['step']} ({observer} observer, {report['total_s']}s)")
    print(f"{report['actual']}\nArtifacts: {artifacts}\nRerun: {report['rerun']}")
    return 0 if report["verdict"] == "PASS" else 1 if report["verdict"] == "FAIL" else 2


def publish_checks(report, start):
    report.update(run_id=uuid.uuid4().hex, total_s=round(time.monotonic() - start, 3))
    artifacts = ROOT / "build/test-runs" / report["run_id"]
    artifacts.mkdir(parents=True)
    atomic(artifacts / "summary.json", json.dumps(report, indent=2) + "\n")
    print(f"{report['kind']}: first seed {report['seed']}, trial limit {report['trials']} per check")
    for check in report["checks"]:
        print(check["status"], check["name"] + (f": {check['error']}" if "error" in check else ""))
        if failure := check.get("divergence"):
            print(f"  {failure['assertion']} at seed {failure['seed']}: "
                  f"expected {failure['expected']}, observed {failure['actual']}")
        if check["status"] != "PASS":
            print("  Rerun:", check["rerun"])
    print(f"{report['verdict']} | Artifacts: {artifacts}")
    return {"PASS": 0, "FAIL": 1, "SETUP_ERROR": 2}[report["verdict"]]


def deploy(game, report, suite, mod, hot, planner=False):
    if report.get("record_world"):
        atomic(game / "record-world.txt", report["run_id"])
    report["save_sha256"] = sha(game / "p" / host.SLOT)
    binaries = ["gta_sa.exe", "vorbisFile.dll", "coop.asi", "coop/coop-server.exe"]
    if not hot:
        warm.install_dependencies(game, [plugin for _, plugin in suite.deps])
    binaries.extend(f"scripts/{plugin}.asi" for _, plugin in suite.deps)
    if suite.plugin:
        report[suite.target] = str(mod.resolve())
        if hot:
            binaries.append("scripts/DevHotReload.asi")
        else:
            binaries.append(f"scripts/{suite.plugin}.asi")
            shutil.copyfile(mod, game / binaries[-1])
        if not hot or suite.plugin == "AskForRide":
            (game / f"scripts/{suite.plugin}.ini").write_text("[General]\nEnabled=1\nDebug=1\n")
        if suite.plugin in ("AskForRide", "SelfDriving"):
            (game / "scripts/SelfDriving.ini").write_text(
                f"ConfigVersion=1000\n[Planner]\nDebugLogging={int(planner and report.get('record_ride', False))}\n"
                + report.get("planner_settings", ""))
    report["sha256"] = {name: sha(game / name) for name in binaries}


def warm_run(args, instance, save, artifacts, suite, mod, report, built):
    game, job, reused = warm.acquire(instance, save, suite.plugin, artifacts,
                                     report["iteration"] > 1 and not args.routes,
                                     [plugin for _, plugin in suite.deps])
    try:
        with host.evidence(game, artifacts, suite.plugin, reused, outputs=suite.outputs):
            deploy(game, report, suite, mod, True, args.planner)
            launched = time.monotonic()
            report.update(reused=reused, deploy_s=round(launched - built, 3), step="launch", expected="ready game")
            deadline = launched + args.timeout
            if args.benchmark:
                deadline = min(deadline, args.deadline)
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
            atomic(game / "request.txt",
                   f"{args.scenario} {report['run_id']} {report.get('shadow', '')}\n{args.case_args}\n")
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
    if args.planner:
        command.append("--planner")
    if args.record_ride:
        command.append("--record-ride")
    if args.record_world:
        command.append("--record-world")
    if args.route_file:
        command.extend(["--routes", str(args.route_file)])
        if args.fresh:
            command.append("--fresh")
    if args.warm:
        command.append("--keep-open")
    for key in ("instance", "save", "asi", "timeout", "planner_settings"):
        if getattr(args, key):
            command.extend(["--" + key.replace("_", "-"), str(getattr(args, key))])
    rerun = subprocess.list2cmdline(command)
    report = dict(run_id=run, scenario=args.scenario, trigger=suite.trigger, seed=0, rerun=rerun,
                  record_world=args.record_world, planner=args.planner, record_ride=args.record_ride,
                  planner_settings=args.planner_settings.read_text(encoding="utf-8") if args.planner_settings else "",
                  iteration=index + 1, warm=args.warm, verdict="SETUP_ERROR", step="inputs",
                  expected="managed game and valid slot")
    try:
        instance, save = host.inputs(args.instance, args.save)
        if not index:
            last = dict(scenario=args.scenario, keep_open=args.keep_open, instance=str(instance),
                        save=str(save) if args.save else None,
                        record_world=args.record_world,
                        planner=args.planner,
                        routes=str(args.routes.resolve()) if args.routes else None, fresh=args.fresh,
                        asi=str(args.asi.resolve()) if args.asi else None)
            atomic(warm.LAST, json.dumps(last))
        report.update(instance=str(instance), step="build", expected="successful incremental build (see build.log)")
        targets = [dep_target for dep_target, _ in suite.deps]
        if suite.target and not args.asi:
            targets.append(suite.target)
        if args.warm and suite.plugin:
            targets.append("hot_reload")
        report["build"] = build or host.build(artifacts, targets)
        built = time.monotonic()
        report.update(build_s=0 if build else round(built - start, 3), step="deploy", expected="isolated game and probe")
        mod = args.asi or host.BIN / f"{suite.plugin}.asi"
        if args.warm:
            warm_run(args, instance, save, artifacts, suite, mod, report, built)
        else:
            with host.sandbox(instance, save) as game, host.evidence(game, artifacts, suite.plugin, outputs=suite.outputs):
                deploy(game, report, suite, mod, False, args.planner)
                atomic(game / "request.txt", f"{args.scenario} {run}\n{args.case_args}\n")
                launched = time.monotonic()
                report.update(deploy_s=round(launched - built, 3), step="launch", expected="fresh probe result")
                with host.process(game) as job:
                    host.wait(game, job, launched + args.timeout)
        report.update(step="evidence", expected="matching result and scenario evidence")
        result = registry.check(artifacts, run, args.scenario, suite)
        if args.planner:
            rows = [json.loads(line) for line in (artifacts / "timeline.jsonl").read_text().splitlines()]
            active = any(row.get("planner_active") and
                         row.get("planner_candidates", 0) > 0 for row in rows)
            if not active and result["verdict"] == "PASS":
                result.update(verdict="FAIL", step="planner-active", expected="feasible live planner candidates",
                              actual="probe passed without observing an enabled active planner")
        if args.record_world and result["verdict"] != "SETUP_ERROR":
            report.update(step="world capture", expected="consistent samples, profiles and route geometry")
            report["world_capture"] = ride_world.extract(artifacts, instance, run)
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
    if "world_capture" in report:
        print("World capture:", json.dumps(report["world_capture"]))
    if report["verdict"] != "PASS":
        print(f'Diagnose: python tools/test.py --diagnose "{artifacts}"')
    if "capture" in report:
        if report["capture"]["truncated"]:
            print("Capture truncated")
        elif report["capture"].get("triggered", True):
            print(f'Replay: python tools/test.py --replay "{artifacts}"')
    return report


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (ValueError, RuntimeError, OSError, subprocess.SubprocessError) as exc:
        sys.exit(str(exc))
