#!/usr/bin/env python3
"""Declarative mod registry for GTA SA Co-op Pack.

Single source of truth for:
- Build targets (consumed by tools/build.py)
- Release packaging & manifest components (consumed by tools/modpack.py)
- Fast dev sync & mod toggling (consumed by tools/modpack.py sync)
- Optional hot-reload discovery (for dev watchers)
"""
from __future__ import annotations

import json
import re
import subprocess
from pathlib import Path, PurePosixPath

ROOT = Path(__file__).resolve().parent.parent
PACK = ROOT / "modpack"
MOD_ID_RE = re.compile(r"^[a-z0-9][a-z0-9_-]*$")
TARGET_RE = re.compile(r"^[a-zA-Z_][a-zA-Z0-9_]*$")

CORE_COMPONENT = {
    "id": "core",
    "name": "SA:COOP Core",
    "description": "Modified SA:COOP client, server, ASI loader, assets, and launcher.",
    "category": "core",
    "kind": "core",
    "required": True,
    "defaultEnabled": True,
    "dependsOn": [],
    "release": True,
    "build": None,
    "install": [],
    "configs": [
        {
            "from": "repo:modpack/config/coop/coop.ini",
            "to": "coop/coop.ini",
            "preserveExisting": True,
        }
    ],
    "files": [],
    "sourceDir": None,
}

PROFILES = {
    "default": {
        "description": "All release mods enabled by default.",
        "mode": "defaults",
    },
    "full": {
        "description": "All release mods enabled (including optional ones disabled by default).",
        "mode": "all_release",
    },
    "minimal": {
        "description": "SA:COOP core only (no optional gameplay/content mods).",
        "mode": "required_only",
    },
    "fixes": {
        "description": "SA:COOP core + engine/display fixes (SilentPatch, Widescreen, Mod Loader, Framerate Vigilante).",
        "mode": "explicit",
        "mods": ["core", "silentpatch", "widescreen", "modloader", "framerate"],
    },
}


def find_common_repo_root(root: Path = ROOT) -> Path | None:
    """Return the main repository root if `root` is a secondary git worktree, else None."""
    git_entry = root / ".git"
    if not git_entry.is_file():
        return None
    try:
        out = subprocess.check_output(
            ["git", "rev-parse", "--git-common-dir"],
            cwd=root,
            text=True,
            stderr=subprocess.DEVNULL,
        ).strip()
        common_git = Path(out)
        if not common_git.is_absolute():
            common_git = (root / common_git).resolve()
        else:
            common_git = common_git.resolve()
        candidate = common_git.parent
        if candidate != root.resolve() and candidate.is_dir():
            return candidate
    except (OSError, subprocess.CalledProcessError):
        return None
    return None


def safe_rel_posix(relative: str) -> str:
    """Validate a game-relative or repo-relative POSIX path."""
    p = PurePosixPath(relative)
    if (
        not relative
        or "\\" in relative
        or ":" in relative
        or p.is_absolute()
        or any(part in ("", ".", "..") or part.endswith((".", " ")) for part in relative.split("/"))
    ):
        raise ValueError(f"Unsafe relative path: {relative}")
    return p.as_posix()


def read_json(path: Path) -> dict:
    return json.loads(path.read_text(encoding="utf-8-sig"))


def _resolve_source_ref(ref: str, mod_dir: Path | None, root: Path) -> Path:
    if ref.startswith("repo:"):
        rel = safe_rel_posix(ref[5:])
        return root.joinpath(*PurePosixPath(rel).parts)
    if mod_dir is None:
        rel = safe_rel_posix(ref)
        return root.joinpath(*PurePosixPath(rel).parts)
    if ref == ".":
        return mod_dir
    rel = safe_rel_posix(ref)
    dest = mod_dir.joinpath(*PurePosixPath(rel).parts)
    if not dest.resolve().is_relative_to(root.resolve()):
        raise ValueError(f"Mod path escapes repository root: {ref}")
    return dest


def _discover_mod_json_files(root: Path) -> list[Path]:
    pack = root / "modpack"
    found: list[Path] = []
    if not pack.is_dir():
        return found
    # Primary location: modpack/mods/<id>/mod.json
    mods_dir = pack / "mods"
    if mods_dir.is_dir():
        for p in sorted(mods_dir.glob("*/mod.json")):
            if p.is_file():
                found.append(p)
    # Also support top-level mod directories such as modpack/shopping-compat/mod.json
    for p in sorted(pack.glob("*/mod.json")):
        if p.is_file() and p.parent.name != "mods":
            found.append(p)
    return found


def _validate_mod_id(mod_id: str, origin: str) -> str:
    if not isinstance(mod_id, str) or not MOD_ID_RE.match(mod_id):
        raise ValueError(f"Invalid mod id {mod_id!r} in {origin} (use lowercase a-z, 0-9, '-', '_').")
    return mod_id


def _normalize_entries(items: list[dict], default_preserve: bool, origin: str) -> list[dict]:
    out = []
    for item in items or []:
        if not isinstance(item, dict) or "from" not in item or "to" not in item:
            raise ValueError(f"Invalid file mapping in {origin}: expected {{'from', 'to'}}.")
        src = str(item["from"])
        dst = safe_rel_posix(str(item["to"]))
        if not src.startswith("build:") and not src.startswith("repo:"):
            safe_rel_posix(src)
        elif src.startswith("repo:"):
            safe_rel_posix(src[5:])
        out.append({
            "from": src,
            "to": dst,
            "preserveExisting": bool(item.get("preserveExisting", default_preserve)),
        })
    return out


def _load_repo_mod(manifest_path: Path, root: Path) -> dict:
    raw = read_json(manifest_path)
    origin = str(manifest_path.relative_to(root).as_posix())
    if raw.get("schemaVersion", 1) != 1:
        raise ValueError(f"Unsupported mod.json schemaVersion in {origin}")
    mod_id = _validate_mod_id(raw.get("id", ""), origin)
    if mod_id == "core":
        raise ValueError(f"Mod id 'core' is reserved ({origin}).")

    build_cfg = raw.get("build")
    if build_cfg is not None:
        target = str(build_cfg.get("target") or mod_id.replace("-", "_"))
        if not TARGET_RE.match(target):
            raise ValueError(f"Invalid build target {target!r} in {origin}")
        out_name = str(build_cfg.get("out") or "")
        if not out_name or "/" in out_name or "\\" in out_name:
            raise ValueError(f"Invalid build output name {out_name!r} in {origin}")
        kind = str(build_cfg.get("kind") or "dll")
        if kind not in ("dll", "exe"):
            raise ValueError(f"Unsupported build kind {kind!r} in {origin}")
        build_cfg = {
            "target": target,
            "kind": kind,
            "out": out_name,
            "sources": [str(s) for s in build_cfg.get("sources", ["*.cpp"])],
            "includes": [str(i) for i in build_cfg.get("includes", [])],
            "defines": [str(d) for d in build_cfg.get("defines", [])],
            "cflags": [str(c) for c in build_cfg.get("cflags", ["-Werror"])],
            "libs": [str(lib) for lib in build_cfg.get("libs", ["-lkernel32"])],
            "ldflags": [str(f) for f in build_cfg.get("ldflags", [])],
            "rc": [str(r) for r in build_cfg.get("rc", [])],
            "hotReload": bool(build_cfg.get("hotReload", False)),
        }

    install = _normalize_entries(raw.get("install", []), default_preserve=False, origin=origin)
    files = _normalize_entries(raw.get("files", []), default_preserve=False, origin=origin)
    configs = _normalize_entries(raw.get("configs", []), default_preserve=True, origin=origin)

    kind = "source" if build_cfg is not None else "files"
    return {
        "id": mod_id,
        "name": str(raw.get("name") or mod_id),
        "description": str(raw.get("description") or ""),
        "category": str(raw.get("category") or "gameplay"),
        "kind": kind,
        "required": bool(raw.get("required", False)),
        "defaultEnabled": bool(raw.get("defaultEnabled", True)),
        "dependsOn": [str(d) for d in raw.get("dependsOn", [])],
        "release": bool(raw.get("release", True)),
        "build": build_cfg,
        "install": install,
        "configs": configs,
        "files": files,
        "sourceDir": manifest_path.parent,
        "manifestPath": manifest_path,
    }


def _load_dependency_mods(root: Path) -> list[dict]:
    dep_file = root / "modpack" / "dependencies.json"
    if not dep_file.is_file():
        return []
    raw = read_json(dep_file)
    mods: list[dict] = []
    origin = "modpack/dependencies.json"
    for comp in raw.get("components", []):
        mod_id = _validate_mod_id(comp.get("id", ""), origin)
        if mod_id == "core":
            raise ValueError(f"Component id 'core' is reserved ({origin}).")
        configs = _normalize_entries(comp.get("configs", []), default_preserve=True, origin=origin)
        mods.append({
            "id": mod_id,
            "name": str(comp.get("name") or mod_id),
            "description": str(comp.get("description") or ""),
            "category": str(comp.get("category") or "mods"),
            "kind": "dependency",
            "required": bool(comp.get("required", False)),
            "defaultEnabled": bool(comp.get("defaultEnabled", True)),
            "dependsOn": [str(d) for d in comp.get("dependsOn", [])],
            "release": bool(comp.get("release", True)),
            "build": None,
            "install": [],
            "configs": configs,
            "files": [],
            "depSpec": comp,
            "sourceDir": None,
            "manifestPath": dep_file,
        })
    return mods


def load_registry(root: Path = ROOT) -> dict[str, dict]:
    """Load and validate all mods (core, dependencies.json, and auto-discovered mod.json)."""
    registry: dict[str, dict] = {"core": dict(CORE_COMPONENT)}
    seen_targets: dict[str, str] = {"client": "core", "server": "core", "loader": "core"}

    for mod in _load_dependency_mods(root):
        if mod["id"] in registry:
            raise ValueError(f"Duplicate mod id: {mod['id']}")
        registry[mod["id"]] = mod

    for path in _discover_mod_json_files(root):
        mod = _load_repo_mod(path, root)
        if mod["id"] in registry:
            raise ValueError(f"Duplicate mod id: {mod['id']} ({path})")
        if mod["build"]:
            target = mod["build"]["target"]
            if target in seen_targets:
                raise ValueError(
                    f"Duplicate build target {target!r}: used by {seen_targets[target]} and {mod['id']}"
                )
            seen_targets[target] = mod["id"]
        registry[mod["id"]] = mod

    # Validate dependency links and detect cycles.
    for mod_id, mod in registry.items():
        for dep in mod["dependsOn"]:
            if dep not in registry:
                raise ValueError(f"Mod {mod_id!r} depends on unknown mod {dep!r}.")

    visiting: set[str] = set()
    visited: set[str] = set()

    def check_cycle(mid: str) -> None:
        if mid in visited:
            return
        if mid in visiting:
            raise ValueError(f"Circular mod dependency involving {mid!r}.")
        visiting.add(mid)
        for dep in registry[mid]["dependsOn"]:
            check_cycle(dep)
        visiting.remove(mid)
        visited.add(mid)

    for mod_id in registry:
        check_cycle(mod_id)

    return registry


def build_targets(root: Path = ROOT) -> dict[str, dict]:
    """Return build.py target dicts for every source-built mod in the registry."""
    registry = load_registry(root)
    result: dict[str, dict] = {}
    for mod in registry.values():
        b = mod.get("build")
        if not b:
            continue
        mod_dir: Path = mod["sourceDir"]
        sources: list[str] = []
        for pattern in b["sources"]:
            matched = sorted(
                str(p.relative_to(root)).replace("\\", "/")
                for p in mod_dir.glob(pattern)
                if p.is_file()
            )
            sources.extend(matched)
        rc_files: list[str] = []
        for pattern in b.get("rc", []):
            matched = sorted(
                str(p.relative_to(root)).replace("\\", "/")
                for p in mod_dir.glob(pattern)
                if p.is_file()
            )
            rc_files.extend(matched)
        includes: list[str] = []
        for inc in b["includes"]:
            resolved = _resolve_source_ref(inc, mod_dir, root)
            includes.append(str(resolved.relative_to(root)).replace("\\", "/"))
        result[b["target"]] = {
            "name": b["target"],
            "kind": b["kind"],
            "out": b["out"],
            "sources": sources,
            "rc": rc_files,
            "includes": includes,
            "defines": list(b["defines"]),
            "cflags": list(b["cflags"]),
            "deps": [],
            "libs": list(b["libs"]),
            "ldflags": list(b["ldflags"]),
            "modId": mod["id"],
        }
    return result


def hot_reload_mods(root: Path = ROOT) -> list[dict]:
    """Return dev hot-reload descriptors for mods that set build.hotReload=true."""
    registry = load_registry(root)
    result: list[dict] = []
    for mod in registry.values():
        b = mod.get("build")
        if not b or not b.get("hotReload"):
            continue
        mod_dir: Path = mod["sourceDir"]
        rel_dir = str(mod_dir.relative_to(root)).replace("\\", "/")
        ini_src = None
        ini_dst = None
        for cfg in mod.get("configs", []):
            if cfg["to"].lower().endswith(".ini"):
                ini_src = str(_resolve_source_ref(cfg["from"], mod_dir, root).relative_to(root)).replace("\\", "/")
                ini_dst = cfg["to"]
                break
        install_to = f"scripts/{b['out']}"
        for entry in mod.get("install", []):
            if entry["from"] == f"build:{b['out']}":
                install_to = entry["to"]
                break
        result.append({
            "id": mod["id"],
            "target": b["target"],
            "bin": b["out"],
            "pdb": Path(b["out"]).with_suffix(".pdb").name,
            "install_to": install_to,
            "watch_dirs": [rel_dir],
            "watch_exts": {".cpp", ".h", ".hpp", ".c", ".rs", "cargo.toml", "cargo.lock", "rust-toolchain.toml"},
            "ini_src": ini_src,
            "ini_dst": ini_dst,
        })
    return result


def resolve_mod_files(mod: dict, build_bin_dir: Path, root: Path = ROOT) -> list[dict]:
    """Expand a repo mod's install/files/configs entries into concrete {src, dst, preserveExisting}."""
    mod_dir: Path | None = mod.get("sourceDir")
    expanded: list[dict] = []
    entries = list(mod.get("install", [])) + list(mod.get("files", [])) + list(mod.get("configs", []))
    for entry in entries:
        src_ref = entry["from"]
        dst_rel = entry["to"]
        preserve = bool(entry.get("preserveExisting", False))
        if src_ref.startswith("build:"):
            bin_name = src_ref[6:]
            src_path = build_bin_dir / bin_name
            expanded.append({"src": src_path, "to": dst_rel, "preserveExisting": preserve})
            continue
        src_path = _resolve_source_ref(src_ref, mod_dir, root)
        if src_path.is_dir():
            for child in sorted(src_path.rglob("*")):
                if child.is_file():
                    sub = child.relative_to(src_path).as_posix()
                    expanded.append({
                        "src": child,
                        "to": safe_rel_posix(f"{dst_rel}/{sub}"),
                        "preserveExisting": preserve,
                    })
        else:
            expanded.append({"src": src_path, "to": dst_rel, "preserveExisting": preserve})
    return expanded


def resolve_selection(
    registry: dict[str, dict],
    *,
    profile: str | None = None,
    base_mods: list[str] | None = None,
    mods: list[str] | None = None,
    enable: list[str] | None = None,
    disable: list[str] | None = None,
    include_non_release: bool = True,
) -> tuple[list[str], list[str], list[str]]:
    """Resolve final enabled mod IDs with dependency closure.

    Returns (enabled_ids, auto_enabled_deps, auto_disabled_dependents).
    """
    available = {
        mid: m for mid, m in registry.items() if include_non_release or m.get("release", True)
    }

    def check_known(ids: list[str], flag: str) -> None:
        unknown = [mid for mid in ids if mid not in available]
        if unknown:
            raise ValueError(
                f"Unknown mod(s) in {flag}: {', '.join(unknown)}. "
                f"Available: {', '.join(available.keys())}"
            )

    explicit_mods = list(mods or [])
    explicit_enable = list(enable or [])
    explicit_disable = list(disable or [])
    check_known(explicit_mods, "--mods")
    check_known(explicit_enable, "--enable")
    check_known(explicit_disable, "--disable")

    selected: set[str] = set()
    if mods is not None:
        selected.update(explicit_mods)
    elif profile:
        if profile not in PROFILES:
            raise ValueError(f"Unknown profile {profile!r}. Available: {', '.join(PROFILES.keys())}")
        spec = PROFILES[profile]
        if spec["mode"] == "defaults":
            selected.update(mid for mid, m in available.items() if m["defaultEnabled"] or m["required"])
        elif spec["mode"] == "all_release":
            selected.update(mid for mid, m in available.items() if m.get("release", True) or m["required"])
        elif spec["mode"] == "required_only":
            selected.update(mid for mid, m in available.items() if m["required"])
        elif spec["mode"] == "explicit":
            selected.update(mid for mid in spec["mods"] if mid in available)
    elif base_mods is not None:
        selected.update(mid for mid in base_mods if mid in available)
    else:
        selected.update(mid for mid, m in available.items() if m["defaultEnabled"] or m["required"])

    # Always keep required mods.
    for mid, m in available.items():
        if m["required"]:
            selected.add(mid)

    # Apply explicit enables.
    pinned_enabled = set(explicit_mods) | set(explicit_enable)
    selected.update(explicit_enable)

    # Validate explicit disables don't touch required mods or explicitly enabled mods.
    disabled_set = set(explicit_disable)
    for mid in explicit_disable:
        if available[mid]["required"]:
            raise ValueError(f"Cannot disable required mod: {mid}")
        if mid in pinned_enabled:
            raise ValueError(f"Mod {mid!r} was both enabled and disabled.")

    # Auto-disable dependents of explicitly disabled mods (unless pinned enabled -> conflict).
    auto_disabled: list[str] = []
    if disabled_set:
        selected.difference_update(disabled_set)
        changed = True
        while changed:
            changed = False
            for mid in list(selected):
                missing_deps = [d for d in available[mid]["dependsOn"] if d not in selected]
                if missing_deps:
                    if mid in pinned_enabled or available[mid]["required"]:
                        raise ValueError(
                            f"Cannot disable {', '.join(missing_deps)} because {mid!r} depends on it."
                        )
                    selected.remove(mid)
                    auto_disabled.append(mid)
                    changed = True

    # Auto-enable transitive dependencies of selected mods.
    auto_enabled: list[str] = []
    changed = True
    while changed:
        changed = False
        for mid in list(selected):
            for dep in available[mid]["dependsOn"]:
                if dep in disabled_set:
                    raise ValueError(
                        f"Cannot disable {dep!r} because {mid!r} depends on it."
                    )
                if dep not in selected:
                    selected.add(dep)
                    auto_enabled.append(dep)
                    changed = True

    ordered = [mid for mid in available if mid in selected]
    return ordered, sorted(set(auto_enabled)), sorted(set(auto_disabled))


def manifest_components(registry: dict[str, dict], release_only: bool = True) -> list[dict]:
    """Return installer-facing component metadata list for manifest.json."""
    out = []
    for mod in registry.values():
        if release_only and not mod.get("release", True):
            continue
        out.append({
            "id": mod["id"],
            "name": mod["name"],
            "description": mod["description"],
            "category": mod["category"],
            "required": bool(mod["required"]),
            "defaultEnabled": bool(mod["defaultEnabled"]),
            "dependsOn": list(mod["dependsOn"]),
        })
    return out
