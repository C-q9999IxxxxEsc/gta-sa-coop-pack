"""Keep a private Windows job alive between CLI calls. Only the owner removes its sandbox."""
from contextlib import contextmanager
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import time
import uuid

if __package__.startswith("tools."):
    from tools import dev
    from tools.modpack import ROOT, read_json, sha
else:
    import dev
    from modpack import ROOT, read_json, sha
from . import host

STATE = ROOT / "build/test-session"
CURRENT = STATE / "current.json"
LAST = STATE / "last.json"
IDLE_SECONDS = 15 * 60


def atomic(path, text):
    tmp = path.with_suffix(".tmp")
    tmp.write_text(text, encoding="utf-8")
    tmp.replace(path)


@contextmanager
def exclusive():
    """Serialize builds and requests in this checkout, including --close."""
    import msvcrt
    STATE.mkdir(parents=True, exist_ok=True)
    with (STATE / "runner.lock").open("a+b") as lock:
        try:
            msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
        except OSError as exc:
            raise RuntimeError("another gameplay command is running in this checkout") from exc
        yield


def identity(instance, save, plugin, dependencies=()):
    # Exclude the reloadable mod itself. Everything else is immutable while GTA runs.
    files = [instance / "gta_sa.exe", instance / "vorbisFile.dll", instance / "Play-Modpack.cmd",
             host.BIN / "coop.dll", host.BIN / "coop-server.exe", save]
    if plugin:
        files.append(host.BIN / dev.HOST_ASI_NAME)
    files.extend(host.BIN / f"{dep}.asi" for dep in dependencies)
    values = [str(instance), plugin, dependencies, *(sha(p) for p in files)]
    return hashlib.sha256(json.dumps(values).encode()).hexdigest()


def install_dependencies(game, dependencies):
    # Static ASIs must be present before the loader runs. Windows locks them
    # for the process lifetime, so never overwrite them on a warm repeat.
    for dep in dependencies:
        shutil.copyfile(host.BIN / f"{dep}.asi", game / f"scripts/{dep}.asi")
        (game / f"scripts/{dep}.ini").write_text("[General]\nEnabled=1\n")


def keeper(name, key, instance, save, plugin, *dependencies):
    """Detached lifetime owner. This process never runs builds or accepts commands."""
    stop = STATE / (name + ".stop")
    try:
        with host.sandbox(Path(instance), Path(save)) as game:
            (game / "warm.txt").write_text(name)
            install_dependencies(game, dependencies)
            if plugin:
                if not dev.deploy_host(game, debug=False):
                    raise ValueError("could not deploy reload host")
                (game / "scripts/DevHotReload.ini").write_text("PollIntervalMs=50\nDebounceMs=0\nShowHudBanner=0\n")
                (game / f"scripts/{plugin}.ini").write_text("[General]\nEnabled=1\nDebug=1\n")
            with host.process(game, name) as job:
                atomic(CURRENT, json.dumps(dict(name=name, key=key, game=str(game))))
                while not stop.exists() and time.time() - CURRENT.stat().st_mtime < IDLE_SECONDS:
                    if not host.pids(job):
                        # Give the CLI time to save crash evidence before removing the sandbox.
                        for _ in range(50):
                            if stop.exists():
                                break
                            time.sleep(.1)
                        break
                    time.sleep(.1)
    finally:
        if CURRENT.exists() and read_json(CURRENT)["name"] == name:
            CURRENT.unlink()
        stop.unlink(missing_ok=True)


def current():
    import win32job
    if not CURRENT.exists():
        return None
    state = read_json(CURRENT)
    try:
        job = win32job.OpenJobObject(win32job.JOB_OBJECT_QUERY, False, state["name"])
    except win32job.error as exc:
        if exc.winerror != 2:
            raise
        CURRENT.unlink(missing_ok=True)  # owner died, kill-on-close disposed of its job
        return None
    return state, job


def close():
    info = current()
    if not info:
        return
    state, job = info
    job.Close()
    (STATE / (state["name"] + ".stop")).touch()
    deadline = time.monotonic() + 12
    while CURRENT.exists():
        if time.monotonic() >= deadline:
            raise RuntimeError("warm host did not shut down cleanly")
        time.sleep(.05)


def reusable(state, job, key):
    """A killed runner may leave a probe result without ever verifying cleanup."""
    game = Path(state["game"])
    if state["key"] != key or not all((game / name).is_file() for name in ("warm.txt", "ready.json", "result.json")):
        return False
    pid = read_json(game / "ready.json")["pid"]
    if (game / "warm.txt").read_text() != state["name"] or pid not in host.pids(job):
        return False
    run = read_json(game / "result.json")["run_id"]
    summary = ROOT / "build/test-runs" / run / "summary.json"
    if not summary.is_file():
        return False
    report = read_json(summary)
    return report["run_id"] == run and report.get("game_pid") == pid and report.get("clean", False)


def acquire(instance, save, plugin, artifacts, repeating, dependencies=()):
    key = identity(instance, save, plugin, dependencies)
    info = current()
    if info:
        state, job = info
        if reusable(state, job, key):
            CURRENT.touch()
            return Path(state["game"]), job, True
        job.Close()
        close()
    if repeating:
        raise RuntimeError("lost compatible warm session during repeat")

    name = "SA-Coop-Test-" + uuid.uuid4().hex
    cmd = [sys.executable, "-m", "gameplay_tests.warm", name, key, str(instance), str(save), plugin or "", *dependencies]
    with (artifacts / "owner.log").open("w") as log:
        proc = subprocess.Popen(cmd, cwd=ROOT / "tools", stdin=subprocess.DEVNULL, stdout=log,
                                stderr=subprocess.STDOUT, creationflags=subprocess.DETACHED_PROCESS)
    deadline = time.monotonic() + 15
    while not CURRENT.exists():
        if proc.poll() is not None:
            raise RuntimeError("could not start warm host; see owner.log")
        if time.monotonic() >= deadline:
            (STATE / (name + ".stop")).touch()
            raise TimeoutError("warm host did not start")
        time.sleep(.04)
    state, job = current()
    if state["name"] != name:
        job.Close()
        raise RuntimeError("unexpected warm host")
    return Path(state["game"]), job, False


if __name__ == "__main__":
    keeper(*sys.argv[1:])
