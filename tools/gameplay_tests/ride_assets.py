"""Read classic SA vehicle wheel frames and navigation links from the recorded instance."""
import math
import struct
from pathlib import Path


class Archive:
    def __init__(self, stream):
        self.stream = stream
        magic, count = struct.unpack("<4sI", stream.read(8))
        if magic != b"VER2":
            raise ValueError("expected a GTA SA IMG v2 archive")
        self.entries = {name.split(b"\0")[0].decode("latin1").lower(): (offset * 2048, (size or stored) * 2048)
                        for offset, size, stored, name in struct.iter_unpack("<IHH24s", stream.read(count * 32))}

    def read(self, name):
        offset, size = self.entries[name]
        self.stream.seek(offset)
        return self.stream.read(size)


def clip(points, axis, limit, sign):
    """The part of a polygon on one side of an axis-aligned plane."""
    out = []
    for p, q in zip(points, points[1:] + points[:1]):
        dp, dq = sign*(p[axis]-limit), sign*(q[axis]-limit)
        if dp >= 0:
            out.append(p)
        if dp*dq < 0:
            t = dp/(dp-dq)
            out.append(tuple(u+(v-u)*t for u, v in zip(p, q)))
    return out


def solid_parts(data):
    """Local center, half extents and yaw of upright collision proxies (SA COL2/3)."""
    ns, nb, nf, _, _, _, spheres, boxes, _, vertices, faces, _ = struct.unpack_from("<HHHBB7I", data, 72)
    parts = set()
    # File offsets are relative to the size field, four bytes after the magic.
    for i in range(ns):
        x, y, z, r = struct.unpack_from("<4f", data, 4 + spheres + i * 20)
        parts.add((x, y, z, r, r, r, 0))
    for i in range(nb):
        x, y, z, u, v, w = struct.unpack_from("<6f", data, 4 + boxes + i * 28)
        parts.add(((x+u)/2, (y+v)/2, (z+w)/2, (u-x)/2, (v-y)/2, (w-z)/2, 0))
    for i in range(nf):
        indices = struct.unpack_from("<3H", data, 4 + faces + i * 8)
        pts = [tuple(q / 128 for q in struct.unpack_from("<3h", data, 4 + vertices + j * 6)) for j in indices]
        lo, hi = min(p[2] for p in pts), max(p[2] for p in pts)
        if hi - lo < .25:
            continue
        # Bound steep faces along their longest horizontal edge. Exclude road
        # surfaces and shallow slopes; the model-wide box can span a whole block.
        edge = max(range(3), key=lambda j: math.dist(pts[j][:2], pts[(j+1) % 3][:2]))
        a, b, c = pts[edge], pts[(edge+1) % 3], pts[(edge+2) % 3]
        if a > b:
            a, b = b, a
        length = math.dist(a[:2], b[:2])
        if length < .01:
            continue
        dx, dy = (b[0]-a[0])/length, (b[1]-a[1])/length
        # Match geometry::WallParts: remove the grade along the edge
        # before measuring the height of a curb or wall across it.
        along = ((c[0]-a[0])*dx + (c[1]-a[1])*dy) / length
        rise = abs(c[2]-a[2]-along*(b[2]-a[2]))
        side = (c[1]-a[1])*dx - (c[0]-a[0])*dy
        if rise < .25 or abs(side) > .6 * rise:
            continue
        # Bound the face in the axes of its contour lines.
        u, v = [b[k]-a[k] for k in range(3)], [c[k]-a[k] for k in range(3)]
        nx, ny = u[1]*v[2]-u[2]*v[1], u[2]*v[0]-u[0]*v[2]
        scale = max(1e-6, math.hypot(nx, ny))
        cx, cy = -ny/scale, nx/scale
        if cx*dx + cy*dy < 0:
            cx, cy = -cx, -cy
        yaw = math.atan2(cy, cx)
        face = [((p[0]-a[0])*cx+(p[1]-a[1])*cy, (p[1]-a[1])*cx-(p[0]-a[0])*cy, p[2]) for p in (a, b, c)]

        def box(points):
            if not points:
                return
            low, high = [min(q) for q in zip(*points)], [max(q) for q in zip(*points)]
            if high[2]-low[2] < 1e-4:
                return
            x, y = (low[0]+high[0])/2, (low[1]+high[1])/2
            parts.add((a[0]+cx*x-cy*y, a[1]+cy*x+cx*y, (low[2]+high[2])/2, max(.025, (high[0]-low[0])/2),
                       max(.025, (high[1]-low[1])/2), (high[2]-low[2])/2, yaw))

        if hi-lo <= 2:
            count = min(8, max(1, math.ceil((hi-lo-rise-.01)/.1)))
            first, last = min(p[0] for p in face), max(p[0] for p in face)
            for i in range(count):
                begin, end = first+(last-first)*i/count, first+(last-first)*(i+1)/count
                box(face if count == 1 else clip(clip(face, 0, begin, 1), 0, end, -1))
        elif abs(side) <= .5:
            box(face)
        else:
            top = hi
            while top > lo:
                bottom = max(lo, top - (.5 if hi-top < 2 else 2))
                box(clip(clip(face, 2, top, -1), 2, bottom, 1))
                top = bottom
    return sorted(parts)


def collision_parts(archive, models):
    wanted = {m["name"]: key for key, m in models.items() if m.get("name") and "subclass" not in m}
    result = {}
    for entry in archive.entries:
        if not entry.endswith(".col"):
            continue
        data = archive.read(entry)
        pos = 0
        while data[pos:pos+3] == b"COL":
            magic, size, raw = struct.unpack_from("<4sI22s", data, pos)
            end = pos + size + 8
            if end > len(data):
                raise ValueError(f"truncated collision model in {entry}")
            name = raw.partition(b"\0")[0].decode("latin1").lower()
            if name in wanted and magic in (b"COL2", b"COL3"):
                result[wanted[name]] = solid_parts(data[pos:end])
            pos = end
    return result


def chunks(data, start, end):
    while start + 12 <= end:
        kind, length = struct.unpack_from("<II", data, start)
        start += 12
        if start + length > end:
            raise ValueError("truncated RenderWare chunk")
        yield kind, start, start + length
        start += length


def wheels(data):
    """Transform named wheel dummies through the DFF frame hierarchy into model space."""
    kind, start, end = next(chunks(data, 0, len(data)), (None, 0, 0))
    if kind != 0x10:
        return {}
    for kind, a, b in chunks(data, start, end):
        if kind != 0x0E:  # Frame List
            continue
        header, *extensions = chunks(data, a, b)
        matrices = list(struct.iter_unpack("<12fiI", data[header[1] + 4:header[2]]))
        result = {}
        for index, (_, lo, hi) in enumerate(extensions):
            name = next((data[u:v].rstrip(b"\0").decode("latin1") for tag, u, v in chunks(data, lo, hi)
                         if tag == 0x253F2FE), "")
            if not name.startswith("wheel_"):
                continue
            p = [0., 0., 0.]
            seen = set()
            while index >= 0:
                if index >= len(matrices) or index in seen:
                    raise ValueError("invalid DFF parent")
                seen.add(index)
                m = matrices[index]
                p = [m[9 + r] + sum(p[k] * m[3 * k + r] for k in range(3)) for r in range(3)]
                index = m[12]
            result[name] = p
        return result
    return {}


def model_names(instance):
    names = {}
    for path in (instance / "data").rglob("*.ide"):
        section = ""
        for line in path.read_text(encoding="latin1").splitlines():
            fields = line.partition("#")[0].strip().split(",")
            if len(fields) == 1 and fields[0]:
                section = fields[0].lower()
            if section in ("cars", "peds", "objs", "tobj", "anim") and len(fields) > 1 and fields[0].isdigit():
                names[int(fields[0])] = fields[1].strip().lower()
    return names


# VehicleNames[162..174] at 0x8D3978. The game selects these by handling
# ID, so a custom IDE mapping must follow the handling name, not model ID.
BIKE_HANDLING = {"BIKE", "MOPED", "DIRTBIKE", "FCR900", "NRG500", "HPV1000", "BF400",
                 "WAYFARER", "QUADBIKE", "BMX", "CHOPPERB", "MTB", "FREEWAY"}


def handling_profiles(instance):
    """Recreate only the converted handling/transmission fields used by the replay model."""
    instance = Path(instance)
    if instance.name.lower() == "data":
        data_dir = instance
    else:
        data_dir = instance / "data"

    handling_ids = {}
    for path in data_dir.rglob("*.ide"):
        section = ""
        for line in path.read_text(encoding="latin1").splitlines():
            fields = line.partition("#")[0].strip().split(",")
            if len(fields) == 1 and fields[0]:
                section = fields[0].lower()
            elif section == "cars" and len(fields) > 4 and fields[0].strip().isdigit():
                handling_ids[int(fields[0].strip())] = fields[4].strip().upper()

    data = {}
    for path in data_dir.rglob("handling.cfg"):
        for line in path.read_text(encoding="latin1").splitlines():
            line = line.partition(";")[0].strip()
            if not line:
                continue
            fields = line.split()
            if len(fields) < 21 or fields[0].startswith(("!", "$", "%", "^")):
                continue
            data[fields[0].upper()] = fields

    result = {}
    for model, handling_id in handling_ids.items():
        fields = data.get(handling_id)
        if not fields:
            continue
        try:
            drag = float(fields[3])
            traction, traction_loss, traction_bias = map(float, fields[8:11])
            gears = int(fields[11])
            maximum = float(fields[12])
            engine_raw = float(fields[13])
            inertia = float(fields[14])
            drive = ord(fields[15].upper())
            brake_raw = float(fields[17])
            brake_bias = float(fields[18])
            steering_lock = float(fields[20])
            handling_flags = int(fields[32], 16) if len(fields) > 32 else 0
        except (ValueError, IndexError):
            continue
        if not (1 <= gears <= 5 and drive in (ord("F"), ord("R"), ord("4"))):
            continue

        # Match cHandlingDataMgr::ConvertDataToGameUnits (gta-reversed,
        # cHandlingDataMgr.cpp: 0x6F5080) and cTransmission::InitGearRatios.
        # InitFromData applies *0.4; ConvertDataToGameUnits then scales by
        # 1/2500 and divides by 2 for F/R or 4 for AWD. Runtime snapshots read
        # this already-converted per-wheel coefficient directly.
        engine_acceleration_before_drive_split = engine_raw * .4 / 2500.
        maximum_velocity = maximum * (.277778 / 50.)
        # ConvertDataToGameUnits uses the unsplit value to derive the top-speed
        # cap, then divides engine acceleration for the drive layout afterward.
        engine_limit = engine_acceleration_before_drive_split / 6.
        engine_acceleration = engine_acceleration_before_drive_split / (4. if drive == ord("4") else 2.)
        flat = maximum_velocity
        for _ in range(20000):
            flat -= .01
            if flat <= 0:
                break
            if drag >= .01:
                if flat * flat * (drag / 2.) / 1000. <= engine_limit:
                    break
            else:
                reciprocal = 1. / (flat * flat * drag + 1.)
                if (reciprocal - 1.) * -flat <= engine_limit:
                    break
        # 0x6F5161 and 0x6F5184 reload the configured speed.
        if handling_id == "RCBANDIT":
            gear_max_velocity, reverse_velocity = maximum_velocity, -maximum_velocity
        elif handling_flags & (1 << 24):
            gear_max_velocity = maximum_velocity
            reverse_velocity = min(-maximum_velocity / 1.2 / 4., -.2)
        else:
            gear_max_velocity = flat * 1.2
            reverse_velocity = -.05 if handling_id in BIKE_HANDLING else min(-flat * .3, -.2)
        # 0x6D0460 clears all six slots. Reverse is written at 0x6D0518,
        # AFTER first gear's upshift and second gear's downshift are computed.
        gear_data = [(0., 0., 0.)]
        average_half = .5 * gear_max_velocity / gears
        max_gear_velocity = gear_max_velocity - average_half
        change_down = -.01
        for gear in range(1, gears + 1):
            current = gear * max_gear_velocity / gears + average_half
            previous = gear_data[-1][0]
            difference = current - previous
            change_up = gear_max_velocity if gear >= gears else .6667 * difference + previous
            gear_data.append((current, change_up, change_down))
            change_down = .42 * difference + previous
        gear_data[0] = (reverse_velocity, -.01, reverse_velocity)
        gear_data += [(0., 0., 0.)] * (6 - len(gear_data))
        result[model] = dict(
            drag_multiplier=drag, engine_acceleration=engine_acceleration, engine_inertia=inertia,
            max_velocity_mps=gear_max_velocity * 50., max_reverse_velocity_mps=reverse_velocity * 50.,
            brake_coefficient=brake_raw / 2500., max_braking_mps2=brake_raw * 4.,
            brake_bias=brake_bias, traction_multiplier=traction, traction_loss=traction_loss,
            traction_bias=traction_bias, drive_type=drive, gear_count=gears,
            boost_multiplier=5 if handling_flags & 1 else 4 if handling_flags & 2 else 3,
            npc_neutral_handling=bool(handling_flags & 8),
            steering_lock_deg=steering_lock, transmission_gears=[tuple(g * 50. for g in gear)
                                                                  for gear in gear_data])
    return result


def profile(row, names, archive):
    name = names.get(row["model"])
    result = dict(row, name=name)
    if row["bounds"]:
        lo, hi = row["bounds"]
        width, length, height = (b - a for a, b in zip(lo, hi))
        result.update(width_m=width, length_m=length, height_m=height)
    if "subclass" not in row:
        return result
    result.update(wheelbase_m=None, estimated_radius_m=None, max_braking_mps2=None, max_lateral_mps2=None)
    if not name or name + ".dff" not in archive.entries:
        return result
    locations = wheels(archive.read(name + ".dff"))
    result["wheel_positions"] = locations
    front = [p[1] for n, p in locations.items() if n in ("wheel_rf_dummy", "wheel_lf_dummy", "wheel_front")]
    rear = [p[1] for n, p in locations.items() if n in ("wheel_rb_dummy", "wheel_lb_dummy", "wheel_rear")]
    if front and rear:
        span = sum(front) / len(front) - sum(rear) / len(rear)
        if span > 0:
            result["wheelbase_m"] = span
            lock = row.get("steering_lock_deg", 0)
            if 0 < lock < 90 and len(locations) == 4:
                result["estimated_radius_m"] = span / math.tan(math.radians(lock))
    return result


def lane_geometry(raw, source, target):
    """Native traffic anchors, not pavement boundaries. Link direction points to its stored endpoint."""
    x, y, area, node, dx, dy, width, counts, flags, extra = raw
    endpoint = area | node << 16
    if endpoint not in (source, target) or not counts & 63 or not (dx or dy):
        return None
    sign = 1 if endpoint == target else -1
    dx, dy = sign * dx / 100, sign * dy / 100
    forward, opposite = counts & 7, (counts >> 3) & 7
    if sign < 0:
        forward, opposite = opposite, forward
    # 1.0 US 44DB00, 42EA0D..42EAF9: offset in lane units, then scale by 5.4.
    base = .5 + width / 86.4 if forward and opposite else .5 - .5 * (forward + opposite)
    lanes = []
    for direction, count in ((1, forward), (-1, opposite)):
        for i in range(count):
            offset = direction * (base + i) * 5.4
            lanes.append(dict(index=i, direction=direction, offset_m=offset,
                              center_xy=[x / 8 + dy * offset, y / 8 - dx * offset]))
    return dict(anchor_xy=[x / 8, y / 8], direction_xy=[dx, dy], forward=forward, opposite=opposite,
                width_byte=width, raw_flags=[counts, flags, extra], lanes=lanes)


class Roads:
    def __init__(self, archive):
        self.areas = [archive.read(f"nodes{i}.dat") for i in range(64)]

    def link(self, nav):
        block, offset = self.areas[nav >> 10], nav & 1023
        total, _, _, size = struct.unpack_from("<4I", block)
        if offset < size:
            return struct.unpack_from("<hhHHbbBBBB", block, 20 + total * 28 + offset * 14)
        return None

    def node(self, address):
        data = self.areas[address & 0xffff]
        count, vehicle_count, _, nav_count, link_count = struct.unpack_from("<5I", data)
        index = address >> 16
        if index >= vehicle_count:
            raise ValueError(f"unknown road node {address}")
        pos = 20 + 28 * index
        xyz = [c / 8 for c in struct.unpack_from("<3h", data, pos + 8)]
        first, = struct.unpack_from("<h", data, pos + 16)
        flags, = struct.unpack_from("<I", data, pos + 24)
        links = 20 + 28 * count + 14 * nav_count
        # 192 reserved CNodeAddress entries separate the node and navigation link arrays.
        nav_links = links + (link_count + 192) * 4
        exits = []
        for k in range(first, first + (flags & 15)):
            if not 0 <= k < link_count:
                raise ValueError(f"bad road link at {address}")
            area, node = struct.unpack_from("<HH", data, links + 4 * k)
            target = area | node << 16
            dest = [c / 8 for c in struct.unpack_from("<3h", self.areas[area], 28 + node * 28)]
            nav, = struct.unpack_from("<H", data, nav_links + 2 * k)
            raw = self.link(nav)
            geometry = lane_geometry(raw, address, target) if raw else None
            exits.append(dict(to=target, pos=dest, length_m=math.dist(xyz, dest), link=nav, navigation=geometry))
        level = (flags >> 12) & 3
        return dict(id=address, pos=xyz, asset_flags=flags, traffic_level=level,
                    class_hint={1: "street", 2: "highway"}.get(level), speed_limit_mps=None,
                    road_width_m=None, exits=exits)


def stop_lines(archive):
    """Every traffic light on the map as ((x, y, z), direction of travel, light), see StopLine in world_snapshot.h."""
    out, areas = [], Roads(archive).areas
    for data in areas:
        total, _, _, count = struct.unpack_from("<4I", data)
        for i in range(count):
            x, y, area, node, dx, dy, _, lanes, flags, _ = struct.unpack_from(
                "<hhHHbbBBBB", data, 20 + total * 28 + i * 14)
            size = math.hypot(dx, dy)
            if flags & 3 and size:
                # Bit 6 tells which way the light applies (1.0 US 0x49D610).
                size *= 1 if lanes & 64 else -1
                z, = struct.unpack_from("<h", areas[area], 20 + 28 * node + 12)
                out.append(((x / 8, y / 8, z / 8), (dx / size, dy / size), flags & 3))
    return out
