"""Discover test capabilities beside the mods that own them, without invoking the compiler."""
from dataclasses import dataclass
from pathlib import Path
import re

if __package__.startswith("tools."):
    from tools import mod_registry
else:
    import mod_registry


@dataclass(frozen=True)
class Replay:
    capture: str
    adapter: Path
    source: Path

    @property
    def suffix(self):
        return Path(self.capture).suffix


@dataclass(frozen=True)
class Mutation:
    name: str
    source: Path
    before: str
    after: str
    case: str
    assertion: str


@dataclass(frozen=True)
class Native:
    directory: Path
    entry: Path
    sources: tuple[Path, ...]
    named: bool
    fixture: Path | None
    replay: Replay | None = None
    mutations: tuple[Mutation, ...] = ()
    optimized: bool = False


@dataclass(frozen=True)
class Live:
    trigger: str
    target: str
    plugin: str
    verifier: str
    outputs: tuple[str, ...]
    hot_reload: bool
    deps: tuple[tuple[str, str], ...] = ()


@dataclass(frozen=True)
class Catalog:
    mods: frozenset[str]
    live: dict[str, Live]
    native: dict[str, Native]


def fields(data, required, optional=()):
    if not isinstance(data, dict) or not set(required) <= data.keys() <= set(required) | set(optional):
        raise ValueError(f"expected fields {required}, optional {optional}; got {data!r}")


def filenames(values, pattern):
    if (not isinstance(values, list) or any(not isinstance(v, str) or not re.fullmatch(pattern, v) for v in values)
            or len({v.lower() for v in values}) != len(values)):
        raise ValueError(f"invalid or duplicate filenames: {values!r}")
    return tuple(values)


def live_suite(data, build, replay=None, deps=()):
    fields(data, ("trigger", "verifier"), ("outputs",))
    if not isinstance(data["trigger"], str) or not data["trigger"].strip():
        raise ValueError("expected a descriptive live trigger")
    if not isinstance(data["verifier"], str) or not re.fullmatch(r"[a-z][a-z0-9_]*", data["verifier"]):
        raise ValueError("invalid verifier module")
    if build["kind"] != "dll" or not build["out"].endswith(".asi"):
        raise ValueError("live tests require an ASI target")
    # These are disposable files in the sandbox root, removed before each request.
    outputs = filenames(data.get("outputs", []), r"[A-Za-z0-9_-]+\.[a-z0-9]+")
    if replay:
        outputs = filenames([*outputs, replay.capture], r"[A-Za-z0-9_-]+\.[a-z0-9]+")
    if any(Path(name).suffix in (".exe", ".dll", ".asi", ".ini", ".cmd", ".txt", ".json", ".log", ".bmp")
           for name in outputs):
        raise ValueError("reserved sandbox capture extension")
    if any(name.lower() == "timeline.jsonl" for name in outputs):
        raise ValueError("timeline.jsonl is already collected")
    return Live(data["trigger"], build["target"], Path(build["out"]).stem, data["verifier"],
                outputs, build["hotReload"], tuple(deps))


def native_suite(data, directory, entry, replay=None, *, common=None):
    optional = ("named", "fixture", "mutations", "optimized")
    fields(data, ("sources",), optional + (("common",) if common else ()))
    names = filenames(data["sources"], r"[\w-]+(?:/[\w-]+)*\.cpp")
    sources = tuple(directory / name for name in names)
    if common:
        shared = filenames(data.get("common", []), r"[\w-]+(?:/[\w-]+)*\.cpp")
        sources += tuple(common / name for name in shared)
    named = data.get("named", False)
    optimized = data.get("optimized", False)
    if not isinstance(named, bool) or not isinstance(optimized, bool):
        raise ValueError("named and optimized must be booleans")
    fixture = None
    if "fixture" in data:
        if named:
            raise ValueError("a fixture DLL and named-case arguments cannot share argv[1]")
        filenames([data["fixture"]], r"test_[a-z0-9_]+\.cpp")
        fixture = entry.with_name(data["fixture"])
    for path in (entry, *sources, fixture):
        if path and not path.is_file():
            raise ValueError(f"missing native source: {path}")
    if replay and replay.source not in sources:
        raise ValueError("replay source must be in native.sources")
    specs = data.get("mutations", {})
    if not isinstance(specs, dict) or (specs and not named):
        raise ValueError("mutations require a mapping and named cases")
    mutations = []
    for name, spec in specs.items():
        fields(spec, ("source", "before", "after", "case", "assertion"))
        source = spec['source']
        planner_source = (entry.stem == 'test_self_driving' and isinstance(source, str)
                          and re.fullmatch(r'src/(?:[\w-]+/)*[\w-]+\.rs', source) and (directory / source).is_file())
        if (not all(isinstance(v, str) and v for v in spec.values())
                or not all(re.fullmatch(r"[a-z0-9][a-z0-9-]*", v) for v in (name, spec["case"], spec["assertion"]))
                or not spec["case"].startswith("property-") or (source not in names and not planner_source)
                or spec["before"] == spec["after"]):
            raise ValueError(f"invalid mutation: {name}")
        mutations.append(Mutation(name, **(spec | {"source": directory / spec["source"]})))
    return Native(directory, entry, sources, named, fixture, replay, tuple(mutations), optimized)


def discover(root=mod_registry.ROOT):
    mods = mod_registry.load_registry(root)
    live, native = {}, {}
    suffixes = set()
    tests = root / "modpack/tests"

    def register(name, data, directory, replay=None, *, common=None):
        if (not isinstance(name, str) or not re.fullmatch(r"[a-z][a-z0-9_]*", name)
                or name == "replay" or name in native):
            raise ValueError(f"invalid or duplicate native suite name {name!r}")
        native[name] = native_suite(data, directory, tests / f"test_{name}.cpp", replay, common=common)

    for mod_id, mod in sorted(mods.items()):
        directory = mod["sourceDir"]
        if not directory:
            continue
        # Keep pack-only tests outside imported mods.
        path = tests / mod_id / 'gameplay-tests.json'
        if not path.is_file():
            path = directory / 'gameplay-tests.json'
        if not path.is_file():
            continue
        try:
            data = mod_registry.read_json(path)
            fields(data, (), ("live", "native", "replay"))
            if not data or not mod["build"]:
                raise ValueError("expected live or native tests for a source-built mod")
            replay = None
            if "replay" in data:
                spec = data["replay"]
                fields(spec, ("capture", "adapter", "source"))
                if "live" not in data or "native" not in data:
                    raise ValueError("replay requires live and native settings")
                filenames([spec["capture"]], r"[a-z0-9_-]+\.[a-z0-9]+")
                filenames([spec["adapter"], spec["source"]], r"[a-zA-Z0-9_-]+\.cpp")
                replay = Replay(spec["capture"], Path(__file__).parent / spec["adapter"], directory / spec["source"])
                if not replay.adapter.is_file() or replay.suffix in suffixes:
                    raise ValueError("missing adapter or duplicate replay extension")
                suffixes.add(replay.suffix)
            if "live" in data:
                deps = []
                for dep_id in mod.get("dependsOn", []):
                    dep = mods.get(dep_id)
                    dep_build = dep.get("build") if dep else None
                    if dep_build and dep_build.get("kind") == "dll" and str(dep_build.get("out", "")).endswith(".asi"):
                        deps.append((dep_build["target"], Path(dep_build["out"]).stem))
                live[mod_id] = live_suite(data["live"], mod["build"], replay, deps=deps)
            if "native" in data:
                register(mod["build"]["target"], data["native"], directory, replay)
        except ValueError as exc:
            raise ValueError(f"{path}: {exc}") from exc
    # Built-in features share the client build target, so each supplies its own suite name.
    driver = mods.get('self-driving', {}).get('sourceDir')
    if driver:
        gps = mod_registry.read_json(tests / 'self-driving/waypoint.json')
        register(gps['name'], gps['native'], driver / 'src/gps')
        register('self_driving_hooks', {'sources': ['src/config.cpp', 'src/game/host.cpp',
                 'src/gps/Gps.cpp', 'src/gps/GpsLogic.cpp', 'src/gps/RoadTable.cpp']}, driver)
    for path in sorted(p for part in ("entities", "features") for p in (root / "src/client" / part).glob("**/gameplay-tests.json")):
        try:
            data = mod_registry.read_json(path)
            fields(data, ("name", "native"))
            register(data["name"], data["native"], path.parent, common=root / "src/common")
        except ValueError as exc:
            raise ValueError(f"{path}: {exc}") from exc
    return Catalog(frozenset(mods), live, dict(sorted(native.items())))
