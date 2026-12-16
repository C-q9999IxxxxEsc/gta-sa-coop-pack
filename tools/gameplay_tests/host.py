"""Disposable Windows host. Only base assets are shared with the managed instance."""
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import time
from contextlib import contextmanager

if __package__.startswith("tools."):
    from tools.modpack import GAME_SHA256, ROOT, read_json, sha
else:
    from modpack import GAME_SHA256, ROOT, read_json, sha

ASSETS = ("anim", "audio", "data", "models", "movies", "text")
SLOT = Path("GTA San Andreas User Files/GTASAsf1.b")
BIN = ROOT / "build/release/bin"


def inputs(instance, save):
    try:
        from win32com.shell import shell, shellcon
    except ImportError as exc:
        raise ValueError("Requires Windows and pywin32 (python -m pip install pywin32)") from exc
    if not instance:
        found = list((ROOT / "dist").glob("*/instance/instance.json"))
        if len(found) != 1:
            raise ValueError(f"Found {len(found)} managed instances. Specify --instance PATH")
        instance = found[0].parent
    instance = instance.resolve()
    if not (instance / "instance.json").is_file() or sha(instance / "gta_sa.exe") != GAME_SHA256:
        raise ValueError(f"Expected a managed classic 1.0 US instance at {instance}")
    save = save or Path(shell.SHGetFolderPath(0, shellcon.CSIDL_PERSONAL, 0, 0)) / SLOT
    if not save.is_file():
        raise ValueError(f"Missing free-roam save {save}; specify --save PATH")
    data = save.read_bytes()
    if not data.startswith(b"BLOCK") or sum(data[:-4]) != int.from_bytes(data[-4:], "little"):
        raise ValueError(f"Invalid save header/checksum: {save}")
    return instance, save.resolve()


def build(artifacts, targets):
    cmd = [sys.executable, "tools/build.py", "client", "server", *targets, "--with", "tools/gameplay_tests/probe"]
    with (artifacts / "build.log").open("w") as log:
        subprocess.run(cmd, cwd=ROOT, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=300)
    return read_json(BIN.parent / "build-info.json")


def connection():
    with socket.socket(type=socket.SOCK_DGRAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1], os.urandom(8).hex()


@contextmanager
def sandbox(instance, save, *, session=None, guest=False):
    import _winapi
    base = Path(tempfile.gettempdir()) / "opencode"
    base.mkdir(exist_ok=True)
    game = Path(tempfile.mkdtemp(dir=base, prefix="sa"))
    links = []
    try:
        for name in ASSETS:
            source = (instance / name).resolve(strict=True)
            _winapi.CreateJunction(str(source), str(game / name))
            links.append(game / name)
        for name in ("gta_sa.exe", "Play-Modpack.cmd", "eax.dll", "ogg.dll", "vorbis.dll",
                     "vorbisFile.dll", "vorbisHooked.dll", "stream.ini"):
            shutil.copyfile(instance / name, game / name)
        (game / "coop").mkdir()
        (game / "scripts").mkdir()
        shutil.copyfile(BIN / "coop.dll", game / "coop.asi")
        shutil.copyfile(BIN / "coop-server.exe", game / "coop/coop-server.exe")
        profile = game / "p"
        (profile / SLOT).parent.mkdir(parents=True)
        shutil.copyfile(save, profile / SLOT)
        port, password = session or connection()
        (game / "coop/server.ini").write_text(f"[server]\ninternet=0\nport={port}\n")
        (game / "coop/coop.ini").write_text(f"""[player]
name={"Partner" if guest else "Probe"}
language=en
[connect]
mode={"join" if guest else "host"}
host=127.0.0.1
auto_connect=1
load_slot={0 if guest else 1}
port={port}
password={password}
[game]
user_dir={profile}
multi_instance=1
run_in_background=1
no_pause_menu=1
skip_intro=1
windowed=1
width=800
height=600
[voice]
enabled=0
[discord]
enabled=0
[debug]
firewall_prompt=0
""", encoding="utf-8")
        yield game
    finally:
        # Detach every asset before any recursive operation, even on a partial setup.
        for link in links:
            link.rmdir()
        # Job accounting can reach zero just before Windows releases the last log handle.
        deadline = time.monotonic() + 3
        while True:
            try:
                shutil.rmtree(game)
                break
            except OSError as error:
                if error.winerror not in (5, 32) or time.monotonic() >= deadline:
                    raise
                time.sleep(.05)


@contextmanager
def evidence(game, artifacts, plugin, reused=False, *, outputs=()):
    """Only this request's files and appended log records belong to its verdict."""
    outputs = ["timeline.jsonl", "result.json", "failure.bmp", *outputs]
    logs = ["coop/coop.log", "coop/crash.log", "scripts/hotreload/DevHotReload.log"]
    if plugin:
        logs.append(f"scripts/{plugin}.log")
    for name in outputs:
        (game / name).unlink(missing_ok=True)
    offsets = {name: (game / name).stat().st_size for name in logs if reused and (game / name).exists()}
    try:
        yield
    finally:
        for name in outputs + logs:
            if (game / name).is_file():
                with (game / name).open("rb") as src, (artifacts / Path(name).name).open("wb") as dst:
                    src.seek(offsets.get(name, 0))
                    shutil.copyfileobj(src, dst)


def select_display(job):
    """Accept the default adapter in our GTA's multi-monitor dialog (1.0 US psSelectDevice)."""
    import win32gui as gui
    import win32process

    owned = pids(job)

    def visit(hwnd, _):
        try:
            if win32process.GetWindowThreadProcessId(hwnd)[1] not in owned:
                return
            # 0x746241 opens resource 104; 0x745E50 handles IDOK.
            if gui.GetClassName(hwnd) == "#32770" and gui.GetWindowText(hwnd) == "Device Selection":
                gui.PostMessage(hwnd, 0x111, 1, 0)  # WM_COMMAND / IDOK
        except gui.error as exc:
            if exc.winerror != 1400:  # window closed during enumeration
                raise

    gui.EnumWindows(visit, None)


def pids(job):
    import win32job
    return win32job.QueryInformationJobObject(job, win32job.JobObjectBasicProcessIdList)


@contextmanager
def process(game, name=""):
    """Contain cmd, its detached game and local server in a private kill-on-close job."""
    import win32job as jobs
    import win32process as processes

    job = jobs.CreateJobObject(None, name)
    info = jobs.QueryInformationJobObject(job, jobs.JobObjectExtendedLimitInformation)
    info["BasicLimitInformation"]["LimitFlags"] = jobs.JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
    jobs.SetInformationJobObject(job, jobs.JobObjectExtendedLimitInformation, info)

    def active():
        return jobs.QueryInformationJobObject(job, jobs.JobObjectBasicAccountingInformation)["ActiveProcesses"]

    try:
        # An explicit .\ path still resolves when NoDefaultCurrentDirectoryInExePath is set.
        proc, thread, _, _ = processes.CreateProcess(
            os.environ["COMSPEC"], "cmd.exe /d /c .\\Play-Modpack.cmd", None, None, False,
            processes.CREATE_SUSPENDED | subprocess.CREATE_NO_WINDOW, None, str(game), processes.STARTUPINFO())
        try:
            jobs.AssignProcessToJobObject(job, proc)
        except Exception:
            processes.TerminateProcess(proc, 1)
            raise
        processes.ResumeThread(thread)
        yield job
    finally:
        jobs.TerminateJobObject(job, 1)
        deadline = time.monotonic() + 5
        while active() and time.monotonic() < deadline:
            time.sleep(.025)
        if active():
            raise RuntimeError("test process cleanup failed")
        job.Close()


def wait(game, job, deadline, output="result.json", pid=None, *, guest=False):
    while time.monotonic() < deadline:
        log = game / "coop/coop.log"
        text = log.read_text(encoding="utf-8", errors="replace") if log.exists() else ""
        if "Initialisation complete" in text:
            if "Module: GameplayProbe" not in text:
                raise ValueError("client loaded without the test probe")
            if not (game / "warm.txt").exists() and not (game / "timeline.jsonl").is_file():
                raise ValueError("probe did not register or start the requested case")
            if "Windowed mode 800x600" not in text and "Window procedure subclassed" not in text:
                select_display(job)
        for error in ("Flow error:", "Save file is not valid:", "LoadSaveFile: no file"):
            if error in text:
                raise ValueError(text[text.index(error):].splitlines()[0])
        active = pids(job)
        if not active or (pid and pid not in active) or "(unhandled) - see crash.log" in text:
            if pid or (game / "timeline.jsonl").exists() or (game / "coop/crash.log").exists():
                raise ChildProcessError("game exited before result")
            raise ValueError("launcher exited without starting probe")
        if (game / output).exists():
            loaded = game / "coop/world/partner_world.b" if guest else game / "p" / SLOT
            if f"Loading save {loaded}" not in text:
                raise ValueError(f"client did not load {loaded.name}")
            return
        time.sleep(.04)
    raise TimeoutError(f"deadline exceeded waiting for {output}")
