"""Incremental, assertion-enabled Windows tests. No managed instance required."""
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile

from . import manifests

if __package__.startswith("tools."):
    from tools import build
else:
    import build

ROOT = build.ROOT
TESTS = ROOT / "modpack/tests"
HERE = Path(__file__).parent
OUT = ROOT / "build/gameplay-tests"
DRIVER = build.planner_rust.MOD
DRIVER_SRC = DRIVER / 'src'
DRIVER_INCLUDES = [DRIVER_SRC, DRIVER / 'include']


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def cached_object(source, flags, stamps, hashes):
    """Share translation units across tools, never across different compiler inputs."""
    key = hashlib.sha256(json.dumps([str(source), flags, stamps]).encode()).hexdigest()
    directory = OUT / 'objects' / key
    directory.mkdir(parents=True, exist_ok=True)
    record = directory / 'inputs.json'
    if record.exists():
        previous = json.loads(record.read_text())
        obj = directory / previous['object']
        if obj.exists() and all(hashes.get(path) == value if path in hashes else
                                Path(path).is_file() and digest(Path(path)) == value
                                for path, value in previous['files'].items()):
            return obj, previous['files']
    with tempfile.TemporaryDirectory(dir=directory) as tmp:
        obj = Path(tmp) / 'unit.o'
        src, rc, output, _ = build.compile_one(str(source), obj, flags, False)
        if rc:
            raise RuntimeError(f'Failed to compile {src}\n{output}')
        paths = {source, *(ROOT / p for p in build.parse_depfile(obj.with_suffix('.d').read_text()))}
        files = {str(p): digest(p) for p in sorted(paths)}
        target = directory / (digest(obj) + '.o')
        if not target.exists():
            obj.replace(target)
        index = Path(tmp) / 'inputs.json'
        index.write_text(json.dumps(dict(object=target.name, files=files)))
        index.replace(record)
        return target, files


def compile_cached(name, sources, includes, *, dll=False, optimized=False):
    """Track content, including transitive project headers, even across git checkouts."""
    compiler = build.CXX
    directory = OUT / name
    directory.mkdir(parents=True, exist_ok=True)
    binary = directory / (name + (".dll" if dll else ".exe"))
    flags = ["-std=c++20", "-O2" if optimized else "-O0", *build.COMMON_DEFS, *[f"-I{path}" for path in includes]]
    link = ["-static", "-lwinmm", "-luser32"] + (["-shared"] if dll else [])
    # llvm-mingw's named compiler is a tiny wrapper around the versioned clang and DLL.
    tools = [compiler, *compiler.parent.glob("clang-*.exe"), compiler.with_name("libclang-cpp.dll")]
    stamps = [[str(p), p.stat().st_size, p.stat().st_mtime_ns] for p in sorted(tools) if p.exists()]
    signature = [stamps, flags, link, *map(str, sources)]
    manifest = directory / "inputs.json"
    previous = json.loads(manifest.read_text()) if manifest.exists() else {}
    with ThreadPoolExecutor() as pool:
        library = pool.submit(build.planner_rust.library) if build.planner_rust.needed(sources) else None
        hashes = {p: digest(Path(p)) for p in previous.get('files', {}) if Path(p).is_file()}
        objects = [Path(p) for p in previous.get('objects', [])]
        if (previous.get('command') == signature and hashes == previous['files']
                and len(objects) == len(sources) and all(obj.is_file() for obj in objects)):
            inputs = hashes
        else:
            objects, inputs = [], {}
            jobs = [pool.submit(cached_object, src, flags, stamps, hashes) for src in sources]
            for job in jobs:
                obj, files = job.result()
                objects.append(obj)
                inputs.update(files)
        rust = [library.result()] if library else []
    record = dict(command=signature, files=inputs, objects=list(map(str, objects)), rust=[digest(p) for p in rust])
    if binary.exists() and previous == record:
        return binary
    manifest.unlink(missing_ok=True)
    subprocess.run([compiler, *objects, *rust, *link, "-o", binary], cwd=ROOT, check=True)
    manifest.write_text(json.dumps(record))
    return binary


def suites():
    return manifests.discover().native


def suite_includes(directory):
    includes = [directory, ROOT / "modpack/hot-reload", ROOT / "src/client/shared/api", ROOT / "src/client"]
    if directory.is_relative_to(DRIVER):
        return [directory, *DRIVER_INCLUDES]
    if directory.is_relative_to(ROOT / "src"):
        includes += [ROOT / "src", *DRIVER_INCLUDES]  # the client compiles the driver's headers
    return includes


def binary(name, suite, *, replay=False, source=None):
    includes = suite_includes(suite.directory)
    if replay:
        spec = suite.replay
        sources = [source.resolve() if source and path == spec.source else path for path in suite.sources]
        key = f"replay_{name}" + ("_comparison" if source else "")
        return compile_cached(key, [spec.adapter, *sources], includes)
    return compile_cached(name, [suite.entry, *suite.sources], includes, optimized=suite.optimized)


def programs(name, suite):
    """The generated drives of the planner are a program of their own."""
    return [binary(name, suite), *([build.planner_rust.program(build.planner_rust.LAB)] if name == 'self_driving' else [])]


def names_in(exe, *, include_surveys=False):
    flag = '--list-all' if include_surveys and exe.name == 'lab.exe' else '--list'
    return subprocess.check_output([exe, flag], text=True, timeout=15).splitlines()


def program(name, suite, case):
    """The one with this exact case."""
    exes = programs(name, suite)
    return exes[0] if len(exes) == 1 else next(exe for exe in exes if case in names_in(exe, include_surveys=True))


def resolve_capture(path, catalog):
    """A directory must identify a single primary capture; ignore optional snapshots."""
    matches = []
    for name, suite in catalog.items():
        if not suite.replay:
            continue
        if path.is_dir():
            capture = path / suite.replay.capture
        elif path.suffix.lower() == suite.replay.suffix:
            capture = path
        else:
            continue
        if capture.is_file():
            matches.append((name, capture))
    if len(matches) != 1:
        raise ValueError(f"expected exactly one supported capture at {path}, found {len(matches)}")
    return matches[0]


def regressions(catalog):
    ran = False
    for name, suite in catalog.items():
        if not suite.replay:
            continue
        captures = sorted(TESTS.glob("*" + suite.replay.suffix))
        if not captures:
            continue
        exe = binary(name, suite, replay=True)
        for path in captures:
            subprocess.run([exe, path], timeout=30, check=True)
            ran = True
    if not ran:
        raise RuntimeError("No saved replay regressions")
    return 0


def case_names(name, suite, *, include_surveys=False):
    """The executable is the source of truth for named cases."""
    names = [case for exe in programs(name, suite) for case in names_in(exe, include_surveys=include_surveys)]
    if not names or len(set(names)) != len(names) or any(not re.fullmatch(r"[a-z0-9][a-z0-9-]*", n) for n in names):
        raise ValueError(f"{name}: expected unique case names from --list, got {names!r}")
    return names


def list_native(catalog):
    for name, suite in catalog.items():
        slug = name.replace("_", "-")
        if suite.named:
            for case in case_names(name, suite):
                yield f"{slug}/{case}"
        else:
            yield slug


def select(catalog, query):
    """Exact suite, suite/substring, or an unqualified case substring across named suites."""
    if not catalog:
        raise ValueError("No native suites discovered")
    if not query:
        return [(name, "") for name in catalog]
    owner, slash, case = query.partition("/")
    name = owner.replace("-", "_")
    if name in catalog and not slash:
        return [(name, "")]
    pattern = case if slash else query
    matches = [(key, pattern) for key, suite in catalog.items()
               if pattern and (not slash or key == name) and suite.named
               and any(pattern in n for n in case_names(key, suite))]
    if matches:
        return matches
    raise ValueError(f"No native suite or case matches {query!r}; use --list-native")


def survey(case, seed, trials):
    from . import driving_lab
    return driving_lab.survey(build.planner_rust.program(build.planner_rust.LAB), case, seed, trials)


def run_suite(name, case="", *, catalog=None):
    catalog = catalog or suites()
    if name == "replay":
        return regressions(catalog)
    if name == 'driving_checks':
        return subprocess.run([sys.executable, '-m', 'unittest', 'modpack.tests.test_driving_lab',
                               'modpack.tests.test_ride_trajectories'], cwd=ROOT, timeout=180).returncode
    suite = catalog[name]
    if case and not suite.named:
        raise ValueError(f"{name} has no named cases")
    args = [case] if case else []
    if suite.fixture:
        args.append(compile_cached(suite.fixture.stem, [suite.fixture], [suite.directory], dll=True))
    found = [exe for exe in programs(name, suite) if not case or any(case in n for n in names_in(exe))]
    return max((subprocess.run([exe, *args], timeout=60).returncode for exe in found), default=2)


def affected(catalog, files):
    shared = ("tools/gameplay_tests/native.py", "tools/gameplay_tests/manifests.py", "tools/mod_registry.py",
              "tools/build.py", "tools/test.py", "src/client/shared/api/", "modpack/hot-reload/")
    selected = []
    for name, suite in catalog.items():
        prefixes = (*shared, suite.directory.relative_to(ROOT).as_posix() + "/", suite.entry.relative_to(ROOT).as_posix())
        prefixes += tuple(p.parent.relative_to(ROOT).as_posix() + "/" for p in suite.sources
                          if not p.is_relative_to(suite.directory))
        if name in ('self_driving', 'self_driving_hooks', 'waypoint_gps'):
            prefixes += ('modpack/tests/self-driving/',)
        if name == 'self_driving':
            prefixes += ('modpack/tests/driving/', 'tools/planner_rust.py')
        if name == 'ask_for_ride':
            prefixes += ('modpack/mods/self-driving/include/self_driving_api.h', 'modpack/mods/self-driving/src/gps/waypoint.h',
                         'modpack/mods/self-driving/src/ini_text.h')
        if name == 'waypoint_gps':
            prefixes += ('src/client/features/waypoint/', 'modpack/mods/self-driving/include/drive/',
                         'modpack/mods/self-driving/src/game/')
        if suite.fixture:
            prefixes += (suite.fixture.relative_to(ROOT).as_posix(),)
        if suite.named:
            prefixes += ("modpack/tests/NativeCases.h", "modpack/tests/Property.h", "tools/gameplay_tests/properties.py")
        if any(path.startswith(prefixes) for path in files):
            selected.append(name)
    suffixes = tuple(s.replay.suffix for s in catalog.values() if s.replay)
    if (any(catalog[name].replay for name in selected) or
            any(path.endswith(suffixes) or (path.startswith("tools/gameplay_tests/") and path.endswith((".h", ".cpp")))
                for path in files)):
        selected.append("replay")
    return selected


def changed(catalog):
    """Conservative suite-level selection, including staged and new source files."""
    def paths(*args):
        return subprocess.check_output(["git", *args, "-z"], cwd=ROOT).decode().split("\0")
    files = paths("diff", "--name-only", "--no-renames", "HEAD") + paths("ls-files", "--others", "--exclude-standard")
    selected = affected(catalog, files)
    driving = ('tools/planner_rust.py', 'tools/gameplay_tests/driving_lab.py', 'modpack/mods/self-driving/',
               'modpack/tests/driving/', 'modpack/tests/test_driving_lab.py', 'tools/gameplay_tests/simulator/',
               'tools/gameplay_tests/ride_sim.', 'tools/gameplay_tests/ride_planner.', 'modpack/tests/test_ride_trajectories.py')
    if any(path.startswith(driving) for path in files):
        selected.append('driving_checks')
    return selected
