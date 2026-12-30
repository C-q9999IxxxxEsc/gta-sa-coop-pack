#!/usr/bin/env python3
"""Pinned dependency manager, fast repo-to-game sync, and Windows modpack release builder."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.request
import zipfile

ROOT = Path(__file__).resolve().parent.parent
if str(Path(__file__).resolve().parent) not in sys.path:
    sys.path.insert(0, str(Path(__file__).resolve().parent))
import mod_registry

PACK = ROOT / "modpack"
CACHE = ROOT / ".modpack-cache"
LOCK = PACK / "dependencies.lock.json"
DEV_CONFIG = ROOT / ".modpack-dev.json"
ARCHIVE = "modpack-dependencies.zip"
# The small v0.5.2 archive carries the same complete manifest as the pinned installer.
BASE_VERSION = "0.5.2"
BASE_INDEX = "GTA-SA-Coop-Update-0.5.2-7f9115e6f23c4ef1-c624fe9e1e2a8745.zip"
BASE_INDEX_SHA256 = "4bba71800a9d0b7068cbee5da7541abf0f50b128ec17a27a9b67bc461c58afe5"
ASSET_COMPONENTS = ("modloader", "framerate", "clothing", "shopping", "shopping-compat")
GAME_SHA256 = "a559aa772fd136379155efa71f00c47aad34bbfeae6196b0fe1047d0645cbd26"
VORBIS_SHA256 = "a08923479000cec366967fb8259e0920b7aa18859722c7dda1415726bed4774f"

FORBIDDEN_TOP_LEVEL = {
    "gta_sa.exe",
    "vorbishooked.dll",
    ".gta-sa-coop-pack",
    "models",
    "data",
    "audio",
    "anim",
    "movies",
    "text",
}
JUNK_NAMES = {"thumbs.db", ".ds_store", "desktop.ini"}
JUNK_SUFFIXES = {".log", ".bak", ".pdb"}


def sha(path: Path) -> str:
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def read_json(path: Path) -> dict:
    return json.loads(path.read_text(encoding="utf-8-sig"))


def write_json(path: Path, value: dict) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def safe_path(root: Path, relative: str) -> Path:
    p = PurePosixPath(relative)
    if (
        not relative
        or "\\" in relative
        or ":" in relative
        or p.is_absolute()
        or any(part in ("", ".", "..") or part.endswith((".", " ")) for part in relative.split("/"))
    ):
        raise ValueError(f"Unsafe manifest path: {relative}")
    dest = root.joinpath(*p.parts)
    if not dest.resolve().is_relative_to(root.resolve()):
        raise ValueError(f"Path escapes root: {relative}")
    return dest


def validate_game_relpath(relative: str) -> str:
    rel = mod_registry.safe_rel_posix(relative)
    first = rel.split("/", 1)[0].lower()
    if first in FORBIDDEN_TOP_LEVEL:
        raise ValueError(f"Path attempts to overwrite base game or state files: {rel}")
    return rel


def records(root: Path) -> list[dict]:
    return [
        {"path": p.relative_to(root).as_posix(), "sha256": sha(p), "size": p.stat().st_size}
        for p in sorted(root.rglob("*"))
        if p.is_file()
    ]


def make_zip(root: Path, dest: Path, *, exclude: frozenset[str] = frozenset()) -> None:
    """Fixed order, metadata and timestamps; same payload gives the same archive."""
    dest.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(dest, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as z:
        for path in sorted(root.rglob("*")):
            relative = path.relative_to(root).as_posix()
            if relative in exclude or not path.is_file():
                continue
            info = zipfile.ZipInfo(relative, date_time=(2026, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o100644 << 16
            with safe_path(root, relative).open("rb") as src, z.open(info, "w", force_zip64=True) as out:
                shutil.copyfileobj(src, out)


def pinned_base_hashes() -> dict[str, str]:
    index = CACHE / BASE_INDEX
    if not index.is_file() or sha(index) != BASE_INDEX_SHA256:
        CACHE.mkdir(parents=True, exist_ok=True)
        url = f"https://github.com/C-q9999IxxxxEsc/gta-sa-coop-pack/releases/download/pack-v{BASE_VERSION}/{BASE_INDEX}"
        with tempfile.TemporaryDirectory(dir=CACHE) as tmp:
            download = Path(tmp) / BASE_INDEX
            urllib.request.urlretrieve(url, download)
            if sha(download) != BASE_INDEX_SHA256:
                raise ValueError("Pinned base manifest archive checksum mismatch.")
            download.replace(index)
    with zipfile.ZipFile(index) as archive:
        base = json.loads(archive.read("manifest.json"))
    if base["version"] != BASE_VERSION:
        raise ValueError("Unexpected base pack version.")
    return {entry["path"]: entry["sha256"] for entry in base["files"]}


def make_update_zip(out: Path, manifest: dict, base: dict[str, str]) -> Path:
    # Compare against the fixed installer, never the previous release: skipped versions work too.
    reused = frozenset("payload/" + e["path"] for e in manifest["files"]
                       if e.get("asset") and base.get(e["path"]) == e["sha256"])
    archive = out.parent / f"GTA-SA-Coop-Update-{manifest['version']}.zip"
    make_zip(out, archive, exclude=reused)
    archive.with_suffix(".zip.sha256").write_text(f"{sha(archive)}  {archive.name}\n", encoding="ascii")
    print(f"Launcher update: {archive} ({len(reused)} files reused from v{BASE_VERSION})")
    return archive


def atomic_copy(src: Path, dst: Path) -> None:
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


def _shared_cache_root() -> Path | None:
    common = mod_registry.find_common_repo_root(ROOT)
    if common and (common / ".modpack-cache").is_dir():
        return common / ".modpack-cache"
    return None


def _verify_dep_dir(dest: Path, lock: dict) -> bool:
    if not dest.is_dir():
        return False
    actual = {r["path"] for r in records(dest)}
    expected = {r["path"] for r in lock["files"]}
    if actual != expected:
        return False
    for item in lock["files"]:
        p = safe_path(dest, item["path"])
        if p.stat().st_size != item["size"] or sha(p) != item["sha256"]:
            return False
    return True


def snapshot(game: Path) -> None:
    """Explicit maintainer operation; never used automatically by a normal build."""
    if LOCK.exists():
        raise ValueError("Lock already exists. Review dependency updates before replacing it.")
    dest = CACHE / "dependencies"
    if dest.exists():
        raise ValueError(f"Snapshot directory already exists: {dest}")
    components = read_json(PACK / "dependencies.json")["components"]
    selected = {}
    for component in components:
        paths = [safe_path(game, p) for p in component.get("files", [])]
        for tree in component.get("trees", []):
            paths.extend(p for p in safe_path(game, tree).rglob("*") if p.is_file())
        for src in paths:
            relative = src.relative_to(game).as_posix()
            if src.name in component.get("exclude", []):
                continue
            if src.suffix.lower() in (".log", ".bak", ".pdb", ".zip") or src.is_symlink():
                raise ValueError(f"Unexpected dependency snapshot file: {relative}")
            if relative in selected:
                raise ValueError(f"Duplicate dependency: {relative}")
            selected[relative] = (src, component["id"])
    for src, _ in selected.values():
        if not src.is_file():
            raise ValueError(f"Missing dependency: {src}")
    for relative, (src, _) in selected.items():
        target = safe_path(dest, relative)
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src, target)
    entries = records(dest)
    for entry in entries:
        entry["component"] = selected[entry["path"]][1]
    archive = CACHE / ARCHIVE
    make_zip(dest, archive)
    write_json(LOCK, {"schemaVersion": 1, "archive": ARCHIVE, "archiveSha256": sha(archive), "files": entries})
    print(f"Pinned {len(entries)} dependency files. Cache: {archive}")


def dependencies(archive: Path | None = None, repository: str | None = None, require_local: bool = False) -> Path:
    lock = read_json(LOCK)
    dest = CACHE / "dependencies"
    if not archive and not dest.exists():
        shared = _shared_cache_root()
        if shared:
            shared_dest = shared / "dependencies"
            if not require_local and _verify_dep_dir(shared_dest, lock):
                return shared_dest
            shared_zip = shared / ARCHIVE
            if shared_zip.is_file() and sha(shared_zip) == lock["archiveSha256"]:
                archive = shared_zip
            elif require_local and _verify_dep_dir(shared_dest, lock):
                shutil.copytree(shared_dest, dest)
                return dest

    if archive or not dest.exists():
        bundle = Path(archive) if archive else CACHE / ARCHIVE
        if not bundle.exists():
            if (
                not repository
                or len(repository.split("/")) != 2
                or any(c not in "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-._/" for c in repository)
            ):
                raise ValueError("Supply --dependencies ZIP or --repository OWNER/REPO (see modpack/README.md).")
            tag = read_json(PACK / "version.json")["dependencyRelease"]
            url = f"https://github.com/{repository}/releases/download/{tag}/{ARCHIVE}"
            bundle.parent.mkdir(parents=True, exist_ok=True)
            temporary = bundle.with_suffix(".download")
            print(f"Downloading pinned dependency bundle: {url}")
            urllib.request.urlretrieve(url, temporary)
            if sha(temporary) != lock["archiveSha256"]:
                temporary.unlink()
                raise ValueError("Dependency archive checksum mismatch.")
            temporary.replace(bundle)
        if sha(bundle) != lock["archiveSha256"]:
            raise ValueError("Dependency archive checksum mismatch.")
        expected = {e["path"] for e in lock["files"]}
        if dest.exists():
            shutil.rmtree(dest)
        with zipfile.ZipFile(bundle) as z:
            if len(z.namelist()) != len(expected) or set(z.namelist()) != expected:
                raise ValueError("Dependency archive has missing, extra or duplicate files.")
            for name in z.namelist():
                target = safe_path(dest, name)
                target.parent.mkdir(parents=True, exist_ok=True)
                with z.open(name) as src, target.open("wb") as out:
                    shutil.copyfileobj(src, out)
    actual = {r["path"] for r in records(dest)}
    if actual != {r["path"] for r in lock["files"]}:
        raise ValueError("Dependency cache contains missing or unexpected files.")
    for item in lock["files"]:
        p = safe_path(dest, item["path"])
        if p.stat().st_size != item["size"] or sha(p) != item["sha256"]:
            raise ValueError(f"Dependency checksum mismatch: {item['path']}")
    return dest


def _collect_component_files(
    registry: dict[str, dict],
    selected_ids: list[str],
    dep_dir: Path | None,
    build_bin_dir: Path,
    identity: dict | None = None,
    include_build_info: bool = True,
) -> dict[str, dict]:
    """Build deterministic mapping {rel_path: {src, bytes, component, preserveExisting}}."""
    selected = set(selected_ids)
    plan: dict[str, dict] = {}

    def add_file(rel: str, component: str, *, src: Path | None = None, content: bytes | None = None, preserve: bool = False):
        rel = validate_game_relpath(rel)
        if rel in plan:
            raise ValueError(f"Overlapping file entry {rel!r} (owned by {plan[rel]['component']} and {component}).")
        if src is not None and not src.is_file():
            raise ValueError(f"Missing source file for {component} -> {rel}: {src}")
        plan[rel] = {
            "src": src,
            "bytes": content,
            "component": component,
            "preserveExisting": bool(preserve),
        }

    # 1. Dependency files from lockfile for enabled dependency components.
    if dep_dir is not None and LOCK.is_file():
        lock = read_json(LOCK)
        for item in lock["files"]:
            comp = item["component"]
            if comp in selected and registry.get(comp, {}).get("kind") == "dependency":
                add_file(item["path"], comp, src=safe_path(dep_dir, item["path"]), preserve=False)

    # 2. Core binaries, assets, licenses, launcher, build info.
    if "core" in selected:
        for name, relative in [
            ("coop.dll", "coop.asi"),
            ("coop-server.exe", "coop/coop-server.exe"),
            ("vorbisFile.dll", "vorbisFile.dll"),
        ]:
            add_file(relative, "core", src=build_bin_dir / name, preserve=False)
        # Steam invites and joins (src/client/shared/lib/steam): Valve's signed Steam Client API, loaded on demand.
        steam_api = ROOT / "package/coop/steam_api.dll"
        if steam_api.is_file():
            add_file("coop/steam_api.dll", "core", src=steam_api, preserve=False)
        for folder in ("packs", "skinpacks", "voices"):
            base = ROOT / "package/coop" / folder
            if base.is_dir():
                for p in sorted(base.rglob("*")):
                    if p.is_file():
                        add_file(p.relative_to(ROOT / "package").as_posix(), "core", src=p, preserve=False)
        for source, target in [
            ("LICENSE", "SA-COOP.txt"),
            ("third_party/enet/LICENSE", "ENet.txt"),
            ("third_party/minhook/LICENSE.txt", "MinHook.txt"),
            ("third_party/fontawesome/LICENSE.txt", "FontAwesome.txt"),
            ("third_party/zerotier/ext/prometheus-cpp-lite-1.0/LICENSE", "prometheus-cpp-lite.txt"),
            ("third_party/zerotier/ext/nlohmann/LICENSE.MIT", "nlohmann-json.txt"),
        ]:
            add_file("coop/licenses/" + target, "core", src=ROOT / source, preserve=False)
        # MPL 2.0: say where the source of the ZeroTier core inside coop.asi and coop-server.exe is.
        zt_mpl = (ROOT / "third_party/zerotier/LICENSE-MPL.txt").read_text(encoding="utf-8")
        add_file("coop/licenses/ZeroTier.txt", "core", content=(
            "coop.asi and coop-server.exe carry the core of ZeroTier One 1.16.2 (c) ZeroTier, Inc., under the Mozilla "
            "Public License 2.0. Its source: third_party/zerotier of https://github.com/C-q9999IxxxxEsc/gta-sa-coop-pack\n\n"
            + zt_mpl).encode("utf-8"), preserve=False)
        if steam_api.is_file():
            add_file("coop/licenses/Steamworks.txt", "core", content=(
                "coop\\steam_api.dll is the Steam Client API of Valve Corporation (Steamworks SDK), as Valve ships and\n"
                "signs it. It is not part of SA:COOP and not under its license. SA:COOP loads it to invite and join\n"
                "friends through Steam (as Valve's test application Spacewar, AppID 480).\n").encode("utf-8"), preserve=False)
        notices_dir = PACK / "notices"
        if notices_dir.is_dir():
            for p in sorted(notices_dir.glob("*")):
                if p.is_file():
                    add_file("coop/licenses/" + p.name, "core", src=p, preserve=False)
        if (PACK / "CREDITS.md").is_file():
            add_file("coop/licenses/MODPACK-CREDITS.md", "core", src=PACK / "CREDITS.md", preserve=False)
        add_file("Play-Modpack.cmd", "core", src=PACK / "launcher/Play-Modpack.cmd", preserve=False)
        if include_build_info and identity is not None:
            raw = (json.dumps(identity, indent=2, ensure_ascii=False) + "\n").encode("utf-8")
            add_file("coop/modpack-build.json", "core", content=raw, preserve=False)

    # 3. Declarative files & configs for every selected mod (core configs, dependency configs, source/files mods).
    claimed_configs: set[Path] = set()
    for mod in registry.values():
        for entry in mod.get("configs", []):
            ref = entry["from"]
            if ref.startswith("repo:"):
                claimed_configs.add((ROOT / ref[5:]).resolve())
            elif mod.get("sourceDir"):
                claimed_configs.add((mod["sourceDir"] / ref).resolve())

    for mod_id in selected_ids:
        mod = registry[mod_id]
        for entry in mod_registry.resolve_mod_files(mod, build_bin_dir, ROOT):
            add_file(
                entry["to"],
                mod_id,
                src=entry["src"],
                preserve=entry["preserveExisting"],
            )

    # 4. Backward compatibility: any unclaimed files in modpack/config/ attach to core.
    if "core" in selected and (PACK / "config").is_dir():
        for p in sorted((PACK / "config").rglob("*")):
            if p.is_file() and p.resolve() not in claimed_configs:
                rel = p.relative_to(PACK / "config").as_posix()
                add_file(rel, "core", src=p, preserve=rel.lower().endswith(".ini"))

    return plan


def _needed_build_targets(registry: dict[str, dict], selected_ids: list[str]) -> list[str]:
    targets = []
    if "core" in selected_ids:
        targets.extend(["client", "server", "loader"])
    for mod_id in selected_ids:
        b = registry[mod_id].get("build")
        if b:
            targets.append(b["target"])
    return targets


def _run_build(targets: list[str], debug: bool = False) -> None:
    cmd = [sys.executable, str(ROOT / "tools/build.py")]
    if debug:
        cmd.append("--debug")
    cmd.extend(targets)
    subprocess.run(cmd, cwd=ROOT, check=True)


def stage_iso_installer(out: Path) -> None:
    # Ship the complete upstream archive, including unshield, OpenSSL and zlib licenses.
    name = 'unshield-1.8.0-windows-x64.zip'
    digest = '0f9ac914281937b7b4073216708d753cc006666bb412edeca919e6bc3991994f'
    cached = CACHE / name
    if not cached.is_file() or sha(cached) != digest:
        CACHE.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=CACHE) as tmp:
            download = Path(tmp) / name
            urllib.request.urlretrieve(f'https://github.com/twogood/unshield/releases/download/1.8.0/{name}', download)
            if sha(download) != digest:
                raise ValueError('Unexpected unshield archive checksum')
            download.replace(cached)
    shutil.copyfile(cached, out / 'unshield.zip')
    shutil.copyfile(PACK / 'launcher/IsoInstaller.ps1', out / 'IsoInstaller.ps1')


def assemble(
    archive: Path | None = None,
    repository: str | None = None,
    allow_dirty: bool = False,
    no_zip: bool = False,
    *,
    local: bool = False,
) -> Path:
    dep = dependencies(archive, repository)
    registry = mod_registry.load_registry(ROOT)
    release_ids = [mid for mid, m in registry.items() if m.get("release", True)]

    _run_build(_needed_build_targets(registry, release_ids), debug=False)
    identity = read_json(ROOT / "build/release/build-info.json")
    if identity["dirty"] and not (allow_dirty or local):
        raise ValueError("Commit changes before release, or use --local for a playable development build.")

    version = identity["version"]
    out = ROOT / "dist" / ("local" if local else f"GTA-SA-Coop-Pack-{version}")
    if local:
        # The launcher owns instance/, local-mods/ and launcher-config.json. Only
        # publish generated files, and finish staging before touching the old pack.
        out.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=out.parent, prefix="pack-") as tmp:
            stage = Path(tmp)
            _stage_pack(stage, registry, release_ids, dep, identity)
            for item in list(stage.iterdir()):
                if item.name not in ("payload", "manifest.json"):
                    item.replace(out / item.name)
            payload = out / "payload"
            previous = stage / "previous"
            if payload.exists():
                payload.rename(previous)
            try:
                (stage / "payload").rename(payload)
                (stage / "manifest.json").replace(out / "manifest.json")
            except OSError:
                if payload.exists():
                    payload.rename(stage / "payload")
                if previous.exists():
                    previous.rename(payload)
                raise
        # A local worktree should not offer to replace itself with a published update.
        config = out / "launcher-config.json"
        if not config.exists():
            write_json(config, {"schemaVersion": 2, "checkUpdates": False, "autoInstall": False})
        print(f"Local build: {identity['buildId']}\nLaunch: {out / 'Play-Coop.cmd'}")
        return out

    if out.exists():
        shutil.rmtree(out)
    manifest = _stage_pack(out, registry, release_ids, dep, identity)
    if not no_zip:
        make_update_zip(out, manifest, pinned_base_hashes())
        seed = ROOT / "dist" / ARCHIVE
        make_zip(dep, seed)
        if sha(seed) != read_json(LOCK)["archiveSha256"]:
            raise ValueError("Dependency archive did not reproduce its pinned checksum.")
    else:
        print(f"Staged release folder (no ZIP): {out}")
    print(f"Build: {identity['buildId']}\nComponents: {len(manifest['components'])}\nPayload files: {len(manifest['files'])}")
    return out


def _stage_pack(out: Path, registry: dict, release_ids: list[str], dep: Path, identity: dict) -> dict:
    payload = out / "payload"
    payload.mkdir(parents=True, exist_ok=True)

    binaries = ROOT / "build/release/bin"
    plan = _collect_component_files(registry, release_ids, dep, binaries, identity=identity, include_build_info=True)

    for rel, info in sorted(plan.items()):
        target = safe_path(payload, rel)
        target.parent.mkdir(parents=True, exist_ok=True)
        if info["bytes"] is not None:
            target.write_bytes(info["bytes"])
        else:
            shutil.copyfile(info["src"], target)

    entries = records(payload)
    for entry in entries:
        meta = plan[entry["path"]]
        entry["component"] = meta["component"]
        entry["preserveExisting"] = meta["preserveExisting"]
        if entry["component"] in ASSET_COMPONENTS or entry["path"].startswith(("coop/voices/", "coop/skinpacks/", "coop/packs/")):
            entry["asset"] = True

    manifest = {
        "schemaVersion": 2,
        "name": "GTA SA Co-op Pack",
        "baseVersion": BASE_VERSION,
        "assetComponents": ASSET_COMPONENTS,
        **identity,
        "executableSha256": GAME_SHA256,
        "originalVorbisSha256": VORBIS_SHA256,
        "components": mod_registry.manifest_components(registry, release_only=True),
        "files": entries,
    }
    write_json(out / "manifest.json", manifest)
    for name in ("Play-Coop.cmd", "Launcher.ps1", "Updater.ps1", "Instance.ps1", "Reset-Instance.cmd"):
        shutil.copyfile(PACK / "launcher" / name, out / name)
    stage_iso_installer(out)
    shutil.copyfile(PACK / "PLAYER-README.md", out / "START-HERE.md")
    shutil.copyfile(LOCK, out / LOCK.name)
    shutil.copyfile(PACK / "dependencies.json", out / "dependencies.json")

    return manifest


# ---------------------------------------------------------------------------
# Fast Repo-to-Game Sync (Option 1)
# ---------------------------------------------------------------------------

def _load_dev_config() -> dict:
    if not DEV_CONFIG.is_file():
        return {}
    try:
        return read_json(DEV_CONFIG)
    except (OSError, json.JSONDecodeError):
        return {}


def _save_dev_config(cfg: dict) -> None:
    write_json(DEV_CONFIG, cfg)


def _resolve_game_dir(cli_game: Path | None) -> Path:
    if cli_game:
        game = cli_game.expanduser().resolve()
    else:
        saved = _load_dev_config().get("gameDir")
        if not saved:
            raise ValueError(
                'No GTA San Andreas folder configured. Pass --game "C:\\path\\to\\GTA San Andreas" '
                "(saved in .modpack-dev.json)."
            )
        game = Path(saved).resolve()
    if not game.is_dir():
        raise ValueError(f"Game directory does not exist: {game}")
    if not (game / "gta_sa.exe").is_file():
        raise ValueError(f"gta_sa.exe not found in: {game}")
    return game


def _is_game_running() -> bool:
    if os.name != "nt":
        return False
    # Use Toolhelp32 directly in-process (sub-millisecond, no WMI/tasklist hang risk).
    import ctypes
    from ctypes import wintypes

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
        targets = {"gta_sa.exe", "coop-server.exe"}
        while True:
            if entry.szExeFile.lower() in targets:
                return True
            if not kernel32.Process32NextW(snap, ctypes.byref(entry)):
                return False
    finally:
        kernel32.CloseHandle(snap)


def _stop_game(timeout_sec: float = 6.0) -> bool:
    if not _is_game_running():
        return True
    for proc in ("gta_sa.exe", "coop-server.exe"):
        try:
            subprocess.run(["taskkill", "/IM", proc], capture_output=True, text=True, timeout=5)
        except subprocess.TimeoutExpired:
            pass
    deadline = time.monotonic() + timeout_sec
    while time.monotonic() < deadline:
        if not _is_game_running():
            return True
        time.sleep(0.2)
    for proc in ("gta_sa.exe", "coop-server.exe"):
        try:
            subprocess.run(["taskkill", "/F", "/IM", proc], capture_output=True, text=True, timeout=5)
        except subprocess.TimeoutExpired:
            pass
    deadline = time.monotonic() + 3.0
    while time.monotonic() < deadline:
        if not _is_game_running():
            return True
        time.sleep(0.2)
    return not _is_game_running()


def _launch_game(game: Path) -> None:
    launcher = game / "Play-Modpack.cmd"
    if launcher.is_file():
        subprocess.Popen(["cmd", "/c", str(launcher)], cwd=str(game))
    else:
        subprocess.Popen([str(game / "gta_sa.exe")], cwd=str(game))


def _load_existing_managed_files(game: Path) -> tuple[dict[str, dict], str | None]:
    """Load previously managed files from dev-sync.json or active Setup.cmd receipt."""
    state_dir = game / ".gta-sa-coop-pack"
    dev_receipt = state_dir / "dev-sync.json"
    if dev_receipt.is_file():
        data = read_json(dev_receipt)
        return dict(data.get("managedFiles", {})), "dev-sync"
    active = state_dir / "active.json"
    if active.is_file():
        act = read_json(active)
        tx = act.get("transaction")
        if tx:
            receipt_path = state_dir / "transactions" / tx / "receipt.json"
            if receipt_path.is_file():
                rec = read_json(receipt_path)
                managed = {}
                for entry in rec.get("entries", []):
                    p = entry["path"]
                    if p == "vorbisHooked.dll":
                        continue
                    managed[p] = {
                        "component": entry.get("component", "core"),
                        "sha256": entry.get("installedHash", ""),
                        "preserveExisting": bool(entry.get("preserveExisting", False)),
                    }
                return managed, "installer"
    return {}, None


def _parse_csv(values: list[str] | None) -> list[str] | None:
    if values is None:
        return None
    out: list[str] = []
    for item in values:
        for part in item.split(","):
            part = part.strip()
            if part:
                out.append(part)
    return out


def sync_game(
    game: Path,
    *,
    profile: str | None = None,
    mods: list[str] | None = None,
    enable: list[str] | None = None,
    disable: list[str] | None = None,
    debug: bool = False,
    no_build: bool = False,
    reset_ini: bool = False,
    dry_run: bool = False,
    restart: bool = False,
    launch: bool = False,
    archive: Path | None = None,
    repository: str | None = None,
) -> dict:
    registry = mod_registry.load_registry(ROOT)
    dev_cfg = _load_dev_config()

    # When neither --profile nor --mods is given, start from last synced selection so
    # incremental --enable / --disable toggles compose naturally.
    base_mods = None
    if profile is None and mods is None:
        saved_mods = dev_cfg.get("selectedMods")
        if saved_mods:
            valid_saved = [m for m in saved_mods if m in registry]
            if valid_saved:
                base_mods = valid_saved

    selected_ids, auto_enabled, auto_disabled = mod_registry.resolve_selection(
        registry,
        profile=profile,
        base_mods=base_mods,
        mods=mods,
        enable=enable,
        disable=disable,
        include_non_release=True,
    )

    if auto_enabled:
        print(f"Auto-enabled required dependencies: {', '.join(auto_enabled)}")
    if auto_disabled:
        print(f"Auto-disabled dependent mods: {', '.join(auto_disabled)}")

    if not dry_run:
        if _is_game_running():
            if not restart:
                raise ValueError("Close gta_sa.exe / coop-server.exe before syncing (or pass --restart).")
            if not _stop_game():
                raise ValueError("Could not stop running gta_sa.exe / coop-server.exe.")

    # Only require dependency cache if any enabled mod is a dependency mod.
    needs_deps = any(registry[mid]["kind"] == "dependency" for mid in selected_ids)
    dep_dir = dependencies(archive, repository) if needs_deps else None

    mode = "debug" if debug else "release"
    if not no_build:
        targets = _needed_build_targets(registry, selected_ids)
        if targets:
            _run_build(targets, debug=debug)

    build_bin_dir = ROOT / "build" / mode / "bin"
    build_info_path = ROOT / "build" / mode / "build-info.json"
    identity = read_json(build_info_path) if build_info_path.is_file() else {
        "version": read_json(PACK / "version.json")["version"],
        "buildId": "dev-local",
    }

    desired = _collect_component_files(
        registry, selected_ids, dep_dir, build_bin_dir, identity=identity, include_build_info=True
    )

    # Compute SHA-256 of each desired file so we only write files that actually changed.
    desired_hashes: dict[str, str] = {}
    for rel, info in desired.items():
        if info["bytes"] is not None:
            desired_hashes[rel] = hashlib.sha256(info["bytes"]).hexdigest()
        else:
            desired_hashes[rel] = sha(info["src"])

    prev_managed, prev_source = _load_existing_managed_files(game)

    to_add: list[str] = []
    to_update: list[str] = []
    to_preserve: list[str] = []
    to_skip: list[str] = []
    to_remove: list[str] = sorted(p for p in prev_managed if p not in desired)

    for rel in sorted(desired):
        target = safe_path(game, rel)
        info = desired[rel]
        if target.is_file():
            if info["preserveExisting"] and not reset_ini:
                to_preserve.append(rel)
                continue
            if sha(target) == desired_hashes[rel]:
                to_skip.append(rel)
            else:
                to_update.append(rel)
        else:
            to_add.append(rel)

    summary = {
        "game": str(game),
        "selectedMods": selected_ids,
        "added": to_add,
        "updated": to_update,
        "removed": to_remove,
        "preserved": to_preserve,
        "unchanged": len(to_skip),
    }

    if dry_run:
        print(f"[DRY RUN] Game: {game}")
        print(f"Selected mods ({len(selected_ids)}): {', '.join(selected_ids)}")
        print(f"  + Add:       {len(to_add)}")
        print(f"  ~ Update:    {len(to_update)}")
        print(f"  - Remove:    {len(to_remove)}")
        print(f"  = Unchanged: {len(to_skip)} (preserved INIs: {len(to_preserve)})")
        for p in to_add[:15]:
            print(f"    + {p}")
        for p in to_update[:15]:
            print(f"    ~ {p}")
        for p in to_remove[:15]:
            print(f"    - {p}")
        return summary

    # Safely preserve original vorbisFile.dll as vorbisHooked.dll on first install.
    # Our vorbisFile.dll loader forwards all audio calls to vorbisHooked.dll; never leave it missing.
    vorbis = safe_path(game, "vorbisFile.dll")
    hooked = safe_path(game, "vorbisHooked.dll")
    if "vorbisFile.dll" in desired and not hooked.is_file():
        if vorbis.is_file() and sha(vorbis) == VORBIS_SHA256:
            atomic_copy(vorbis, hooked)
            print("Backed up original vorbisFile.dll -> vorbisHooked.dll")
        else:
            raise ValueError(
                f"Missing stock vorbisHooked.dll in {game}: vorbisFile.dll is missing or already modified "
                f"(expected stock SHA-256 {VORBIS_SHA256[:12]}...). Copy the original 64 KB vorbisFile.dll "
                f"as vorbisHooked.dll or bootstrap a fresh instance with 'python tools/modpack.py create-instance'."
            )

    # Remove files belonging to disabled mods (saving user-modified preserveExisting files).
    modified_backup_root = game / ".gta-sa-coop-pack" / "dev-sync-modified"
    for rel in to_remove:
        target = safe_path(game, rel)
        if target.is_file():
            prev_info = prev_managed.get(rel, {})
            prev_hash = prev_info.get("sha256", "")
            if prev_info.get("preserveExisting") and prev_hash and sha(target) != prev_hash:
                backup = safe_path(modified_backup_root, rel)
                backup.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(target, backup)
            target.unlink()

    # Copy added and updated files.
    for rel in to_add + to_update:
        target = safe_path(game, rel)
        info = desired[rel]
        if info["bytes"] is not None:
            target.parent.mkdir(parents=True, exist_ok=True)
            tmp = target.with_name(f"{target.name}.tmp.{os.getpid()}")
            try:
                tmp.write_bytes(info["bytes"])
                os.replace(tmp, target)
            finally:
                if tmp.exists():
                    tmp.unlink()
        else:
            atomic_copy(info["src"], target)

    # Record dev-sync receipt inside game folder and save local preferences.
    managed_out = {}
    for rel, info in sorted(desired.items()):
        managed_out[rel] = {
            "component": info["component"],
            "sha256": desired_hashes[rel],
            "preserveExisting": info["preserveExisting"],
        }
    dev_receipt = {
        "schemaVersion": 1,
        "gamePath": str(game),
        "buildId": identity.get("buildId", "dev"),
        "mode": mode,
        "selectedMods": selected_ids,
        "previousSource": prev_source,
        "managedFiles": managed_out,
    }
    write_json(game / ".gta-sa-coop-pack" / "dev-sync.json", dev_receipt)

    dev_cfg["gameDir"] = str(game)
    dev_cfg["selectedMods"] = selected_ids
    _save_dev_config(dev_cfg)

    print(f"Synced {len(selected_ids)} mod(s) to {game}")
    print(f"  Mods: {', '.join(selected_ids)}")
    print(
        f"  Files: +{len(to_add)} added, ~{len(to_update)} updated, "
        f"-{len(to_remove)} removed, ={len(to_skip)} unchanged, {len(to_preserve)} INI preserved"
    )

    if restart or launch:
        _launch_game(game)
        print("Launched GTA San Andreas.")
    return summary


BASE_ASSET_DIRS = ("anim", "audio", "data", "models", "movies", "text")
BASE_ROOT_FILES = ("gta_sa.exe", "stream.ini", "eax.dll", "ogg.dll", "vorbis.dll")


def find_stock_vorbis(base_game: Path) -> Path:
    """Locate the stock 64 KB GTA SA vorbis audio DLL in either vorbisFile.dll or vorbisHooked.dll."""
    for name in ("vorbisFile.dll", "vorbisHooked.dll"):
        candidate = safe_path(base_game, name)
        if candidate.is_file() and sha(candidate) == VORBIS_SHA256:
            return candidate
    raise ValueError(
        f"Could not find stock GTA SA vorbisFile.dll (SHA-256 {VORBIS_SHA256[:12]}...) in {base_game} "
        "(checked vorbisFile.dll and vorbisHooked.dll)."
    )


def _link_asset_dir(src: Path, dst: Path) -> None:
    if dst.exists() or dst.is_symlink():
        if dst.resolve() == src.resolve():
            return
        raise ValueError(f"Asset directory already exists with a different target: {dst}")
    if os.name == "nt":
        import _winapi
        _winapi.CreateJunction(str(src), str(dst))
    else:
        os.symlink(src, dst, target_is_directory=True)


def create_instance(
    base_game: Path,
    out_dir: Path,
    *,
    profile: str | None = None,
    mods: list[str] | None = None,
    enable: list[str] | None = None,
    disable: list[str] | None = None,
    debug: bool = False,
    no_build: bool = False,
    reset_ini: bool = False,
    launch: bool = False,
    archive: Path | None = None,
    repository: str | None = None,
) -> dict:
    """Create or refresh an isolated runnable managed instance from a base GTA SA 1.0 US folder."""
    base = base_game.resolve()
    out = out_dir.resolve()
    if out == base or out.is_relative_to(base):
        raise ValueError(f"Instance output directory must be outside the base GTA installation: {out}")

    exe = safe_path(base, "gta_sa.exe")
    if not exe.is_file() or sha(exe) != GAME_SHA256:
        raise ValueError(f"Expected classic GTA SA 1.0 US gta_sa.exe in {base}")
    for d in BASE_ASSET_DIRS:
        if not safe_path(base, d).is_dir():
            raise ValueError(f"Missing base GTA asset directory: {base / d}")
    for f in BASE_ROOT_FILES:
        if not safe_path(base, f).is_file():
            raise ValueError(f"Missing base GTA root file: {base / f}")
    stock_vorbis = find_stock_vorbis(base)

    out.mkdir(parents=True, exist_ok=True)
    for d in BASE_ASSET_DIRS:
        _link_asset_dir(base / d, out / d)
    for f in BASE_ROOT_FILES:
        src = safe_path(base, f)
        dst = safe_path(out, f)
        if not dst.is_file() or sha(dst) != sha(src):
            atomic_copy(src, dst)
    hooked = safe_path(out, "vorbisHooked.dll")
    if not hooked.is_file() or sha(hooked) != VORBIS_SHA256:
        atomic_copy(stock_vorbis, hooked)

    summary = sync_game(
        out,
        profile=profile,
        mods=mods,
        enable=enable,
        disable=disable,
        debug=debug,
        no_build=no_build,
        reset_ini=reset_ini,
        launch=launch,
        archive=archive,
        repository=repository,
    )
    write_json(
        out / "instance.json",
        {
            "schemaVersion": 2,
            "baseGame": str(base),
            "packName": "GTA SA Co-op Pack (dev instance)",
            "selectedComponents": summary["selectedMods"],
            "junctions": list(BASE_ASSET_DIRS),
        },
    )
    return summary


# ---------------------------------------------------------------------------
# Mod Scaffolding & Third-Party Mod Import (Option 1)
# ---------------------------------------------------------------------------

STARTER_CPP = """// {name} ({mod_id})
// Auto-discovered by tools/build.py and tools/modpack.py via mod.json.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {{
        DisableThreadLibraryCalls(module);
        // TODO: initialize {name}
    }}
    return TRUE;
}}
"""

STARTER_HOT_RELOAD_CPP = """// {name} ({mod_id})
// Auto-discovered by tools/build.py, tools/modpack.py, and tools/dev.py via mod.json.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>

#include "hot_reload_api.h"

namespace {{

bool g_hosted = false;

void OnInit() {{
    // TODO: initialize {name}
}}

void OnTick() {{
    // TODO: per-frame logic (Idle -> CGame::Process)
}}

void OnRenderHud() {{
    // TODO: 2D HUD rendering (Idle -> DebugDisplayTextBuffer)
}}

void OnShutdown() {{
    // TODO: clean up before hot-reload unload
}}

}}  // namespace

extern "C" {{

__declspec(dllexport) uint32_t __cdecl HotReloadGetApiVersion() {{
    return hotreload::kApiVersion;
}}

__declspec(dllexport) bool __cdecl HotReloadInit(const hotreload::HotReloadContext* ctx) {{
    if (!ctx || ctx->apiVersion != hotreload::kApiVersion) return false;
    g_hosted = true;
    OnInit();
    if (ctx->logFn) ctx->logFn("{pascal}", "Initialized via DevHotReload");
    return true;
}}

__declspec(dllexport) void __cdecl HotReloadOnConfigChanged(const hotreload::HotReloadContext* ctx) {{
    if (ctx && ctx->logFn) ctx->logFn("{pascal}", "Config changed");
}}

__declspec(dllexport) void __cdecl HotReloadTick() {{
    if (g_hosted) OnTick();
}}

__declspec(dllexport) void __cdecl HotReloadRenderHud() {{
    if (g_hosted) OnRenderHud();
}}

__declspec(dllexport) void __cdecl HotReloadShutdown() {{
    if (g_hosted) {{
        OnShutdown();
        g_hosted = false;
    }}
}}

}}  // extern "C"

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {{
        DisableThreadLibraryCalls(module);
        if (!hotreload::IsBeingLoadedByHost() && !hotreload::IsDeferredToHost(module)) {{
            // Standalone release mode (loaded directly by vorbisFile.dll).
            OnInit();
        }}
    }}
    return TRUE;
}}
"""

STARTER_INI = """; {name} configuration
[General]
Enabled=1
"""


def scaffold_new_mod(
    mod_id: str,
    *,
    name: str | None = None,
    description: str = "",
    kind: str = "source",
    category: str = "gameplay",
    dest: str | None = None,
    with_ini: bool = False,
    hot_reload: bool = False,
    disabled_by_default: bool = False,
    depends_on: list[str] | None = None,
) -> Path:
    registry = mod_registry.load_registry(ROOT)
    mod_registry._validate_mod_id(mod_id, "CLI")
    if mod_id in registry:
        raise ValueError(f"Mod {mod_id!r} already exists.")
    deps = list(depends_on or [])
    for d in deps:
        if d not in registry:
            raise ValueError(f"Unknown dependency {d!r}. Available: {', '.join(registry.keys())}")

    display_name = name or mod_id.replace("-", " ").replace("_", " ").title()
    pascal = "".join(part.capitalize() for part in mod_id.replace("_", "-").split("-") if part)
    target_name = mod_id.replace("-", "_")
    mod_dir = PACK / "mods" / mod_id
    if mod_dir.exists():
        raise ValueError(f"Directory already exists: {mod_dir}")
    mod_dir.mkdir(parents=True, exist_ok=True)

    manifest: dict = {
        "schemaVersion": 1,
        "id": mod_id,
        "name": display_name,
        "description": description or f"Custom mod: {display_name}.",
        "category": category,
        "required": False,
        "defaultEnabled": not disabled_by_default,
        "dependsOn": deps,
        "release": True,
    }

    if kind == "source":
        asi_name = f"{pascal}.asi"
        install_dir = (dest or "scripts").strip("/")
        install_to = mod_registry.safe_rel_posix(f"{install_dir}/{asi_name}" if install_dir != "." else asi_name)
        includes = ["."]
        if hot_reload:
            includes.append("repo:modpack/hot-reload")
        manifest["build"] = {
            "target": target_name,
            "kind": "dll",
            "out": asi_name,
            "sources": ["*.cpp"],
            "includes": includes,
            "defines": [],
            "cflags": ["-Werror"],
            "libs": ["-lkernel32", "-luser32"],
            "hotReload": bool(hot_reload),
        }
        manifest["install"] = [{"from": f"build:{asi_name}", "to": install_to}]
        template = STARTER_HOT_RELOAD_CPP if hot_reload else STARTER_CPP
        (mod_dir / f"{target_name}.cpp").write_text(
            template.format(name=display_name, mod_id=mod_id, pascal=pascal), encoding="utf-8"
        )
        if with_ini:
            ini_name = f"{pascal}.ini"
            ini_to = mod_registry.safe_rel_posix(f"{install_dir}/{ini_name}" if install_dir != "." else ini_name)
            (mod_dir / ini_name).write_text(STARTER_INI.format(name=display_name), encoding="utf-8")
            manifest["configs"] = [{"from": ini_name, "to": ini_to, "preserveExisting": True}]
    elif kind == "files":
        dest_rel = mod_registry.safe_rel_posix(dest or f"modloader/{display_name}")
        if dest_rel.startswith("modloader/") and "modloader" in registry and "modloader" not in deps:
            deps.append("modloader")
            manifest["dependsOn"] = deps
        files_dir = mod_dir / "files"
        files_dir.mkdir(parents=True, exist_ok=True)
        (files_dir / "README.txt").write_text(
            f"Place files for {display_name} here. They will be installed under {dest_rel}/.\n",
            encoding="utf-8",
        )
        manifest["files"] = [{"from": "files", "to": dest_rel}]
    else:
        raise ValueError(f"Unsupported mod kind: {kind}")

    write_json(mod_dir / "mod.json", manifest)
    print(f"Created {kind} mod '{mod_id}' at {mod_dir.relative_to(ROOT).as_posix()}")
    print("Next steps:")
    print(f"  1. Edit files under {mod_dir.relative_to(ROOT).as_posix()}/")
    print(f"  2. Sync to your game: python tools/modpack.py sync --enable {mod_id}")
    if kind == "source" and hot_reload:
        print(f"  3. Live hot-reload:   python tools/dev.py watch --target {target_name}")
    return mod_dir


def _collect_import_files(source: Path, dest_prefix: str | None, display_name: str) -> tuple[list[tuple[Path, str]], tempfile.TemporaryDirectory | None]:
    """Collect (src_file, game_rel_posix) pairs from a file, directory, or .zip archive."""
    tmp_ctx: tempfile.TemporaryDirectory | None = None
    work_root = source

    if source.is_file() and source.suffix.lower() == ".zip":
        tmp_ctx = tempfile.TemporaryDirectory(prefix="mod-import-")
        work_root = Path(tmp_ctx.name)
        with zipfile.ZipFile(source) as z:
            for member in z.infolist():
                if member.is_dir():
                    continue
                rel = mod_registry.safe_rel_posix(member.filename.replace("\\", "/"))
                target = safe_path(work_root, rel)
                target.parent.mkdir(parents=True, exist_ok=True)
                with z.open(member) as src_s, target.open("wb") as dst_s:
                    shutil.copyfileobj(src_s, dst_s)
        # Unwrap single top-level wrapper folder if it isn't already scripts/ or modloader/.
        entries = list(work_root.iterdir())
        if len(entries) == 1 and entries[0].is_dir() and entries[0].name.lower() not in ("scripts", "modloader", "cleo"):
            work_root = entries[0]

    if work_root.is_file():
        prefix = dest_prefix
        if not prefix:
            prefix = "scripts" if work_root.suffix.lower() in (".asi", ".ini", ".dll") else f"modloader/{display_name}"
        rel = work_root.name if prefix == "." else f"{prefix.strip('/')}/{work_root.name}"
        return [(work_root, validate_game_relpath(rel))], tmp_ctx

    if not work_root.is_dir():
        raise ValueError(f"Source path does not exist: {source}")

    # Auto-detect destination if not specified.
    top_names = {p.name.lower() for p in work_root.iterdir()}
    prefix = dest_prefix
    if prefix is None:
        if top_names & {"scripts", "modloader", "cleo"}:
            prefix = "."
        else:
            prefix = f"modloader/{display_name}"

    collected: list[tuple[Path, str]] = []
    for p in sorted(work_root.rglob("*")):
        if not p.is_file() or p.is_symlink():
            continue
        if p.name.lower() in JUNK_NAMES or p.suffix.lower() in JUNK_SUFFIXES:
            continue
        sub = p.relative_to(work_root).as_posix()
        rel = sub if prefix == "." else f"{prefix.strip('/')}/{sub}"
        collected.append((p, validate_game_relpath(rel)))
    if not collected:
        raise ValueError(f"No importable files found in {source}")
    return collected, tmp_ctx


def add_dependency_mod(
    source: Path,
    *,
    mod_id: str,
    name: str | None = None,
    description: str = "",
    category: str = "mods",
    dest: str | None = None,
    depends_on: list[str] | None = None,
    author: str = "",
    version: str = "local",
    upstream: str = "",
    disabled_by_default: bool = False,
) -> dict:
    """Import a third-party mod (file, folder, or .zip) into dependencies.json, lockfile, and local cache."""
    registry = mod_registry.load_registry(ROOT)
    mod_registry._validate_mod_id(mod_id, "CLI")
    if mod_id in registry:
        raise ValueError(f"Mod {mod_id!r} already exists.")

    dep_dir = dependencies(require_local=True)
    lock = read_json(LOCK)
    deps_json_path = PACK / "dependencies.json"
    deps_doc = read_json(deps_json_path)

    display_name = name or mod_id.replace("-", " ").replace("_", " ").title()
    collected, tmp_ctx = _collect_import_files(source.resolve(), dest, display_name)
    try:
        existing_paths = {item["path"].lower(): item["component"] for item in lock["files"]}
        for _, rel in collected:
            if rel.lower() in existing_paths:
                raise ValueError(
                    f"File collision: {rel!r} is already owned by component {existing_paths[rel.lower()]!r}."
                )

        # Auto-add modloader dependency if installing into modloader/.
        dep_ids = list(depends_on or [])
        if any(rel.lower().startswith("modloader/") for _, rel in collected):
            if "modloader" in registry and "modloader" not in dep_ids:
                dep_ids.append("modloader")
        for d in dep_ids:
            if d not in registry:
                raise ValueError(f"Unknown dependency {d!r}. Available: {', '.join(registry.keys())}")

        # Copy files into local dependency cache.
        for src_file, rel in collected:
            target = safe_path(dep_dir, rel)
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(src_file, target)

        component_entry = {
            "id": mod_id,
            "name": display_name,
            "description": description or f"Third-party mod: {display_name}.",
            "category": category,
            "required": False,
            "defaultEnabled": not disabled_by_default,
            "dependsOn": dep_ids,
            "version": version,
            "author": author or "Unknown",
            "files": [rel for _, rel in collected],
        }
        if upstream:
            component_entry["upstream"] = upstream

        deps_doc["components"].append(component_entry)
        write_json(deps_json_path, deps_doc)

        # Rebuild lockfile + pinned dependency archive deterministically.
        owner_map = {item["path"]: item["component"] for item in lock["files"]}
        for _, rel in collected:
            owner_map[rel] = mod_id
        entries = records(dep_dir)
        for entry in entries:
            entry["component"] = owner_map[entry["path"]]
        archive_path = CACHE / ARCHIVE
        make_zip(dep_dir, archive_path)
        write_json(
            LOCK,
            {"schemaVersion": 1, "archive": ARCHIVE, "archiveSha256": sha(archive_path), "files": entries},
        )
    finally:
        if tmp_ctx is not None:
            tmp_ctx.cleanup()

    print(f"Added third-party mod '{mod_id}' ({len(collected)} file(s)).")
    print(f"Updated {deps_json_path.relative_to(ROOT).as_posix()}, {LOCK.relative_to(ROOT).as_posix()}, and {ARCHIVE}.")
    return component_entry


def remove_mod(mod_id: str) -> None:
    registry = mod_registry.load_registry(ROOT)
    if mod_id not in registry:
        raise ValueError(f"Unknown mod: {mod_id}")
    mod = registry[mod_id]
    if mod["required"] or mod["kind"] == "core":
        raise ValueError(f"Cannot remove required mod: {mod_id}")

    dependents = [mid for mid, m in registry.items() if mod_id in m["dependsOn"]]
    if dependents:
        raise ValueError(f"Cannot remove {mod_id!r}: required by {', '.join(dependents)}.")

    if mod["kind"] == "dependency":
        dep_dir = dependencies(require_local=True)
        lock = read_json(LOCK)
        deps_json_path = PACK / "dependencies.json"
        deps_doc = read_json(deps_json_path)

        removed_paths = [item["path"] for item in lock["files"] if item["component"] == mod_id]
        for rel in removed_paths:
            p = safe_path(dep_dir, rel)
            if p.is_file():
                p.unlink()
            # Prune empty parent directories inside dep_dir.
            parent = p.parent
            while parent != dep_dir and parent.is_dir():
                try:
                    parent.rmdir()
                except OSError:
                    break
                parent = parent.parent

        deps_doc["components"] = [c for c in deps_doc["components"] if c["id"] != mod_id]
        write_json(deps_json_path, deps_doc)

        owner_map = {item["path"]: item["component"] for item in lock["files"] if item["component"] != mod_id}
        entries = records(dep_dir)
        for entry in entries:
            entry["component"] = owner_map[entry["path"]]
        archive_path = CACHE / ARCHIVE
        make_zip(dep_dir, archive_path)
        write_json(
            LOCK,
            {"schemaVersion": 1, "archive": ARCHIVE, "archiveSha256": sha(archive_path), "files": entries},
        )
        print(f"Removed third-party mod '{mod_id}' ({len(removed_paths)} file(s)).")
    else:
        mod_dir: Path = mod["sourceDir"]
        shutil.rmtree(mod_dir)
        print(f"Removed repo mod '{mod_id}' ({mod_dir.relative_to(ROOT).as_posix()}).")


def print_mods(as_json: bool = False) -> None:
    registry = mod_registry.load_registry(ROOT)
    if as_json:
        payload = {
            "mods": [
                {
                    "id": m["id"],
                    "name": m["name"],
                    "kind": m["kind"],
                    "category": m["category"],
                    "required": m["required"],
                    "defaultEnabled": m["defaultEnabled"],
                    "dependsOn": m["dependsOn"],
                    "description": m["description"],
                }
                for m in registry.values()
            ],
            "profiles": mod_registry.PROFILES,
        }
        print(json.dumps(payload, indent=2))
        return

    print(f"{'ID':<18} {'KIND':<11} {'DEF':<4} {'REQ':<4} {'DEPENDS ON':<28} DESCRIPTION")
    print("-" * 100)
    for m in registry.values():
        deps = ",".join(m["dependsOn"]) if m["dependsOn"] else "-"
        print(
            f"{m['id']:<18} {m['kind']:<11} {'yes' if m['defaultEnabled'] else 'no':<4} "
            f"{'yes' if m['required'] else 'no':<4} {deps:<28} {m['description']}"
        )
    print("\nProfiles:")
    for pid, pinfo in mod_registry.PROFILES.items():
        print(f"  {pid:<10} {pinfo['description']}")


def print_status(cli_game: Path | None) -> None:
    dev_cfg = _load_dev_config()
    game = _resolve_game_dir(cli_game)
    registry = mod_registry.load_registry(ROOT)
    managed, source = _load_existing_managed_files(game)
    dev_receipt_path = game / ".gta-sa-coop-pack" / "dev-sync.json"
    active_mods = None
    build_id = None
    if dev_receipt_path.is_file():
        rec = read_json(dev_receipt_path)
        active_mods = rec.get("selectedMods")
        build_id = rec.get("buildId")
    print(f"Game folder:   {game}")
    print(f"Game running:  {'YES' if _is_game_running() else 'no'}")
    print(f"State source:  {source or 'not synced'}")
    if build_id:
        print(f"Synced build:  {build_id}")
    if active_mods is not None:
        disabled = [mid for mid in registry if mid not in active_mods]
        print(f"Enabled mods:  {', '.join(active_mods)}")
        print(f"Disabled mods: {', '.join(disabled) if disabled else '(none)'}")
    elif dev_cfg.get("selectedMods"):
        print(f"Saved preset:  {', '.join(dev_cfg['selectedMods'])}")
    print(f"Managed files: {len(managed)}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    snap = sub.add_parser("snapshot", help="maintainer: create the initial dependency lock from an audited setup")
    snap.add_argument("--game", type=Path, required=True)

    build = sub.add_parser("build", help="verify dependencies, compile all source, assemble the release")
    build.add_argument("--dependencies", type=Path)
    build.add_argument("--repository", help="GitHub OWNER/REPO hosting the pinned dependency release")
    build.add_argument("--allow-dirty", action="store_true")
    build.add_argument("--local", action="store_true",
                       help="build the full launcher in dist/local, keeping local settings (allows changes, no ZIP)")
    build.add_argument("--no-zip", action="store_true", help="stage release folder without building ZIP archives")

    sub.add_parser("verify", help="verify the local dependency cache")

    p_mods = sub.add_parser("mods", help="list all registered mods and profiles")
    p_mods.add_argument("--json", action="store_true", help="output machine-readable JSON")

    p_status = sub.add_parser("status", help="show configured game folder and synced mod status")
    p_status.add_argument("--game", type=Path)

    p_sync = sub.add_parser("sync", help="fast incremental build & sync of chosen mods to a local GTA folder")
    p_sync.add_argument("--game", type=Path, help="path to GTA San Andreas folder (remembered in .modpack-dev.json)")
    p_sync.add_argument("--profile", choices=list(mod_registry.PROFILES.keys()), help="named mod profile")
    p_sync.add_argument("--mods", action="append", help="comma-separated mod IDs to install (core always included)")
    p_sync.add_argument("--enable", action="append", help="comma-separated mod IDs to enable")
    p_sync.add_argument("--disable", action="append", help="comma-separated mod IDs to disable")
    p_sync.add_argument("--debug", action="store_true", help="compile with -O0 debug flags")
    p_sync.add_argument("--no-build", action="store_true", help="skip compiling C++ targets")
    p_sync.add_argument("--reset-ini", action="store_true", help="overwrite user-owned INI files with repo defaults")
    p_sync.add_argument("--dry-run", action="store_true", help="show planned file operations without writing")
    p_sync.add_argument("--restart", action="store_true", help="close GTA SA before syncing and relaunch after")
    p_sync.add_argument("--launch", action="store_true", help="launch GTA SA after syncing")
    p_sync.add_argument("--dependencies", type=Path)
    p_sync.add_argument("--repository")

    p_inst = sub.add_parser("create-instance", help="create or refresh an isolated runnable test instance from a base GTA 1.0 US folder")
    p_inst.add_argument("--base", type=Path, required=True, help="path to base GTA San Andreas 1.0 US installation")
    p_inst.add_argument("--out", type=Path, required=True, help="target instance directory (e.g. dist/my-feature/instance)")
    p_inst.add_argument("--profile", choices=list(mod_registry.PROFILES.keys()), help="named mod profile")
    p_inst.add_argument("--mods", action="append", help="comma-separated mod IDs to install (core always included)")
    p_inst.add_argument("--enable", action="append", help="comma-separated mod IDs to enable")
    p_inst.add_argument("--disable", action="append", help="comma-separated mod IDs to disable")
    p_inst.add_argument("--debug", action="store_true", help="compile with -O0 debug flags")
    p_inst.add_argument("--no-build", action="store_true", help="skip compiling C++ targets")
    p_inst.add_argument("--reset-ini", action="store_true", help="overwrite user-owned INI files with repo defaults")
    p_inst.add_argument("--launch", action="store_true", help="launch GTA SA after creating the instance")
    p_inst.add_argument("--dependencies", type=Path)
    p_inst.add_argument("--repository")

    p_new = sub.add_parser("new-mod", help="scaffold a new repo-tracked mod under modpack/mods/<id>/")
    p_new.add_argument("id", help="mod identifier (lowercase letters, digits, '-', '_')")
    p_new.add_argument("--name", help="display name")
    p_new.add_argument("--description", default="")
    p_new.add_argument("--kind", choices=["source", "files"], default="source")
    p_new.add_argument("--category", default="gameplay")
    p_new.add_argument("--dest", help="destination folder inside game dir (default: scripts or modloader/<Name>)")
    p_new.add_argument("--with-ini", action="store_true", help="include a starter preserveExisting INI file")
    p_new.add_argument("--hot-reload", action="store_true", help="mark build.hotReload=true")
    p_new.add_argument("--disabled-by-default", action="store_true")
    p_new.add_argument("--depends-on", action="append", help="comma-separated dependency mod IDs")

    p_add = sub.add_parser("add-mod", help="import a third-party file, folder, or .zip into pinned dependencies")
    p_add.add_argument("source", type=Path, help="path to downloaded .zip, folder, or file")
    p_add.add_argument("--id", required=True, help="unique mod identifier")
    p_add.add_argument("--name", help="display name")
    p_add.add_argument("--description", default="")
    p_add.add_argument("--category", default="mods")
    p_add.add_argument("--dest", help="target directory inside game folder (e.g. scripts, modloader/MyMod, or .)")
    p_add.add_argument("--depends-on", action="append", help="comma-separated dependency mod IDs")
    p_add.add_argument("--author", default="")
    p_add.add_argument("--version", default="local")
    p_add.add_argument("--upstream", default="")
    p_add.add_argument("--disabled-by-default", action="store_true")

    p_rm = sub.add_parser("remove-mod", help="remove a third-party or repo mod cleanly")
    p_rm.add_argument("id", help="mod identifier to remove")

    args = parser.parse_args()
    try:
        if args.command == "snapshot":
            snapshot(args.game.resolve())
        elif args.command == "verify":
            dependencies()
            print("All pinned dependencies verified.")
        elif args.command == "build":
            assemble(args.dependencies, args.repository, args.allow_dirty, no_zip=args.no_zip, local=args.local)
        elif args.command == "mods":
            print_mods(as_json=args.json)
        elif args.command == "status":
            print_status(args.game)
        elif args.command == "sync":
            game = _resolve_game_dir(args.game)
            sync_game(
                game,
                profile=args.profile,
                mods=_parse_csv(args.mods),
                enable=_parse_csv(args.enable),
                disable=_parse_csv(args.disable),
                debug=args.debug,
                no_build=args.no_build,
                reset_ini=args.reset_ini,
                dry_run=args.dry_run,
                restart=args.restart,
                launch=args.launch,
                archive=args.dependencies,
                repository=args.repository,
            )
        elif args.command == "create-instance":
            create_instance(
                args.base,
                args.out,
                profile=args.profile,
                mods=_parse_csv(args.mods),
                enable=_parse_csv(args.enable),
                disable=_parse_csv(args.disable),
                debug=args.debug,
                no_build=args.no_build,
                reset_ini=args.reset_ini,
                launch=args.launch,
                archive=args.dependencies,
                repository=args.repository,
            )
        elif args.command == "new-mod":
            scaffold_new_mod(
                args.id,
                name=args.name,
                description=args.description,
                kind=args.kind,
                category=args.category,
                dest=args.dest,
                with_ini=args.with_ini,
                hot_reload=args.hot_reload,
                disabled_by_default=args.disabled_by_default,
                depends_on=_parse_csv(args.depends_on),
            )
        elif args.command == "add-mod":
            add_dependency_mod(
                args.source,
                mod_id=args.id,
                name=args.name,
                description=args.description,
                category=args.category,
                dest=args.dest,
                depends_on=_parse_csv(args.depends_on),
                author=args.author,
                version=args.version,
                upstream=args.upstream,
                disabled_by_default=args.disabled_by_default,
            )
        elif args.command == "remove-mod":
            remove_mod(args.id)
    except (ValueError, OSError, subprocess.CalledProcessError, zipfile.BadZipFile) as exc:
        parser.exit(1, f"ERROR: {exc}\n")


if __name__ == "__main__":
    main()
