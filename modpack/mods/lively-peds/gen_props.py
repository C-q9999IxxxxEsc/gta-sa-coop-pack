#!/usr/bin/env python3
"""Reproducible clean-room RenderWare 3.6 (GTA SA 1.0 US) prop generator for LivelyPeds.

Generates:
  - lp_umbrella.dff : low-poly handheld rain umbrella (1.12 m canopy diameter, 0.98 m shaft,
                      grip at origin z=0, double-sided canopy so visible from above and below)
  - lp_umbrella.txd : matching 32x32 D3D9 BGRA8888 texture dictionary (lp_umb_canopy, lp_umb_shaft)
  - lively_peds.ide : ModLoader IDE registration (model ID 19890 -> lp_umbrella)

Zero third-party assets. Uses only Python stdlib.
"""
import math
import pathlib
import struct

RW_VER = 0x1803FFFF  # RenderWare 3.6.0.3 (GTA San Andreas)


def rw_chunk(chunk_type, payload):
    return struct.pack("<III", chunk_type, len(payload), RW_VER) + payload


def pad_cstr(text, length):
    raw = text.encode("ascii")[: length - 1]
    return raw + b"\x00" * (length - len(raw))


def build_umbrella_geometry():
    verts = []    # (x, y, z)
    norms = []    # (nx, ny, nz)
    uvs = []      # (u, v)
    colors = []   # (r, g, b, a)
    tris = []     # (v1, v2, v3, mat_id)

    def add_v(pos, nrm, uv, col):
        idx = len(verts)
        verts.append(pos)
        nx, ny, nz = nrm
        ln = math.sqrt(nx * nx + ny * ny + nz * nz)
        norms.append((nx / ln, ny / ln, nz / ln) if ln > 1e-6 else (0.0, 0.0, 1.0))
        uvs.append(uv)
        colors.append(col)
        return idx

    # ---- Material 0: 10-panel domed canopy (double-sided so visible from below too) ----
    panels = 10
    rings = [
        (0.00, 0.92, 0.0, 0.0, 1.0),   # apex
        (0.34, 0.86, 0.35, 0.0, 0.93), # mid rib
        (0.56, 0.72, 0.65, 0.0, 0.76), # outer rim
    ]
    canopy_col = (52, 68, 96, 255)
    for side in (1.0, -1.0):  # top (+1) and underside (-1)
        apex = add_v((0.0, 0.0, rings[0][1]), (0.0, 0.0, side), (0.5, 0.0), canopy_col)
        mid_ring = []
        rim_ring = []
        for i in range(panels):
            ang = 2.0 * math.pi * i / panels
            ca, sa = math.cos(ang), math.sin(ang)
            u = i / panels
            mid_ring.append(add_v(
                (rings[1][0] * ca, rings[1][0] * sa, rings[1][1]),
                (rings[1][2] * ca * side, rings[1][2] * sa * side, rings[1][4] * side),
                (u, 0.5), canopy_col,
            ))
            rim_ring.append(add_v(
                (rings[2][0] * ca, rings[2][0] * sa, rings[2][1]),
                (rings[2][2] * ca * side, rings[2][2] * sa * side, rings[2][4] * side),
                (u, 1.0), canopy_col,
            ))
        for i in range(panels):
            j = (i + 1) % panels
            if side > 0:
                tris.append((apex, mid_ring[i], mid_ring[j], 0))
                tris.append((mid_ring[i], rim_ring[i], rim_ring[j], 0))
                tris.append((mid_ring[i], rim_ring[j], mid_ring[j], 0))
            else:
                tris.append((apex, mid_ring[j], mid_ring[i], 0))
                tris.append((mid_ring[i], rim_ring[j], rim_ring[i], 0))
                tris.append((mid_ring[i], mid_ring[j], rim_ring[j], 0))

    # ---- Material 1: shaft (z=-0.08..+0.98) + grip collar ----
    segs = 8
    shaft_col = (72, 54, 42, 255)
    def add_cylinder(z0, z1, r0, r1, col):
        bot, top = [], []
        for i in range(segs):
            ang = 2.0 * math.pi * i / segs
            ca, sa = math.cos(ang), math.sin(ang)
            bot.append(add_v((r0 * ca, r0 * sa, z0), (ca, sa, 0.0), (i / segs, 0.0), col))
            top.append(add_v((r1 * ca, r1 * sa, z1), (ca, sa, 0.0), (i / segs, 1.0), col))
        for i in range(segs):
            j = (i + 1) % segs
            tris.append((bot[i], bot[j], top[j], 1))
            tris.append((bot[i], top[j], top[i], 1))

    add_cylinder(-0.10, 0.06, 0.018, 0.018, (48, 34, 24, 255))  # handle grip around z=0
    add_cylinder(0.06, 0.92, 0.011, 0.010, shaft_col)           # main vertical shaft
    add_cylinder(0.92, 0.98, 0.010, 0.004, (140, 145, 155, 255))# metal tip ferrule

    return verts, norms, uvs, colors, tris


def build_dff():
    verts, norms, uvs, colors, tris = build_umbrella_geometry()
    nv, nt = len(verts), len(tris)

    # Bounding sphere
    cx = sum(v[0] for v in verts) / nv
    cy = sum(v[1] for v in verts) / nv
    cz = sum(v[2] for v in verts) / nv
    rad = max(math.sqrt((v[0] - cx) ** 2 + (v[1] - cy) ** 2 + (v[2] - cz) ** 2) for v in verts)

    # Geometry struct (flags = POSITIONS|TEXTURED|PRELIT|NORMALS|LIGHT|MODULATE + 1 texcoord set)
    flags = 0x0001007E
    gs = bytearray()
    gs += struct.pack("<IIII", flags, nt, nv, 1)
    for r, g, b, a in colors:
        gs += struct.pack("<BBBB", r, g, b, a)
    for u, v in uvs:
        gs += struct.pack("<ff", u, v)
    # RenderWare triangle layout: (v2, v1, matId, v3)
    for v1, v2, v3, mat in tris:
        gs += struct.pack("<HHHH", v2, v1, mat, v3)
    gs += struct.pack("<ffffII", cx, cy, cz, rad, 1, 1)
    for x, y, z in verts:
        gs += struct.pack("<fff", x, y, z)
    for nx, ny, nz in norms:
        gs += struct.pack("<fff", nx, ny, nz)

    def make_material(rgba, tex_name):
        mat_struct = struct.pack("<IBBBBIIfff", 0, rgba[0], rgba[1], rgba[2], rgba[3], 0, 1, 1.0, 0.15, 1.0)
        tex_struct = struct.pack("<HH", 0x1106, 0)  # LINEAR_MIP_LINEAR + WRAP
        tex_chunk = rw_chunk(0x06, rw_chunk(0x01, tex_struct) +
                             rw_chunk(0x02, tex_name.encode("ascii") + b"\x00") +
                             rw_chunk(0x02, b"\x00") + rw_chunk(0x03, b""))
        return rw_chunk(0x07, rw_chunk(0x01, mat_struct) + tex_chunk + rw_chunk(0x03, b""))

    mat_list = rw_chunk(0x08, rw_chunk(0x01, struct.pack("<Iii", 2, -1, -1)) +
                        make_material((255, 255, 255, 255), "lp_umb_canopy") +
                        make_material((255, 255, 255, 255), "lp_umb_shaft"))

    # BinMesh PLG (0x050E)
    splits = {0: [], 1: []}
    for v1, v2, v3, mat in tris:
        splits[mat].extend((v1, v2, v3))
    bm = bytearray(struct.pack("<III", 0, 2, nt * 3))
    for mat in (0, 1):
        idxs = splits[mat]
        bm += struct.pack("<II", len(idxs), mat)
        for idx in idxs:
            bm += struct.pack("<I", idx)
    geom_ext = rw_chunk(0x03, rw_chunk(0x050E, bytes(bm)))

    geom = rw_chunk(0x0F, rw_chunk(0x01, bytes(gs)) + mat_list + geom_ext)
    geom_list = rw_chunk(0x1A, rw_chunk(0x01, struct.pack("<I", 1)) + geom)

    # FrameList (1 identity frame)
    frame_struct = struct.pack("<I12fiI", 1,
                               1.0, 0.0, 0.0,
                               0.0, 1.0, 0.0,
                               0.0, 0.0, 1.0,
                               0.0, 0.0, 0.0,
                               -1, 0)
    frame_ext = rw_chunk(0x03, rw_chunk(0x0253F2FE, b"lp_umbrella"))
    frame_list = rw_chunk(0x0E, rw_chunk(0x01, frame_struct) + frame_ext)

    # Atomic
    atomic = rw_chunk(0x14, rw_chunk(0x01, struct.pack("<IIII", 0, 0, 5, 0)) + rw_chunk(0x03, b""))

    # Clump
    clump_struct = rw_chunk(0x01, struct.pack("<III", 1, 0, 0))
    return rw_chunk(0x10, clump_struct + frame_list + geom_list + atomic + rw_chunk(0x03, b""))


def build_texture_native(name, width, height, pixel_fn):
    pixels = bytearray()
    for y in range(height):
        for x in range(width):
            r, g, b, a = pixel_fn(x, y)
            pixels += struct.pack("<BBBB", b, g, r, a)  # D3DFMT_A8R8G8B8 (BGRA)
    hdr = struct.pack(
        "<II32s32sIIHHBBBB",
        9,             # platformId = D3D9 (GTA SA)
        0x00001106,    # filterMode + u/v addressing
        pad_cstr(name, 32),
        pad_cstr("", 32),
        0x00000500,    # rasterFormat = FORMAT_8888
        21,            # D3DFMT_A8R8G8B8
        width,
        height,
        32,            # depth
        1,             # numLevels
        4,             # rasterType = TEXTURE
        0,             # alpha=0, cube=0, autoMip=0, compressed=0
    )
    body = hdr + struct.pack("<I", len(pixels)) + bytes(pixels)
    return rw_chunk(0x15, rw_chunk(0x01, body) + rw_chunk(0x03, b""))


def build_txd():
    def canopy_px(x, y):
        # Dark slate-navy rain fabric with subtle panel seam lines
        seam = 12 if (x % 8 == 0) else 0
        weave = 4 if ((x + y) & 1) else 0
        return (44 - seam + weave, 58 - seam + weave, 84 - seam + weave, 255)

    def shaft_px(x, y):
        grain = 6 if (y % 4 == 0) else 0
        return (68 + grain, 50 + grain, 38 + grain, 255)

    t1 = build_texture_native("lp_umb_canopy", 32, 32, canopy_px)
    t2 = build_texture_native("lp_umb_shaft", 32, 32, shaft_px)
    return rw_chunk(0x16, rw_chunk(0x01, struct.pack("<HH", 2, 0)) + t1 + t2 + rw_chunk(0x03, b""))


def generate(out_dir):
    out_dir.mkdir(parents=True, exist_ok=True)
    dff = build_dff()
    txd = build_txd()
    (out_dir / "lp_umbrella.dff").write_bytes(dff)
    (out_dir / "lp_umbrella.txd").write_bytes(txd)
    (out_dir / "lively_peds.ide").write_text("objs\n19890, lp_umbrella, lp_umbrella, 50, 0\nend\n", encoding="ascii")
    return len(dff), len(txd)


if __name__ == "__main__":
    out = pathlib.Path(__file__).resolve().parent / "props"
    nd, nt = generate(out)
    print(f"Wrote {out} (lp_umbrella.dff={nd}B, lp_umbrella.txd={nt}B, lively_peds.ide)")
