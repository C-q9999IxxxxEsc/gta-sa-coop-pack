#!/usr/bin/env python3
"""Pinned dependency snapshot and self-contained Windows modpack release builder."""
import argparse
import hashlib
import json
from pathlib import Path, PurePosixPath
import shutil
import subprocess
import sys
import urllib.request
import zipfile

ROOT = Path(__file__).resolve().parent.parent
PACK = ROOT / "modpack"
CACHE = ROOT / ".modpack-cache"
LOCK = PACK / "dependencies.lock.json"
ARCHIVE = "modpack-dependencies.zip"
GAME_SHA256 = "a559aa772fd136379155efa71f00c47aad34bbfeae6196b0fe1047d0645cbd26"
VORBIS_SHA256 = "a08923479000cec366967fb8259e0920b7aa18859722c7dda1415726bed4774f"


def sha(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def read_json(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def write_json(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def safe_path(root, relative):
    p = PurePosixPath(relative)
    if not relative or "\\" in relative or ":" in relative or p.is_absolute() or any(
        part in ("", ".", "..") or part.endswith((".", " ")) for part in relative.split("/")
    ):
        raise ValueError(f"Unsafe manifest path: {relative}")
    dest = root.joinpath(*p.parts)
    if not dest.resolve().is_relative_to(root.resolve()):
        raise ValueError(f"Path escapes root: {relative}")
    return dest


def records(root):
    return [{"path": p.relative_to(root).as_posix(), "sha256": sha(p), "size": p.stat().st_size}
            for p in sorted(root.rglob("*")) if p.is_file()]


def make_zip(root, dest):
    """Fixed order, metadata and timestamps; same payload gives the same archive."""
    dest.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(dest, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as z:
        for item in records(root):
            info = zipfile.ZipInfo(item["path"], date_time=(2026, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o100644 << 16
            with safe_path(root, item["path"]).open("rb") as src, z.open(info, "w", force_zip64=True) as out:
                shutil.copyfileobj(src, out)


def snapshot(game):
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
    # Validate all sources before copying.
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


def dependencies(archive=None, repository=None):
    lock = read_json(LOCK)
    dest = CACHE / "dependencies"
    if archive or not dest.exists():
        bundle = Path(archive) if archive else CACHE / ARCHIVE
        if not bundle.exists():
            if not repository or len(repository.split("/")) != 2 or any(
                c not in "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-._/" for c in repository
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


def assemble(archive=None, repository=None, allow_dirty=False):
    dep = dependencies(archive, repository)
    # Always invoke the build; the build system checks source and flag changes.
    subprocess.run([sys.executable, str(ROOT / "tools/build.py")], cwd=ROOT, check=True)
    identity = read_json(ROOT / "build/release/build-info.json")
    if identity["dirty"] and not allow_dirty:
        raise ValueError("Commit changes before release, or use --allow-dirty for a development package.")
    version = identity["version"]
    out = ROOT / "dist" / f"GTA-SA-Coop-Pack-{version}"
    if out.exists():
        shutil.rmtree(out)
    payload = out / "payload"
    shutil.copytree(dep, payload)

    def copy(src, relative):
        target = safe_path(payload, relative)
        if target.exists():
            raise ValueError(f"Overlapping payload entry: {relative}")
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src, target)

    binaries = ROOT / "build/release/bin"
    for name, relative in [
        ("coop.dll", "coop.asi"), ("coop-server.exe", "coop/coop-server.exe"),
        ("vorbisFile.dll", "vorbisFile.dll"),
        ("ShoppingDatCompatibility.asi", "scripts/ShoppingDatCompatibility.asi"),
    ]:
        copy(binaries / name, relative)
    # Assets come from the source checkout, never from a running game's coop folder.
    for folder in ("packs", "skinpacks", "voices"):
        for p in sorted((ROOT / "package/coop" / folder).rglob("*")):
            if p.is_file():
                copy(p, p.relative_to(ROOT / "package").as_posix())
    for p in sorted((PACK / "config").rglob("*")):
        if p.is_file():
            copy(p, p.relative_to(PACK / "config").as_posix())
    for source, target in [
        ("LICENSE", "SA-COOP.txt"), ("third_party/enet/LICENSE", "ENet.txt"),
        ("third_party/minhook/LICENSE.txt", "MinHook.txt"),
        ("third_party/fontawesome/LICENSE.txt", "FontAwesome.txt"),
    ]:
        copy(ROOT / source, "coop/licenses/" + target)
    for p in sorted((PACK / "notices").glob("*")):
        if p.is_file():
            copy(p, "coop/licenses/" + p.name)
    copy(PACK / "CREDITS.md", "coop/licenses/MODPACK-CREDITS.md")
    copy(PACK / "installer/Play-Modpack.cmd", "Play-Modpack.cmd")
    write_json(payload / "coop/modpack-build.json", identity)
    entries = records(payload)
    # These are user-owned once created; dependency-tuning INIs must match the release.
    for entry in entries:
        entry["preserveExisting"] = entry["path"] in ("coop/coop.ini", "modloader/modloader.ini")
    manifest = {
        "schemaVersion": 1, "name": "GTA SA Co-op Pack", **identity,
        "executableSha256": GAME_SHA256, "originalVorbisSha256": VORBIS_SHA256,
        "files": entries,
    }
    write_json(out / "manifest.json", manifest)
    for name in ("Install.ps1", "Setup.cmd", "Uninstall.cmd"):
        shutil.copyfile(PACK / "installer" / name, out / name)
    shutil.copyfile(PACK / "PLAYER-README.md", out / "START-HERE.md")
    shutil.copyfile(LOCK, out / LOCK.name)
    shutil.copyfile(PACK / "dependencies.json", out / "dependencies.json")
    zip_path = Path(str(out) + ".zip")
    make_zip(out, zip_path)
    zip_path.with_suffix(".zip.sha256").write_text(f"{sha(zip_path)}  {zip_path.name}\n", encoding="ascii")
    # Keep one verified seed archive ready for the first dependency release.
    seed = ROOT / "dist" / ARCHIVE
    make_zip(dep, seed)
    if sha(seed) != read_json(LOCK)["archiveSha256"]:
        raise ValueError("Dependency archive did not reproduce its pinned checksum.")
    print(f"Release: {zip_path}\nBuild: {identity['buildId']}\nPayload files: {len(entries)}")
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    snap = sub.add_parser("snapshot", help="maintainer: create the initial dependency lock from an audited setup")
    snap.add_argument("--game", type=Path, required=True)
    build = sub.add_parser("build", help="verify dependencies, compile all source, assemble the release")
    build.add_argument("--dependencies", type=Path)
    build.add_argument("--repository", help="GitHub OWNER/REPO hosting the pinned dependency release")
    build.add_argument("--allow-dirty", action="store_true")
    sub.add_parser("verify", help="verify the local dependency cache")
    args = parser.parse_args()
    try:
        if args.command == "snapshot":
            snapshot(args.game.resolve())
        elif args.command == "verify":
            dependencies()
            print("All pinned dependencies verified.")
        else:
            assemble(args.dependencies, args.repository, args.allow_dirty)
    except (ValueError, OSError, subprocess.CalledProcessError, zipfile.BadZipFile) as exc:
        parser.exit(1, f"ERROR: {exc}\n")


if __name__ == "__main__":
    main()
