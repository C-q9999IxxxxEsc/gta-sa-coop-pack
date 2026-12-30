#!/usr/bin/env python3
"""
Developer hot-reload workflow for GTA SA Co-op Pack.

Automatically discovers hot-reloadable custom ASI mods from the declarative mod
registry (tools/mod_registry.py -> mod.json with build.hotReload=true), installs
the dev-only DevHotReload.asi host into a local GTA San Andreas folder, watches
source/INI/mod.json files, runs incremental builds, and deploys updates atomically
so mods hot-reload live inside the running game without restarting GTA SA.
Also supports fast rebuild + deploy/restart for coop.asi.

Examples:
    python tools/dev.py setup --game "C:\\Games\\GTA San Andreas"
    python tools/dev.py watch
    python tools/dev.py watch --target my_mod --debug
    python tools/dev.py deploy --target client --restart
    python tools/dev.py status
    python tools/dev.py teardown
"""
import argparse
import ctypes
from ctypes import wintypes
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parent.parent
TOOLS_DIR = Path(__file__).resolve().parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))
import mod_registry  # noqa: E402

# Share local gameDir config with tools/modpack.py sync (with fallback to legacy .dev-config.json).
CONFIG_FILE = ROOT / ".modpack-dev.json"
LEGACY_CONFIG_FILE = ROOT / ".dev-config.json"
HOST_ASI_NAME = "DevHotReload.asi"
BACKUP_SUFFIX = ".dev-backup"

DRIVER = "modpack/mods/self-driving"
COOP_WATCH_DIRS = ["src/client", "src/common", f"{DRIVER}/src/gps", f"{DRIVER}/include/drive",
                   f"{DRIVER}/src/game/PlayerSteering.h"]
HOST_WATCH_DIRS = ["modpack/hot-reload"]
CODE_EXTS = {".cpp", ".h", ".hpp", ".c", ".rc"}


def discover_hot_reload_mods(root: Path | None = None) -> list[dict]:
    """Read hot-reloadable mods directly from the declarative mod registry."""
    return mod_registry.hot_reload_mods(root or ROOT)


def _mod_matches_scope(mod: dict, scope: str) -> bool:
    return scope in ("all", mod["target"], mod.get("id"))


def _mod_install_rel(mod: dict) -> str:
    return mod.get("install_to") or f"scripts/{mod['bin']}"


def stamp_now():
    return time.strftime("%H:%M:%S")


def log(msg):
    print(f"[{stamp_now()}] {msg}", flush=True)


def load_saved_config():
    for candidate in (CONFIG_FILE, LEGACY_CONFIG_FILE):
        if candidate.is_file():
            try:
                return json.loads(candidate.read_text(encoding="utf-8"))
            except (OSError, json.JSONDecodeError):
                pass
    return {}


def save_config(data):
    CONFIG_FILE.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")


def resolve_game_dir(cli_game):
    if cli_game:
        game = Path(cli_game).expanduser().resolve()
    else:
        saved = load_saved_config().get("gameDir")
        if not saved:
            raise ValueError(
                'No GTA San Andreas folder configured. Pass --game "C:\\path\\to\\GTA San Andreas" '
                "(it will be remembered in .modpack-dev.json)."
            )
        game = Path(saved).resolve()
    if not game.is_dir():
        raise ValueError(f"Game directory does not exist: {game}")
    if not (game / "gta_sa.exe").is_file():
        raise ValueError(f"gta_sa.exe not found in: {game}")
    return game


def remember_game_dir(game: Path):
    cfg = load_saved_config()
    cfg["gameDir"] = str(game)
    save_config(cfg)


def bin_dir(debug: bool) -> Path:
    return ROOT / "build" / ("debug" if debug else "release") / "bin"


def atomic_copy(src: Path, dst: Path):
    """Copy src to dst via a same-directory temp file + os.replace so readers never see partial writes."""
    dst.parent.mkdir(parents=True, exist_ok=True)
    tmp = dst.with_name(f"{dst.name}.tmp.{os.getpid()}")
    try:
        shutil.copyfile(src, tmp)
        os.replace(tmp, dst)
    finally:
        if tmp.exists():
            try:
                tmp.unlink()
            except OSError:
                pass


def is_game_running() -> bool:
    if os.name != "nt":
        return False
    # Use Toolhelp32 directly in-process (sub-millisecond, no WMI/tasklist hang risk).
    TH32CS_SNAPPROCESS = 0x00000002
    INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value

    class PROCESSENTRY32W(ctypes.Structure):
        _fields_ = [
            ("dwSize", wintypes.DWORD),
            ("cntUsage", wintypes.DWORD),
            ("th32ProcessID", wintypes.DWORD),
            ("th32DefaultHeapID", ctypes.c_void_p),
            ("th32ModuleID", wintypes.DWORD),
            ("cntThreads", wintypes.DWORD),
            ("th32ParentProcessID", wintypes.DWORD),
            ("pcPriClassBase", wintypes.LONG),
            ("dwFlags", wintypes.DWORD),
            ("szExeFile", wintypes.WCHAR * 260),
        ]

    kernel32 = ctypes.windll.kernel32
    kernel32.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
    kernel32.Process32FirstW.argtypes = [wintypes.HANDLE, ctypes.POINTER(PROCESSENTRY32W)]
    kernel32.Process32NextW.argtypes = [wintypes.HANDLE, ctypes.POINTER(PROCESSENTRY32W)]
    kernel32.CloseHandle.argtypes = [wintypes.HANDLE]

    snap = kernel32.CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)
    if not snap or snap == INVALID_HANDLE_VALUE:
        return False
    try:
        entry = PROCESSENTRY32W()
        entry.dwSize = ctypes.sizeof(PROCESSENTRY32W)
        if not kernel32.Process32FirstW(snap, ctypes.byref(entry)):
            return False
        while True:
            if entry.szExeFile.lower() == "gta_sa.exe":
                return True
            if not kernel32.Process32NextW(snap, ctypes.byref(entry)):
                return False
    finally:
        kernel32.CloseHandle(snap)


def stop_game(timeout_sec: float = 6.0) -> bool:
    if not is_game_running():
        return True
    log("Closing running gta_sa.exe...")
    try:
        subprocess.run(["taskkill", "/IM", "gta_sa.exe"], capture_output=True, text=True, timeout=5)
    except subprocess.TimeoutExpired:
        pass
    deadline = time.monotonic() + timeout_sec
    while time.monotonic() < deadline:
        if not is_game_running():
            return True
        time.sleep(0.2)
    log("Force-closing gta_sa.exe...")
    try:
        subprocess.run(["taskkill", "/F", "/IM", "gta_sa.exe"], capture_output=True, text=True, timeout=5)
    except subprocess.TimeoutExpired:
        pass
    deadline = time.monotonic() + 3.0
    while time.monotonic() < deadline:
        if not is_game_running():
            return True
        time.sleep(0.2)
    return not is_game_running()


def launch_game(game: Path):
    launcher = game / "Play-Modpack.cmd"
    if launcher.is_file():
        log(f"Launching {launcher.name}...")
        subprocess.Popen(["cmd", "/c", str(launcher)], cwd=str(game))
    else:
        exe = game / "gta_sa.exe"
        log(f"Launching {exe.name}...")
        subprocess.Popen([str(exe)], cwd=str(game))


def run_build(targets, debug: bool):
    cmd = [sys.executable, str(ROOT / "tools" / "build.py"), "--dev-host"]
    if debug:
        cmd.append("--debug")
    cmd.extend(targets)
    t0 = time.monotonic()
    r = subprocess.run(cmd, cwd=str(ROOT), capture_output=True, text=True)
    elapsed = time.monotonic() - t0
    return r.returncode == 0, elapsed, (r.stdout + "\n" + r.stderr).strip()


def deploy_host(game: Path, debug: bool) -> bool:
    src = bin_dir(debug) / HOST_ASI_NAME
    if not src.is_file():
        raise ValueError(f"Built host binary missing: {src}")
    dst = game / "scripts" / HOST_ASI_NAME
    try:
        atomic_copy(src, dst)
        return True
    except PermissionError:
        log(f"{HOST_ASI_NAME} is currently loaded by gta_sa.exe; restart the game to update the host itself.")
        return False


def park_static_mod(game: Path, mod: dict):
    """Move a static release copy aside so only scripts/hotreload/<Mod>.asi runs."""
    static_asi = game / _mod_install_rel(mod)
    backup_asi = static_asi.with_name(static_asi.name + BACKUP_SUFFIX)
    if not static_asi.is_file():
        return
    if backup_asi.is_file():
        try:
            static_asi.unlink()
            log(f"Removed duplicate static {static_asi.relative_to(game)}")
        except PermissionError:
            log(f"Static {static_asi.relative_to(game)} is locked by gta_sa.exe (will defer to host on restart).")
        return
    try:
        static_asi.rename(backup_asi)
        log(f"Backed up static {static_asi.relative_to(game)} -> {backup_asi.name}")
    except PermissionError:
        log(f"Static {static_asi.relative_to(game)} is locked by gta_sa.exe; close the game once to switch cleanly.")


def deploy_hot_reload_mod(game: Path, mod: dict, debug: bool, deploy_ini: bool = False, overwrite_ini: bool = False):
    bdir = bin_dir(debug)
    if mod.get('target') == 'self_driving':
        bdir /= 'dev'
    src = bdir / mod["bin"]
    if not src.is_file():
        raise ValueError(f"Built mod binary missing: {src}")

    hr_dir = game / "scripts" / "hotreload"
    hr_dir.mkdir(parents=True, exist_ok=True)
    park_static_mod(game, mod)

    pdb_name = mod.get("pdb")
    if pdb_name and (bdir / pdb_name).is_file():
        try:
            atomic_copy(bdir / pdb_name, hr_dir / pdb_name)
        except PermissionError:
            pass

    atomic_copy(src, hr_dir / mod["bin"])

    if deploy_ini and mod.get("ini_src") and mod.get("ini_dst"):
        ini_src = Path(mod["ini_src"])
        if not ini_src.is_absolute():
            ini_src = ROOT / ini_src
        ini_dst = game / mod["ini_dst"]
        if ini_src.is_file() and (overwrite_ini or not ini_dst.is_file()):
            atomic_copy(ini_src, ini_dst)
            log(f"Deployed {mod['ini_dst']}")


def deploy_mod_ini(game: Path, mod: dict):
    if not mod.get("ini_src") or not mod.get("ini_dst"):
        return
    ini_src = Path(mod["ini_src"])
    if not ini_src.is_absolute():
        ini_src = ROOT / ini_src
    ini_dst = game / mod["ini_dst"]
    if ini_src.is_file():
        atomic_copy(ini_src, ini_dst)
        log(f"Deployed {mod['ini_dst']} (live config hot-reload)")


def deploy_coop(game: Path, debug: bool, allow_restart: bool = False) -> bool:
    bdir = bin_dir(debug)
    src_dll = bdir / "coop.dll"
    if not src_dll.is_file():
        raise ValueError(f"Built coop binary missing: {src_dll}")

    was_running = is_game_running()
    if was_running:
        if not allow_restart:
            log("coop.dll built OK, but coop.asi is locked by running gta_sa.exe.")
            log("Run 'python tools/dev.py restart' (or pass --auto-restart-coop) to swap coop.asi and relaunch.")
            return False
        if not stop_game():
            log("ERROR: Could not stop gta_sa.exe to replace coop.asi.")
            return False

    atomic_copy(src_dll, game / "coop.asi")
    src_pdb = bdir / "coop.pdb"
    if src_pdb.is_file():
        try:
            atomic_copy(src_pdb, game / "coop" / "coop.pdb")
        except PermissionError:
            pass
    log("Deployed coop.asi")

    if was_running and allow_restart:
        launch_game(game)
    return True


def setup_dev(game: Path, debug: bool, overwrite_ini: bool = False):
    remember_game_dir(game)
    mods = discover_hot_reload_mods()
    targets = ["hot_reload"] + [m["target"] for m in mods]
    log(f"Building dev targets ({', '.join(targets)})...")
    ok, elapsed, out = run_build(targets, debug)
    if not ok:
        print(out)
        raise RuntimeError("Build failed during dev setup.")
    log(f"Built in {elapsed:.2f}s")

    deploy_host(game, debug)
    for mod in mods:
        deploy_hot_reload_mod(game, mod, debug, deploy_ini=True, overwrite_ini=overwrite_ini)

    mod_names = ", ".join(m["bin"] for m in mods) if mods else "(none yet; set build.hotReload=true in mod.json)"
    log(f"Dev hot-reload enabled in: {game}")
    log("  Host: scripts/DevHotReload.asi  (in-game manual reload: Ctrl+F10)")
    log(f"  Mods: {mod_names}")
    log("Next: run 'python tools/dev.py watch' while GTA SA is running.")


def teardown_dev(game: Path, debug: bool = False, mods: list[dict] | None = None):
    if is_game_running():
        raise RuntimeError("Close gta_sa.exe before running teardown so DevHotReload.asi can be removed cleanly.")

    host_asi = game / "scripts" / HOST_ASI_NAME
    if host_asi.is_file():
        host_asi.unlink()
        log(f"Removed scripts/{HOST_ASI_NAME}")

    hr_dir = game / "scripts" / "hotreload"
    if hr_dir.exists():
        shutil.rmtree(hr_dir)
        log("Removed scripts/hotreload/")

    # Restore any *.dev-backup static plugins parked under the game folder (plus registry mods).
    restored: set[Path] = set()
    for backup in sorted((game / "scripts").glob(f"*{BACKUP_SUFFIX}")) if (game / "scripts").is_dir() else []:
        orig = backup.with_name(backup.name[: -len(BACKUP_SUFFIX)])
        if orig.is_file():
            orig.unlink()
        backup.rename(orig)
        restored.add(orig.resolve())
        log(f"Restored {orig.relative_to(game)} from {backup.name}")

    for mod in (mods if mods is not None else discover_hot_reload_mods()):
        static_asi = game / _mod_install_rel(mod)
        backup_asi = static_asi.with_name(static_asi.name + BACKUP_SUFFIX)
        if backup_asi.is_file():
            if static_asi.is_file():
                static_asi.unlink()
            backup_asi.rename(static_asi)
            restored.add(static_asi.resolve())
            log(f"Restored {static_asi.relative_to(game)} from {backup_asi.name}")
        elif static_asi.resolve() not in restored and not static_asi.is_file():
            built = bin_dir(debug) / mod["bin"]
            if built.is_file():
                atomic_copy(built, static_asi)
                log(f"Restored {static_asi.relative_to(game)} from build output")

    log(f"Dev hot-reload disabled cleanly in: {game}")


def snapshot_mtimes(paths_and_exts):
    """Return {Path: (mtime_ns, size)} for watched files."""
    state = {}
    for base, exts in paths_and_exts:
        if base.is_file():
            try:
                st = base.stat()
                state[base] = (st.st_mtime_ns, st.st_size)
            except OSError:
                pass
        elif base.is_dir():
            for p in base.rglob("*"):
                if p.is_file() and (not exts or p.suffix.lower() in exts or p.name.lower() in exts):
                    try:
                        st = p.stat()
                        state[p] = (st.st_mtime_ns, st.st_size)
                    except OSError:
                        pass
    return state


def classify_changed_paths(changed_paths, watch_scope, mods: list[dict] | None = None, root: Path | None = None):
    """Map changed repo paths into {mod_targets, ini_mods, host_changed, coop_changed, registry_changed}."""
    base_root = (root or ROOT).resolve()
    mod_list = mods if mods is not None else discover_hot_reload_mods(base_root)

    mod_targets = set()
    ini_mods = []
    host_changed = False
    coop_changed = False
    registry_changed = False

    def under(path: Path, rel_dir: str) -> bool:
        try:
            path.resolve().relative_to((base_root / rel_dir).resolve())
            return True
        except ValueError:
            return False

    for p in changed_paths:
        rp = p.resolve()
        if rp.name == "mod.json" and under(rp, "modpack"):
            registry_changed = True

        for mod in mod_list:
            if not _mod_matches_scope(mod, watch_scope):
                continue
            if mod.get("ini_src"):
                ini_path = Path(mod["ini_src"])
                if not ini_path.is_absolute():
                    ini_path = base_root / ini_path
                if rp == ini_path.resolve():
                    if mod not in ini_mods:
                        ini_mods.append(mod)
                    continue
            exts = mod.get("watch_exts", CODE_EXTS)
            if (rp.suffix.lower() in exts or rp.name.lower() in exts) and any(under(rp, d) for d in mod["watch_dirs"]):
                mod_targets.add(mod["target"])

        if watch_scope in ("all", "hot_reload") and any(under(rp, d) for d in HOST_WATCH_DIRS):
            if rp.suffix.lower() in CODE_EXTS:
                host_changed = True
                if rp.name == "driver_loader.h" and watch_scope == "all":
                    mod_targets.add("self_driving")
                if rp.name == "hot_reload_api.h":
                    for mod in mod_list:
                        if _mod_matches_scope(mod, watch_scope):
                            mod_targets.add(mod["target"])

        if watch_scope in ("all", "client") and any(under(rp, d) for d in COOP_WATCH_DIRS):
            if rp.suffix.lower() in CODE_EXTS:
                coop_changed = True

    return {
        "mod_targets": sorted(mod_targets),
        "ini_mods": ini_mods,
        "host_changed": host_changed,
        "coop_changed": coop_changed,
        "registry_changed": registry_changed,
    }


def build_watch_spec(watch_scope, mods: list[dict] | None = None, root: Path | None = None):
    base_root = root or ROOT
    mod_list = mods if mods is not None else discover_hot_reload_mods(base_root)
    specs = []
    # Watch mod.json manifests so newly added/toggled hotReload=true mods are picked up live.
    if (base_root / "modpack").is_dir():
        specs.append((base_root / "modpack", {"mod.json"}))
    for mod in mod_list:
        if _mod_matches_scope(mod, watch_scope):
            for d in mod["watch_dirs"]:
                specs.append((base_root / d, mod.get("watch_exts", CODE_EXTS)))
            if mod.get("ini_src"):
                ini_path = Path(mod["ini_src"])
                if not ini_path.is_absolute():
                    ini_path = base_root / ini_path
                specs.append((ini_path, None))
    if watch_scope in ("all", "hot_reload"):
        for d in HOST_WATCH_DIRS:
            specs.append((base_root / d, CODE_EXTS))
    if watch_scope in ("all", "client"):
        for d in COOP_WATCH_DIRS:
            specs.append((base_root / d, CODE_EXTS))
    return specs


def watch_loop(game: Path, scope: str, debug: bool, auto_restart_coop: bool, poll_sec: float = 0.25):
    remember_game_dir(game)

    if scope != "client":
        setup_dev(game, debug, overwrite_ini=False)
    else:
        log("Building client (coop.dll)...")
        ok, elapsed, out = run_build(["client"], debug)
        if ok:
            log(f"client built in {elapsed:.2f}s")
            deploy_coop(game, debug, allow_restart=auto_restart_coop)
        else:
            print(out)

    mods = discover_hot_reload_mods()
    specs = build_watch_spec(scope, mods)
    prev = snapshot_mtimes(specs)
    log(f"Watching ({scope}, {'debug' if debug else 'release'}, {len(mods)} registry hot-reload mod(s))... Press Ctrl+C to stop.")

    pending_changed = set()
    last_change_time = 0.0
    debounce_sec = 0.22

    try:
        while True:
            time.sleep(poll_sec)
            cur = snapshot_mtimes(specs)
            diffs = set()
            for p, sig in cur.items():
                if prev.get(p) != sig:
                    diffs.add(p)
            for p in prev:
                if p not in cur:
                    diffs.add(p)
            prev = cur

            now = time.monotonic()
            if diffs:
                pending_changed.update(diffs)
                last_change_time = now
                continue

            if not pending_changed or (now - last_change_time) < debounce_sec:
                continue

            batch = sorted(pending_changed)
            pending_changed.clear()
            rel_names = [str(p.relative_to(ROOT)).replace("\\", "/") for p in batch[:4]]
            suffix = f" (+{len(batch) - 4} more)" if len(batch) > 4 else ""
            log(f"Changed: {', '.join(rel_names)}{suffix}")

            plan = classify_changed_paths(batch, scope, mods)

            # Refresh registry dynamically if any mod.json changed.
            newly_discovered_targets = []
            if plan["registry_changed"]:
                try:
                    new_mods = discover_hot_reload_mods()
                    old_by_target = {m["target"]: m for m in mods}
                    for m in new_mods:
                        if m["target"] not in old_by_target and _mod_matches_scope(m, scope):
                            log(f"Discovered new hot-reload mod from registry: {m['id']} ({m['bin']})")
                            newly_discovered_targets.append(m["target"])
                    mods = new_mods
                    specs = build_watch_spec(scope, mods)
                    prev = snapshot_mtimes(specs)
                    plan = classify_changed_paths(batch, scope, mods)
                except ValueError as exc:
                    log(f"Registry error (fix mod.json to resume): {exc}")
                    continue

            # 1. Instant INI deploys (no compilation needed).
            for mod in plan["ini_mods"]:
                deploy_mod_ini(game, mod)

            # 2. Build changed targets in one incremental build.py call.
            mod_targets = sorted(set(plan["mod_targets"]) | set(newly_discovered_targets))
            build_targets = list(mod_targets)
            if plan["host_changed"]:
                build_targets.append("hot_reload")
            if plan["coop_changed"]:
                build_targets.append("client")

            if not build_targets:
                continue

            ok, elapsed, out = run_build(build_targets, debug)
            if not ok:
                log(f"BUILD FAILED ({elapsed:.2f}s):")
                print(out, flush=True)
                continue

            log(f"Built {', '.join(build_targets)} in {elapsed:.2f}s")

            if plan["host_changed"]:
                if deploy_host(game, debug):
                    log(f"Deployed scripts/{HOST_ASI_NAME}")

            by_target = {m["target"]: m for m in mods}
            for tname in mod_targets:
                mod = by_target.get(tname)
                if not mod:
                    continue
                is_new = tname in newly_discovered_targets
                deploy_hot_reload_mod(game, mod, debug, deploy_ini=is_new)
                log(f"Deployed scripts/hotreload/{mod['bin']} -> live hot-reload!")

            if plan["coop_changed"]:
                deploy_coop(game, debug, allow_restart=auto_restart_coop)
    except KeyboardInterrupt:
        log("Watcher stopped.")


def show_status(game: Path):
    host_installed = (game / "scripts" / HOST_ASI_NAME).is_file()
    hr_dir = game / "scripts" / "hotreload"
    deployed = sorted(p.name for p in hr_dir.glob("*") if p.is_file() and p.suffix.lower() in (".asi", ".dll")) if hr_dir.is_dir() else []
    registered = discover_hot_reload_mods()
    reg_desc = ", ".join(f"{m['id']} ({m['bin']})" for m in registered) if registered else "(none with build.hotReload=true)"
    print(f"Game folder:      {game}")
    print(f"gta_sa.exe:       {'RUNNING' if is_game_running() else 'not running'}")
    print(f"DevHotReload.asi: {'INSTALLED' if host_installed else 'not installed'}")
    print(f"Registry mods:    {reg_desc}")
    print(f"Deployed mods:    {', '.join(deployed) if deployed else '(none)'}")
    log_path = hr_dir / "DevHotReload.log"
    if log_path.is_file():
        lines = log_path.read_text(encoding="utf-8", errors="replace").splitlines()
        tail = lines[-10:]
        print("\nRecent DevHotReload.log:")
        for line in tail:
            print("  " + line)


def _valid_scopes(mods: list[dict]) -> list[str]:
    seen = ["all", "client", "hot_reload"]
    for m in mods:
        for key in (m["target"], m.get("id")):
            if key and key not in seen:
                seen.append(key)
    return seen


def main():
    mods = discover_hot_reload_mods()
    valid_scopes = _valid_scopes(mods)

    ap = argparse.ArgumentParser(description="GTA SA Co-op Pack dev hot-reload workflow")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_setup = sub.add_parser("setup", help="build and install DevHotReload.asi + hot-reloadable mods into game dir")
    p_setup.add_argument("--game", help="path to GTA San Andreas folder (saved to .modpack-dev.json)")
    p_setup.add_argument("--debug", action="store_true", help="use debug (-O0) binaries")
    p_setup.add_argument("--overwrite-ini", action="store_true", help="overwrite existing mod INI files in game dir")

    p_watch = sub.add_parser("watch", help="watch source, INI & mod.json files, auto-build and hot-reload live in GTA SA")
    p_watch.add_argument("--game", help="path to GTA San Andreas folder")
    p_watch.add_argument("--target", choices=valid_scopes, default="all", help="what to watch (default: all)")
    p_watch.add_argument("--debug", action="store_true", help="build debug (-O0) binaries")
    p_watch.add_argument("--auto-restart-coop", action="store_true",
                         help="automatically close/relaunch GTA SA when coop.asi is rebuilt")

    p_deploy = sub.add_parser("deploy", help="one-shot build and deploy")
    p_deploy.add_argument("--game", help="path to GTA San Andreas folder")
    p_deploy.add_argument("--target", choices=valid_scopes, default="all")
    p_deploy.add_argument("--debug", action="store_true")
    p_deploy.add_argument("--overwrite-ini", action="store_true")
    p_deploy.add_argument("--restart", action="store_true", help="close GTA SA if running, deploy, and relaunch")

    p_restart = sub.add_parser("restart", help="close GTA SA, deploy latest coop.asi & hot-reload mods, and relaunch")
    p_restart.add_argument("--game", help="path to GTA San Andreas folder")
    p_restart.add_argument("--debug", action="store_true")
    p_restart.add_argument("--skip-build", action="store_true", help="deploy existing build output without rebuilding")

    p_status = sub.add_parser("status", help="show dev hot-reload installation status and recent log")
    p_status.add_argument("--game", help="path to GTA San Andreas folder")

    p_down = sub.add_parser("teardown", aliases=["disable"], help="remove DevHotReload.asi and restore static mod layout")
    p_down.add_argument("--game", help="path to GTA San Andreas folder")

    args = ap.parse_args()
    try:
        game = resolve_game_dir(args.game)
        if args.cmd == "setup":
            setup_dev(game, args.debug, overwrite_ini=args.overwrite_ini)
        elif args.cmd == "watch":
            watch_loop(game, args.target, args.debug, auto_restart_coop=args.auto_restart_coop)
        elif args.cmd == "deploy":
            remember_game_dir(game)
            if args.restart and is_game_running():
                stop_game()
            targets = []
            if args.target in ("all", "hot_reload"):
                targets.append("hot_reload")
            for mod in mods:
                if _mod_matches_scope(mod, args.target):
                    targets.append(mod["target"])
            if args.target in ("all", "client"):
                targets.append("client")
            ok, elapsed, out = run_build(targets, args.debug)
            if not ok:
                print(out)
                return 1
            log(f"Built {', '.join(targets)} in {elapsed:.2f}s")
            if "hot_reload" in targets:
                deploy_host(game, args.debug)
            for mod in mods:
                if mod["target"] in targets:
                    deploy_hot_reload_mod(game, mod, args.debug, deploy_ini=True, overwrite_ini=args.overwrite_ini)
                    log(f"Deployed scripts/hotreload/{mod['bin']}")
            if "client" in targets:
                deploy_coop(game, args.debug, allow_restart=False)
            if args.restart:
                launch_game(game)
        elif args.cmd == "restart":
            remember_game_dir(game)
            if not args.skip_build:
                targets = ["client", "hot_reload"] + [m["target"] for m in mods]
                ok, elapsed, out = run_build(targets, args.debug)
                if not ok:
                    print(out)
                    return 1
                log(f"Built {', '.join(targets)} in {elapsed:.2f}s")
            stop_game()
            deploy_host(game, args.debug)
            for mod in mods:
                deploy_hot_reload_mod(game, mod, args.debug, deploy_ini=True, overwrite_ini=False)
            deploy_coop(game, args.debug, allow_restart=False)
            launch_game(game)
        elif args.cmd == "status":
            show_status(game)
        elif args.cmd in ("teardown", "disable"):
            teardown_dev(game)
    except (ValueError, RuntimeError, OSError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
