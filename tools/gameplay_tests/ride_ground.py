"""Heights of recorded scenery above the ground beside it, for recordings made before version 12.

python -m tools.gameplay_tests.ride_ground clip.zip --instance dist/<name>/instance
python -m tools.gameplay_tests.ride_ground build/ride-incidents/<case> --instance dist/<name>/instance

Adds "heights" to solids.json: "model x y z" -> [[game_ms, [[low side, high side], ...]], ...], one pair per solid
and -1 where unknown. The mod measures the same in the game (MeasureSides in scenery.h). Only surfaces of
buildings seen in the recording count, so use a recording that saw the roads nearby.
"""
import argparse
from collections import defaultdict
import json
import math
from pathlib import Path
import struct
from zipfile import ZIP_LZMA, ZipFile

from .ride_assets import Archive, model_names

STEP_M = .36  # kStepM
CELL_M = 8.


def height_key(model, position):
    return " ".join([str(model), *(f"{v:.2f}" for v in position)])


def axes(obj):
    """Right, forward and up. World captures only store the heading."""
    if "right" in obj:
        return obj["right"], obj["forward"], obj["up"]
    c, s = math.cos(obj["heading_rad"]), math.sin(obj["heading_rad"])
    return (c, s, 0.), (-s, c, 0.), (0., 0., 1.)


def surfaces(data):
    """Triangles of a COL2/3 model in local coordinates, including the tops of its boxes."""
    _, nb, nf, _, _, _, _, boxes, _, vertices, faces, _ = struct.unpack_from("<HHHBB7I", data, 72)
    out = []
    for i in range(nf):
        out.append([tuple(q / 128 for q in struct.unpack_from("<3h", data, 4 + vertices + j * 6))
                    for j in struct.unpack_from("<3H", data, 4 + faces + i * 8)])
    for i in range(nb):
        x, y, _, u, v, z = struct.unpack_from("<6f", data, 4 + boxes + i * 28)
        out += [[(x, y, z), (u, y, z), (u, v, z)], [(x, y, z), (u, v, z), (x, v, z)]]
    return out


def collision_surfaces(archive, names):
    out = {}
    for entry in archive.entries:
        if not entry.endswith(".col"):
            continue
        data, pos = archive.read(entry), 0
        while data[pos:pos+3] == b"COL":
            magic, size, raw = struct.unpack_from("<4sI22s", data, pos)
            name = raw.partition(b"\0")[0].decode("latin1").lower()
            if name in names and magic in (b"COL2", b"COL3"):
                out[name] = surfaces(data[pos:pos+size+8])
            pos += size + 8
    return out


class Ground:
    def __init__(self, objects, triangles):
        self.cells = defaultdict(list)
        for o in objects:
            (r, f, u), p = axes(o), o["pos"]
            for tri in triangles.get(o["model"], ()):
                a, b, c = ([p[k] + r[k]*v[0] + f[k]*v[1] + u[k]*v[2] for k in range(3)] for v in tri)
                d = (b[1]-c[1])*(a[0]-c[0]) + (c[0]-b[0])*(a[1]-c[1])
                if abs(d) < 1e-6:
                    continue
                xs, ys = zip(*(v[:2] for v in (a, b, c)))
                for i in range(math.floor(min(xs)/CELL_M), math.floor(max(xs)/CELL_M) + 1):
                    for j in range(math.floor(min(ys)/CELL_M), math.floor(max(ys)/CELL_M) + 1):
                        self.cells[i, j].append((a, b, c, d))

    def __call__(self, x, y, z):
        """Height of the highest surface below z, or None."""
        best = None
        for a, b, c, d in self.cells.get((math.floor(x/CELL_M), math.floor(y/CELL_M)), ()):
            u = ((b[1]-c[1])*(x-c[0]) + (c[0]-b[0])*(y-c[1])) / d
            v = ((c[1]-a[1])*(x-c[0]) + (a[0]-c[0])*(y-c[1])) / d
            if u >= 0 and v >= 0 and u + v <= 1:
                h = u*a[2] + v*b[2] + (1-u-v)*c[2]
                if h <= z and (best is None or h > best):
                    best = h
        return best


def upright(obj, part):
    """World centre, unit axis, half extents and top. Matches geometry::Upright."""
    x, y, z, hx, hy, hz, yaw = part[:7]
    (r, f, u), p = axes(obj), obj["pos"]
    at = [p[k] + r[k]*x + f[k]*y + u[k]*z for k in range(3)]
    co, si = math.cos(yaw), math.sin(yaw)
    ax, ay = [r[k]*co + f[k]*si for k in range(3)], [f[k]*co - r[k]*si for k in range(3)]
    n = math.hypot(*ax[:2])
    right = (ax[0]/n, ax[1]/n) if n > .001 else (1., 0.)

    def extent(axis):
        return sum(abs(axis[0]*v[0] + axis[1]*v[1])*h for v, h in ((ax, hx), (ay, hy), (u, hz)))
    height = abs(ax[2])*hx + abs(ay[2])*hy + abs(u[2])*hz
    return at, right, (extent(right), extent((-right[1], right[0]))), at[2] + height


def sides(obj, part, ground):
    """(low side, high side) of one solid. Matches MeasureSides in scenery.h."""
    at, right, half, top = upright(obj, part)
    directions = right, (-right[1], right[0])
    thin = [0, 1] if min(half) > .3 else [0 if half[0] < half[1] else 1]
    heights = []
    for i in thin:
        out, along, reach = directions[i], directions[1-i], half[1-i]
        for sign in (1, -1):
            found = []
            for s in (0,) if reach < .5 else (0, -.7*reach, .7*reach):
                d = sign * (half[i] + .2)
                z = ground(at[0] + out[0]*d + along[0]*s, at[1] + out[1]*d + along[1]*s, top + STEP_M)
                if z is not None:
                    found.append(max(0., top - z))
            if not found:
                return -1., -1.
            found.sort()
            heights.append(found[0 if reach < 1.5 else len(found)//2])
    return round(max(heights), 3), round(min(heights), 3)


def measure(objects, solids, triangles):
    """objects: distinct world.jsonl rows. solids: model -> parts."""
    buildings = [o for o in objects if o["type"] == 1]
    ground = Ground(buildings, triangles)
    return {height_key(o["model"], o["pos"]): [[0, [sides(o, part, ground) for part in solids[o["model"]]]]]
            for o in buildings if solids.get(o["model"])}


def add(files, instance):
    """files: name -> bytes of a case. Returns the new solids.json."""
    seen = {}
    for line in files["world.jsonl"].splitlines():
        for o in json.loads(line)["objects"]:
            seen.setdefault(height_key(o["model"], o["pos"]), o)
    data = json.loads(files["solids.json"])
    solids = {int(k): v for k, v in data["models"].items()}
    names = model_names(instance)
    with (instance / "models/gta3.img").open("rb") as stream:
        by_name = collision_surfaces(Archive(stream), {names.get(o["model"]) for o in seen.values()})
    data["heights"] = measure(seen.values(), solids, {m: by_name.get(names.get(m), ()) for m in
                                                      {o["model"] for o in seen.values()}})
    return (json.dumps(data, allow_nan=False, separators=(",", ":")) + "\n").encode()


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("case", type=Path, nargs="+")
    parser.add_argument("--instance", type=Path, required=True)
    args = parser.parse_args()
    for case in args.case:
        if case.is_dir():
            files = {n: (case / n).read_bytes() for n in ("world.jsonl", "solids.json")}
            (case / "solids.json").write_bytes(add(files, args.instance))
        else:
            with ZipFile(case) as archive:
                files = {n: archive.read(n) for n in archive.namelist()}
            files["solids.json"] = add(files, args.instance)
            temp = case.with_suffix(".tmp")
            with ZipFile(temp, "w", ZIP_LZMA) as archive:
                for name, value in files.items():
                    archive.writestr(name, value)
            temp.replace(case)
        print(case)


if __name__ == "__main__":
    main()
