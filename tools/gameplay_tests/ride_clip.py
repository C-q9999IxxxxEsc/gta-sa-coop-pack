"""Cut replay inputs from a .ride or world capture, in seconds from its first frame.

python -m tools.gameplay_tests.ride_clip cut input.ride hill.zip 43.4 46
python -m tools.gameplay_tests.ride_clip load hill.zip build/hill
python -m tools.gameplay_tests.ride_trajectories build/hill --frame 0
python -m tools.gameplay_tests.ride_sim build/hill

Both ends are inclusive. Keep each replan's entire command block, including
trailing controls. Frame numbers restart at zero; clocks stay in source time.
Compare with replay started at the same frame (no earlier planner history).
"""
import argparse
import json
import math
from pathlib import Path
import shutil
from zipfile import ZipFile, ZIP_DEFLATED

from .ride_ground import height_key
from .ride_incidents import Reader
from .ride_snapshot import Recording


FILES = ("summary.json", "profiles.json", "links.json", "roads.jsonl", "routes.jsonl",
         "world.jsonl", "solids.json", "decisions.jsonl")


def _inputs(source):
    if source.is_file():
        reader = Reader(source.read_bytes(), source.stem)
        event, _, worlds, routes, decisions = reader.read(inputs_only=True)
        scenario = "ask-for-ride/ride" if event == "ride" else "ask-for-ride/slowdown"
        summary = dict(run_id=source.stem, scenario=scenario, verdict="CAPTURE",
                       event=event, recording_version=reader.version)
        return (summary, worlds, routes, reader.nodes, decisions, reader.models, {},
                dict(run_id=source.stem, models=reader.solids, heights=reader.heights))

    def read(name):
        return json.loads((source / name).read_text(encoding="utf-8"))

    def rows(name):
        with (source / name).open(encoding="utf-8") as stream:
            for line in stream:
                yield json.loads(line)

    summary = read("summary.json")
    incident = summary["scenario"] in ("ask-for-ride/ride", "ask-for-ride/slowdown")
    return (summary, rows("world.jsonl"), rows("routes.jsonl"), rows("roads.jsonl"),
            rows("decisions.jsonl") if incident else None, read("profiles.json"), read("links.json"),
            read("solids.json") if (source / "solids.json").exists() else None)


def cut(source, output, start, end):
    if not 0 <= start <= end or not math.isfinite(end):
        raise ValueError("expected 0 <= start <= end in seconds")
    summary, worlds, routes, roads, decisions, profiles, links, solids = _inputs(source)
    window = []
    for i, world in enumerate(worlds):
        if i == 0:
            origin = world["elapsed_ms"]
        t = (world["elapsed_ms"] - origin) / 1000
        if t > end:
            break
        if t >= start:
            window.append(world)
    if not window:
        raise ValueError("no snapshots in requested range")
    first = window[0]["frame"]
    summary.update(source_frame=summary.get("source_frame", 0) + first,
                   frames=len(window), actual=f"clip {start:g}–{end:g} s")
    files = {"summary.json": summary, "world.jsonl": window, "links.json": links}
    if decisions is not None:
        if not summary.get("recording_version"):
            raise ValueError("missing recording_version; cannot determine steering")
        controls = []
        for d in decisions:
            if d["frame"] < first:
                continue
            i = len(controls)
            if d["frame"] != first + i or d["game_ms"] != window[i]["game_ms"] or not d["ticks"]:
                raise ValueError("missing or mismatched commands")
            controls.append(dict(frame=i, **{k: d[k] for k in (
                "run_id", "live_frame", "game_ms", "relative_ms", "hurry", "replan_ms", "arrival_m", "config", "ticks")}))
            if len(controls) == len(window):
                break
        if len(controls) != len(window):
            raise ValueError("incomplete command timeline")
        files["decisions.jsonl"] = controls
        summary.update(trigger_frame=0, focus_frame=0, **{k: controls[0][k] for k in ("config", "replan_ms", "arrival_m")})
        # Live previews have private node IDs. World captures share GPS links
        # across revisions, so retain their complete route table instead.
        used = {w["route"] for w in window}
        routes = [r for r in routes if r["route"] in used]
        nodes = {p["id"] for r in routes for p in r["nodes"]}
        roads = (r for r in roads if r["id"] in nodes)
    files.update({"routes.jsonl": routes, "roads.jsonl": roads})
    models = set()
    for i, w in enumerate(window):
        w["frame"] = i
        for actor in (w["ego"], *w["vehicles"], *w["pedestrians"], *w["objects"]):
            models.add(int(actor["model"]))
    files["profiles.json"] = {k: v for k, v in profiles.items() if int(k) in models}
    if solids is not None:
        solids["models"] = {k: v for k, v in solids["models"].items() if int(k) in models}
        if heights := solids.get("heights"):
            placed = {height_key(o["model"], o["pos"]) for w in window for o in w["objects"]}
            solids["heights"] = {k: v for k, v in heights.items() if k in placed}
        files["solids.json"] = solids
    with output.open("xb") as file:
        try:
            with ZipFile(file, "w", ZIP_DEFLATED) as archive:
                for name, value in files.items():
                    with archive.open(name, "w") as stream:
                        for row in value if name.endswith(".jsonl") else [value]:
                            stream.write((json.dumps(row, allow_nan=False, separators=(",", ":")) + "\n").encode())
        except Exception:
            file.close()
            output.unlink()
            raise
    return summary


def load(clip, directory):
    """Materialize an ordinary case for the existing tools, without stale files."""
    directory.mkdir(parents=True, exist_ok=False)
    with ZipFile(clip) as archive:
        for name in FILES:
            if name in archive.namelist():
                with archive.open(name) as src, (directory / name).open("wb") as dst:
                    shutil.copyfileobj(src, dst)
    recording = Recording(directory)
    if recording.incident and (not recording.incident.get("recording_version") or not recording.control_times):
        raise ValueError("missing recording version or controls")
    return recording


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="action", required=True)
    export = commands.add_parser("cut")
    export.add_argument("source", type=Path)
    export.add_argument("clip", type=Path)
    export.add_argument("start", type=float)
    export.add_argument("end", type=float)
    unpack = commands.add_parser("load")
    unpack.add_argument("clip", type=Path)
    unpack.add_argument("directory", type=Path)
    args = parser.parse_args()
    if args.action == "cut":
        summary = cut(args.source, args.clip, args.start, args.end)
        print(f"{summary['frames']} frames, {args.clip.stat().st_size} bytes")
    else:
        print(load(args.clip, args.directory).directory)


if __name__ == "__main__":
    main()
