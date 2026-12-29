"""Shared native planner build, labels and scalar overrides for both replay modes."""
import math
from pathlib import Path
import re

FAMILIES = ("lane", "straighten", "turn", "shift", "avoid", "follow", "bypass", "stop")
PROFILES = ("cruise", "moderate", "slow", "follow", "comfort_stop", "emergency_stop", "prev_tail", "reverse_escape")
STATUSES = ("feasible", "fallback", "none")
MODES = ("FLOW", "THREAD", "MANOEUVRE")


def build_planner(name):
    from . import native
    mod = native.ROOT / "modpack/mods/self-driving"
    sources = (
        "planner_config", "planner_runtime", "plan_follower", "trajectory_planning", "trajectory_rollout",
        "actor_tracker", "scenery", "arbiter_sensors", "driving_arbiter", "thread_planner", "push_planner", "manoeuvre_search", "manoeuvre_planner",
        "world_prediction", "local_paths", "path_generation", "vehicle_physics",
    )
    package = (native.HERE / 'simulator', 'simulator') if name == 'ride_sim' else None
    return native.compile_cached(name, [native.HERE / f"{name}.cpp", *(mod / f"{s}.cpp" for s in sources)],
                                 native.suite_includes(mod), optimized=True, blood_package=package)


def _config_fields():
    fields = {}
    for line in Path(__file__).with_name("ride_config.inc").read_text(encoding="ascii").splitlines():
        if not line:
            continue
        match = re.fullmatch(r"(BOOL|FLOAT)\((\w+)\.([\w.]+)\)", line)
        if not match:
            raise ValueError(f"invalid ride config declaration: {line}")
        kind, section, key = match.groups()
        fields.setdefault(section, {})[key] = bool if kind == "BOOL" else float
    return fields


CONFIG_FIELDS = _config_fields()


def merge_config_overrides(base, extra=None):
    # Older imported rides still contain the retired clearance budget.
    result = {section: {k: v for k, v in values.items() if k != "clearanceRecoveryM"}
              for section, values in base.items()}
    if extra is not None and not isinstance(extra, dict):
        raise ValueError("driving config overrides must be a JSON object")
    for section, values in (extra or {}).items():
        if section not in CONFIG_FIELDS:
            raise ValueError(f"unknown driving config section: {section}")
        if not isinstance(values, dict):
            raise ValueError(f"config section {section} must be an object")
        for key, value in values.items():
            kind = CONFIG_FIELDS[section].get(key)
            if kind is None:
                raise ValueError(f"unknown driving config field: {section}.{key}")
            if kind is bool:
                if not isinstance(value, bool):
                    raise ValueError(f"{section}.{key} must be true or false")
            elif isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
                raise ValueError(f"{section}.{key} must be a finite number")
            result.setdefault(section, {})[key] = value
    return result


def config_schedule(recording, snapshots, overrides=None, hurry=False):
    """Index by input position so a sliced replay starts with its own frame's settings."""
    incident = getattr(recording, "incident", None)
    if not incident:
        return [(0, hurry, merge_config_overrides({}, overrides))]
    fallback = (hurry, incident["config"])
    schedule = []
    previous = None
    for index, snap in enumerate(snapshots):
        current = recording.planner_settings.get(snap.frame, fallback)
        if current != previous:
            pace, base = current
            schedule.append((index, pace, merge_config_overrides(base, overrides)))
            previous = current
    return schedule


def write_schedule(packet, schedule):
    packet.put("I", len(schedule))
    for index, hurry, config in schedule:
        packet.put("I?I", index, hurry, sum(len(values) for values in config.values()))
        for section, values in config.items():
            for key, value in sorted(values.items()):
                packet.text(f"{section}.{key}")
                packet.put("f", value)
