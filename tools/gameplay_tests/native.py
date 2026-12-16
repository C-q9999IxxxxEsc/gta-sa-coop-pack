"""Incremental, assertion-enabled Windows tests. No managed instance required."""
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
from pathlib import Path
import subprocess

if __package__.startswith("tools."):
    from tools import build
else:
    import build

ROOT = build.ROOT
TESTS = ROOT / "modpack/tests"
POLICE = ROOT / "modpack/mods/fair-police"
HERE = Path(__file__).parent
OUT = ROOT / "build/gameplay-tests"


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def compile_cached(name, sources, includes, *, dll=False):
    """Track content, including transitive project headers, even across git checkouts."""
    compiler = build.CXX
    directory = OUT / name
    directory.mkdir(parents=True, exist_ok=True)
    binary = directory / (name + (".dll" if dll else ".exe"))
    flags = ["-std=c++20", "-O0", *build.COMMON_DEFS, *[f"-I{path}" for path in includes]]
    link = ["-static", "-lwinmm", "-luser32"] + (["-shared"] if dll else [])
    # llvm-mingw's named compiler is a tiny wrapper around the versioned clang and DLL.
    tools = [compiler, *compiler.parent.glob("clang-*.exe"), compiler.with_name("libclang-cpp.dll")]
    stamps = [[str(p), p.stat().st_size, p.stat().st_mtime_ns] for p in sorted(tools) if p.exists()]
    signature = [stamps, flags, link, *map(str, sources)]
    manifest = directory / "inputs.json"
    previous = json.loads(manifest.read_text()) if manifest.exists() else {}
    if binary.exists() and previous.get("command") == signature and all(
        Path(p).is_file() and digest(Path(p)) == value for p, value in previous["files"].items()
    ):
        return binary
    manifest.unlink(missing_ok=True)
    objects = [directory / f"{i}.o" for i in range(len(sources))]
    inputs = set(sources)
    with ThreadPoolExecutor() as pool:
        jobs = [pool.submit(build.compile_one, str(src), obj, flags, False) for src, obj in zip(sources, objects)]
        for job, obj in zip(jobs, objects):
            src, rc, output, _ = job.result()
            if rc:
                raise RuntimeError(f"Failed to compile {src}\n{output}")
            inputs.update(ROOT / p for p in build.parse_depfile(obj.with_suffix(".d").read_text()))
    subprocess.run([compiler, *objects, *link, "-o", binary], cwd=ROOT, check=True)
    manifest.write_text(json.dumps(dict(command=signature, files={str(p): digest(p) for p in sorted(inputs)})))
    return binary


def police_binary(replay=False, source=None):
    entry = HERE / "replay.cpp" if replay else TESTS / "test_fair_police.cpp"
    name = "replay" if replay else "fair_police"
    return compile_cached(name + ("_comparison" if source else ""),
                          [entry, source.resolve() if source else POLICE / "dispatch.cpp", POLICE / "coop_sync.cpp"],
                          [POLICE, ROOT / "src/client/shared/api", ROOT / "src/client"])


# test_hot_mod is a fixture DLL, not a standalone executable.
SUITES = {
    "directory_limits": ("directory-limits", []),
    "discord_presence": ("src/client/features/discord", ["DiscordIpc"]),
    "gasoline": ("mods/gasoline", ["config", "stations", "coop_sync", "fuel_sim", "hud", "sound"]),
    "hot_reload": ("hot-reload", ["manager"]),
    "ped_robbery": ("mods/ped-robbery", ["config", "interaction", "hud"]),
    "pigeons": ("mods/pigeons", ["config", "flock", "coop_sync", "render3d", "sound"]),
    "widescreen_fix": ("widescreen-fix", []),
}


def run_suite(name, case=""):
    if name == "fair_police":
        return subprocess.run([police_binary(), case], timeout=15).returncode
    if name == "replay":
        exe = police_binary(True)
        captures = sorted(TESTS.glob("*.fpf"))
        if not captures:
            raise RuntimeError("No saved dispatch regressions")
        for path in captures:
            subprocess.run([exe, path], timeout=15, check=True)
        return 0
    folder, sources = SUITES[name]
    if folder.startswith("src/"):
        root = ROOT / folder
        extra = [ROOT / "src/common/lib/log/Log.cpp", ROOT / "src/common/lib/util/Util.cpp"]
        exe = compile_cached(name, [TESTS / f"test_{name}.cpp", *(root / f"{s}.cpp" for s in sources), *extra],
                             [ROOT / "src", ROOT / "src/client"])
        return subprocess.run([exe], timeout=30).returncode
    root = ROOT / "modpack" / folder
    exe = compile_cached(name, [TESTS / f"test_{name}.cpp", *(root / f"{s}.cpp" for s in sources)],
                         [root, ROOT / "modpack/hot-reload", ROOT / "src/client/shared/api"])
    args = []
    if name == "hot_reload":
        args.append(compile_cached("hot_mod", [TESTS / "test_hot_mod.cpp"], [root], dll=True))
    return subprocess.run([exe, *args], timeout=30).returncode


def changed():
    """Conservative suite-level selection, including staged and new source files."""
    def paths(*args):
        return subprocess.check_output(["git", *args, "-z"], cwd=ROOT).decode().split("\0")
    files = paths("diff", "--name-only", "HEAD") + paths("ls-files", "--others", "--exclude-standard")
    folders = {k: v[0] for k, v in SUITES.items()}
    folders.update(fair_police="mods/fair-police", replay="mods/fair-police")
    for name, folder in folders.items():
        base_prefix = f"{folder}/" if folder.startswith("src/") else f"modpack/{folder}/"
        prefixes = (base_prefix, f"modpack/tests/test_{name}.", "tools/gameplay_tests/native.py",
                    "tools/build.py", "tools/test.py", "src/client/shared/api/", "modpack/hot-reload/")
        if name == "replay":
            prefixes += ("tools/gameplay_tests/", "modpack/tests/test_fair_police.")
            if any(path.endswith(".fpf") for path in files):
                yield name
                continue
        if name == "hot_reload":
            prefixes += ("modpack/tests/test_hot_mod.",)
        if any(path.startswith(prefixes) for path in files):
            yield name
