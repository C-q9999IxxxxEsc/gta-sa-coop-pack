"""Cold two-client runner. The game server owns all replication and mod packets."""
from contextlib import ExitStack
import json
import shutil
import time

from . import host, network, registry, warm
from .temporal import monotonic


def launch(instance, save, suite, mod, artifacts, report, timeout):
    session = host.connection()
    games, jobs = {}, {}
    clients = report["clients"] = {}
    deadline = time.monotonic() + timeout
    proxy = None
    # Stop forwarding before terminating either client. A datagram to the
    # just-closed guest otherwise surfaces as WSAECONNRESET on the relay.
    with ExitStack() as stack, ExitStack() as links:
        for side in ("host", "guest"):
            guest = side == "guest"
            role = "observer" if side == report["observer"] else "owner"
            report["step"] = f"launch-{side}"
            folder = artifacts / role
            folder.mkdir()
            if guest and report.get("network"):
                proxy, session = links.enter_context(network.relay(session, artifacts, report["network"]))
            game = games[role] = stack.enter_context(host.sandbox(instance, save, session=session, guest=guest))
            stack.enter_context(host.evidence(game, folder, suite.plugin, outputs=suite.outputs))
            if suite.plugin and (report["scenario"], role) not in suite.without_mod:
                installed = game / f"scripts/{suite.plugin}.asi"
                shutil.copyfile(mod, installed)
                if host.sha(installed) != report["sha256"]["plugin"]:
                    raise ValueError(f"{side}: binary changed during deployment")
                (game / f"scripts/{suite.plugin}.ini").write_text("[General]\nEnabled=1\nDebug=1\n")
                if suite.plugin == "LivelyPeds":
                    ifp = host.ROOT / "modpack/mods/lively-peds/lively_peds.ifp"
                    if ifp.exists():
                        (game / "coop/anims").mkdir(parents=True, exist_ok=True)
                        shutil.copyfile(ifp, game / "coop/anims/lively_peds.ifp")
            if host.sha(game / "coop.asi") != report["sha256"]["client"]:
                raise ValueError(f"{side}: binary changed during deployment")
            (game / "warm.txt").touch()
            if guest:
                (game / "guest.txt").touch()
            job = jobs[role] = stack.enter_context(host.process(game))
            host.wait(game, job, deadline, "ready.json", guest=guest)
            info = json.loads((game / "ready.json").read_text())
            if info["pid"] not in host.pids(job) or info["host"] != int(not guest):
                raise ValueError(f"{side}: wrong game process or session role")
            clients[role] = dict(side=side, timeline=f"{role}/timeline.jsonl", **info)
        if clients["owner"]["local"] == clients["observer"]["local"]:
            raise ValueError("duplicate player identity")
        report["step"] = "paired-run"
        for role, game in games.items():
            warm.atomic(game / "request.txt", f"{report['scenario']} {report['run_id']} - {role}\n")
        forwarded = set()
        while time.monotonic() < deadline:
            if proxy:
                proxy.check()
            for role, job in jobs.items():
                if clients[role]["pid"] not in host.pids(job) or host.crashed(games[role]):
                    raise ChildProcessError(f"{role} exited or crashed")
                for source in games[role].glob("*.out"):
                    if source in forwarded:
                        continue
                    target = "observer" if role == "owner" else "owner"
                    if source.stem == "armed":
                        if proxy:
                            report["network"]["armed_ack_ns"] = proxy.activate()
                        target = role  # Acknowledge activation before the next observation.
                    warm.atomic(games[target] / (source.stem + ".in"), source.read_text())
                    forwarded.add(source)
            if all((game / "result.json").exists() for game in games.values()):
                return
            time.sleep(.025)
        raise TimeoutError(f"paired clients timed out; forwarded: {sorted(p.stem for p in forwarded)}")


def verify(artifacts, report, suite):
    """Establish process and timeline provenance before invoking the mod's oracle."""
    results, rows = {}, {}
    clients = report["clients"]
    for role, other in (("observer", "owner"), ("owner", "observer")):
        result, trace = registry.evidence(artifacts / role, report["run_id"], report["scenario"])
        client = clients[role]
        if result["pid"] != client["pid"] or any(
                row["role"] != role or row["local"] != client["local"] or row["peer"] != clients[other]["local"]
                for row in trace if row["step"] != "ready"):
            raise ValueError(f"{role}: wrong PID or player identity")
        client.update({key: result[key] for key in ("verdict", "step", "clean", "actual", "world",
                                                   "scenario_ms", "reset_ms")})
        monotonic(trace, "elapsed_ms")
        client["events"] = {r["event"]: i for i, r in enumerate(trace, 1)
                            if r["event"] not in ("enter", "transition", "removed")}
        results[role], rows[role] = result, trace
    for role, result in results.items():
        if not result["clean"]:
            raise ValueError(f"{role}/{result['step']}: {result['actual']} (clean={result['clean']})")
    if stats := report.get("network"):
        network.verify(artifacts, stats)
    suite.verify_pair(artifacts, report, results, rows)
    if report["verdict"] == "PASS" and any(result["verdict"] != "PASS" for result in results.values()):
        raise ValueError("verifier accepted a failed probe")
