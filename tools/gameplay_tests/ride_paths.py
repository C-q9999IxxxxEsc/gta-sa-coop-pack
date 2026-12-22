"""Transport immutable snapshots to an optimized native generator for offline experiments."""
from base64 import b64encode
from contextlib import contextmanager
from dataclasses import dataclass
import math
from pathlib import Path
import struct
import subprocess

from .ride_model import WorldSnapshot
from .ride_packet import RidePacket


@dataclass(frozen=True)
class Overrides:
    # Absent fields use the defaults from path_generation.h.
    preview_seconds: float | None = None
    min_preview_m: float | None = None
    max_preview_m: float | None = None
    spacing_m: float | None = None
    steer_rate_rad_s: float | None = None
    turn_degrees: tuple[float | None, ...] = (None,) * 4
    shift_degrees: tuple[float | None, ...] = (None,) * 2
    avoid_degrees: float | None = None
    clearance_m: float | None = None
    roadside_m: float | None = None
    local_preview_m: float | None = None

    def values(self):
        if len(self.turn_degrees) != 4 or len(self.shift_degrees) != 2:
            raise ValueError("expected four turn angles and two shift angles")
        angles = (*self.turn_degrees, *self.shift_degrees, self.avoid_degrees)
        if any(a is not None and a > 180 for a in angles):
            raise ValueError("angles cannot exceed 180 degrees")
        values = (self.preview_seconds, self.min_preview_m, self.max_preview_m, self.spacing_m,
                  self.steer_rate_rad_s, *angles, self.clearance_m)
        if any(v is not None and (not math.isfinite(v) or v <= 0) for v in (*values, self.local_preview_m)):
            raise ValueError("generation parameters must be finite and positive")
        if self.roadside_m is not None and not 0 <= self.roadside_m <= 20:
            raise ValueError("roadside_m must be in [0, 20]")
        if self.spacing_m is not None and not .05 <= self.spacing_m <= 5:
            raise ValueError("spacing_m must be in [0.05, 5]")
        if (self.min_preview_m or 30) > (self.max_preview_m or 120) or (self.max_preview_m or 120) > 500:
            raise ValueError("expected min_preview_m <= max_preview_m <= 500")
        return (*values, self.roadside_m, self.local_preview_m)


def encode(s: WorldSnapshot, config=Overrides(), *, local=False):
    packet = RidePacket()
    packet.put("I?", 6, local)
    for value in config.values():
        packet.optional(value, "f")
    packet.world(s, solids=local)
    return packet.finish()


@dataclass(frozen=True)
class Candidate:
    family: int
    maneuver: int
    offset: float
    peak: float
    fixed_gap: float
    traffic_gap: float
    occupied: bool
    samples: bytes  # float32 XYZ, heading, signed curvature, distance

    def points(self):
        return struct.iter_unpack("<6f", self.samples)

    def overlay(self, origin):
        # Compact only the plan view; native samples remain available at full precision.
        xyh = bytearray()
        for x, y, _, heading, _, distance in self.points():
            xyh.extend(struct.pack("<3h", round((x-origin.x)*50), round((y-origin.y)*50), round(heading*10000)))
        common = dict(peak=self.peak, length=distance, xyh=b64encode(xyh).decode())
        family = ("lane", "straighten", "turn", "shift", "avoid", "follow", "bypass", "stop")[self.family]
        if self.family >= 5:
            common.update(offset=self.offset, fixedGap=self.fixed_gap, trafficGap=self.traffic_gap,
                          occupied=self.occupied)
        return dict(id=f"{family}:{self.maneuver}", family=family, maneuver=self.maneuver, **common)


@contextmanager
def generator(source: Path | None = None):
    """Swap in any .cpp implementing GeneratePaths. Compile once per experiment."""
    from . import native
    mod = native.ROOT / "modpack/mods/self-driving"
    implementation = source.resolve() if source else mod / "path_generation.cpp"
    binary = native.compile_cached("ride_paths" + ("_comparison" if source else ""),
                                   [native.HERE / "ride_paths.cpp", implementation, mod / "local_paths.cpp"],
                                   [mod], optimized=True)
    with subprocess.Popen([binary], stdin=subprocess.PIPE, stdout=subprocess.PIPE) as proc:
        def read(fmt):
            raw = proc.stdout.read(struct.calcsize("<" + fmt))
            if len(raw) != struct.calcsize("<" + fmt):
                raise RuntimeError("native path generator closed the pipe")
            return struct.unpack("<" + fmt, raw)

        def generate(snapshot, config=Overrides(), *, local=False):
            proc.stdin.write(encode(snapshot, config, local=local))
            proc.stdin.flush()
            frame, micros, count = read("IfI")
            if frame != snapshot.frame:
                raise RuntimeError("native path response out of order")
            paths = []
            for _ in range(count):
                *fields, n = read("2i4f?I")
                samples = proc.stdout.read(24*n)
                if n < 2 or len(samples) != 24*n:
                    raise RuntimeError("incomplete path")
                paths.append(Candidate(*fields, samples))
            if local:
                nodes, edges, obstacles = read("3I")
                debug = dict(nodes=[(round(x, 2), round(y, 2), status) for x, y, status in
                                    (read("ffi") for _ in range(nodes))],
                             edges=[read("3i") for _ in range(edges)],
                             solids=[tuple(round(n, 3) for n in (x, y, w, h, angle))
                                     for x, y, _, w, h, _, angle in (read("7f") for _ in range(obstacles))])
                return tuple(paths), micros, debug
            return tuple(paths), micros

        yield generate
