#!/usr/bin/env python3
"""Reproducible clean-room generator for LivelyPeds custom GTA SA ANP3 animations (lively_peds.ifp).

Generates five original quaternion-keyframe clips in ANP3 compressed format (flags=1, type=3):
  1. lp_carry_bag   (1.0 s,  4 right-arm bones): natural one-handed bag/briefcase carry overlay.
  2. lp_sweep_loop  (2.0 s, 12 upper-body/arm bones): back-and-forth sweeping/mopping with CJ_MOP.
  3. lp_rain_shield (1.2 s,  4 right-arm bones): right forearm raised to shield brow in rain.
  4. lp_phone_check (3.2 s,  6 head/right-arm bones): checking/holding cellphone (model 330).
  5. lp_work_dig    (2.2 s, 12 upper-body/arm bones): steady maintenance/shovel work with CJ_SHOVEL.

Zero third-party assets. Uses only Python stdlib.
"""
import math
import pathlib
import struct

BLOCK_NAME = "C_LIVELY_PEDS"


def q_norm(q):
    x, y, z, w = q
    n = math.sqrt(x * x + y * y + z * z + w * w)
    return (x / n, y / n, z / n, w / n) if n > 1e-8 else (0.0, 0.0, 0.0, 1.0)


def q_mul(a, b):
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return q_norm((
        aw * bx + ax * bw + ay * bz - az * by,
        aw * by - ax * bz + ay * bw + az * bx,
        aw * bz + ax * by - ay * bx + az * bw,
        aw * bw - ax * bx - ay * by - az * bz,
    ))


def q_axis(ax, ay, az, deg):
    rad = math.radians(deg) * 0.5
    s = math.sin(rad)
    n = math.sqrt(ax * ax + ay * ay + az * az)
    if n < 1e-8:
        return (0.0, 0.0, 0.0, 1.0)
    return q_norm((ax / n * s, ay / n * s, az / n * s, math.cos(rad)))


def q_euler(rx_deg, ry_deg, rz_deg):
    return q_mul(q_mul(q_axis(0, 0, 1, rz_deg), q_axis(0, 1, 0, ry_deg)), q_axis(1, 0, 0, rx_deg))


def pack_cstr(text, length=24):
    raw = text.encode("ascii")[: length - 1]
    return raw + b"\x00" * (length - len(raw))


def pack_keyframe_type3(q, time_s):
    x, y, z, w = q_norm(q)
    clamp = lambda v: max(-32767, min(32767, int(round(v * 4096.0))))
    t_ticks = max(0, min(32767, int(round(time_s * 60.0))))
    return struct.pack("<hhhhh", clamp(x), clamp(y), clamp(z), clamp(w), t_ticks)


def build_clip(name, bone_tracks):
    chunks = []
    frame_data_bytes = 0
    for bone_name, bone_id, keys in bone_tracks:
        header = pack_cstr(bone_name, 24) + struct.pack("<III", 3, len(keys), bone_id)
        kf_bytes = b"".join(pack_keyframe_type3(q, t) for t, q in keys)
        chunks.append(header + kf_bytes)
        frame_data_bytes += len(kf_bytes)
    clip_hdr = pack_cstr(name, 24) + struct.pack("<III", len(bone_tracks), frame_data_bytes, 1)  # compressed
    return clip_hdr + b"".join(chunks)


# GTA SA bipedal bone-space rest orientations (arms relaxed at sides, upright torso).
REST = {
    " Spine":           (0.0034,  0.0051, -0.0161,  0.9998),
    " Spine1":          (0.0100,  0.0530,  0.0442,  0.9973),
    " Neck":            (-0.0298, -0.0181, 0.1294,  0.9907),
    " Head":            (0.0610,  0.0654, -0.0884,  0.9919),
    "Bip01 L Clavicle": (-0.6567,  0.1567, -0.7366, -0.0366),
    " L UpperArm":      (0.1660,  0.5891, -0.1799,  0.7698),
    " L ForeArm":       (0.0000,  0.0000, -0.1108,  0.9937),
    " L Hand":          (-0.6492, -0.0171, -0.0054, 0.7600),
    "Bip01 R Clavicle": (0.6277, -0.1101, -0.7668, -0.0745),
    " R UpperArm":      (-0.1272, -0.5671, -0.1301, 0.8030),
    " R ForeArm":       (0.0000,  0.0000, -0.0464,  0.9988),
    " R Hand":          (0.7444,  0.0361,  0.1340,  0.6528),
}

# Front-hold arm base (both arms naturally in front of torso, calibrated to GTA SA axes).
FRONT_BASE = {
    " Spine":           REST[" Spine"],
    " Spine1":          REST[" Spine1"],
    " Neck":            REST[" Neck"],
    " Head":            REST[" Head"],
    "Bip01 L Clavicle": (-0.6431, -0.0740, -0.7480, -0.1445),
    " L UpperArm":      (-0.0800,  0.5300, -0.1150,  0.8360),
    " L ForeArm":       ( 0.0000,  0.0000, -0.5200,  0.8540),
    " L Hand":          (-0.7717, -0.0303,  0.0728,  0.6309),
    "Bip01 R Clavicle": ( 0.6472,  0.0884, -0.7402, -0.1580),
    " R UpperArm":      ( 0.1200, -0.5200, -0.0400,  0.8450),
    " R ForeArm":       ( 0.0000,  0.0000, -0.6200,  0.7846),
    " R Hand":          ( 0.7761, -0.0964, -0.1560,  0.6028),
}

BONE_IDS = {
    " Spine": 2, " Spine1": 3, " Neck": 4, " Head": 5,
    "Bip01 L Clavicle": 31, " L UpperArm": 32, " L ForeArm": 33, " L Hand": 34,
    "Bip01 R Clavicle": 21, " R UpperArm": 22, " R ForeArm": 23, " R Hand": 24,
}


def make_carry_bag():
    dur, steps = 1.0, 12
    times = [dur * i / steps for i in range(steps + 1)]
    track = lambda b, fn: (b, BONE_IDS[b], [(t, q_mul(REST[b], fn(2.0 * math.pi * t / dur))) for t in times])
    return build_clip("lp_carry_bag", [
        track("Bip01 R Clavicle", lambda ph: q_euler(0.0, 0.0, 1.0 * math.sin(ph))),
        track(" R UpperArm",      lambda ph: q_euler(0.0, 0.0, -3.0 + 2.0 * math.sin(ph))),
        track(" R ForeArm",       lambda ph: q_euler(0.0, 0.0, -10.0 - 2.5 * math.sin(ph))),
        track(" R Hand",          lambda ph: q_euler(0.0, 0.0, 2.0 * math.sin(ph))),
    ])


def make_sweep_loop():
    """10.0 s (5 smooth back-and-forth sweeping cycles) on 12 upper-body & arm bones."""
    cycles, cycle_dur = 5, 2.0
    dur = cycles * cycle_dur
    steps = cycles * 16
    times = [dur * i / steps for i in range(steps + 1)]
    track = lambda b, fn: (b, BONE_IDS[b], [(t, q_mul(FRONT_BASE[b], fn(2.0 * math.pi * t / cycle_dur))) for t in times])
    return build_clip("lp_sweep_loop", [
        track(" Spine",           lambda ph: q_euler(6.0 * math.sin(ph), 0.0, 5.0)),
        track(" Spine1",          lambda ph: q_euler(10.0 * math.sin(ph), 0.0, 6.0 + 1.5 * math.cos(2 * ph))),
        track(" Neck",            lambda ph: q_euler(-5.0 * math.sin(ph), 0.0, 6.0)),
        track(" Head",            lambda ph: q_euler(-6.0 * math.sin(ph), 0.0, 8.0)),
        track("Bip01 R Clavicle", lambda ph: q_euler(0.0, 0.0, 4.0 * math.sin(ph))),
        track(" R UpperArm",      lambda ph: q_euler(8.0 * math.sin(ph), 0.0, 12.0 * math.sin(ph))),
        track(" R ForeArm",       lambda ph: q_euler(0.0, 0.0, -10.0 * math.cos(ph))),
        track(" R Hand",          lambda ph: q_euler(0.0, 0.0, 6.0 * math.sin(ph))),
        track("Bip01 L Clavicle", lambda ph: q_euler(0.0, 0.0, 4.0 * math.sin(ph))),
        track(" L UpperArm",      lambda ph: q_euler(8.0 * math.sin(ph), 0.0, -12.0 * math.sin(ph))),
        track(" L ForeArm",       lambda ph: q_euler(0.0, 0.0, 10.0 * math.cos(ph))),
        track(" L Hand",          lambda ph: q_euler(0.0, 0.0, -6.0 * math.sin(ph))),
    ])


def make_rain_shield():
    """1.2 s looped partial overlay: right arm raised slightly forward/up shielding head in rain."""
    dur, steps = 1.2, 12
    times = [dur * i / steps for i in range(steps + 1)]
    track = lambda b, fn: (b, BONE_IDS[b], [(t, q_mul(FRONT_BASE[b], fn(2.0 * math.pi * t / dur))) for t in times])
    return build_clip("lp_rain_shield", [
        track("Bip01 R Clavicle", lambda ph: q_euler(0.0, 0.0, -6.0 + 1.5 * math.sin(ph))),
        track(" R UpperArm",      lambda ph: q_euler(0.0, 0.0, -32.0 + 2.5 * math.sin(ph))),
        track(" R ForeArm",       lambda ph: q_euler(0.0, 0.0, -48.0 - 2.0 * math.sin(ph))),
        track(" R Hand",          lambda ph: q_euler(0.0, 0.0, 10.0)),
    ])


def make_phone_check():
    """6.4 s stationary pause: looking slightly down while holding cellphone (model 330) in right hand."""
    dur, steps = 6.4, 24
    times = [dur * i / steps for i in range(steps + 1)]
    track = lambda b, fn: (b, BONE_IDS[b], [(t, q_mul(FRONT_BASE[b], fn(2.0 * math.pi * t / 3.2))) for t in times])
    return build_clip("lp_phone_check", [
        track(" Neck",            lambda ph: q_euler(3.0 * math.sin(ph), 0.0, 10.0)),
        track(" Head",            lambda ph: q_euler(4.0 * math.sin(ph), 0.0, 12.0)),
        track("Bip01 R Clavicle", lambda ph: q_euler(0.0, 0.0, -3.0)),
        track(" R UpperArm",      lambda ph: q_euler(0.0, 0.0, -14.0 + 3.0 * math.sin(ph))),
        track(" R ForeArm",       lambda ph: q_euler(0.0, 0.0, -36.0 - 4.0 * math.sin(ph))),
        track(" R Hand",          lambda ph: q_euler(0.0, 0.0, 12.0 + 3.0 * math.cos(ph))),
    ])


def make_work_dig():
    """8.8 s (4 steady maintenance/shovel cycles) on 12 upper-body bones paired with stock CJ_SHOVEL (2228)."""
    cycles, cycle_dur = 4, 2.2
    dur = cycles * cycle_dur
    steps = cycles * 16
    times = [dur * i / steps for i in range(steps + 1)]
    track = lambda b, fn: (b, BONE_IDS[b], [(t, q_mul(FRONT_BASE[b], fn(2.0 * math.pi * t / cycle_dur))) for t in times])
    return build_clip("lp_work_dig", [
        track(" Spine",           lambda ph: q_euler(4.0 * math.sin(ph), 0.0, 10.0 + 6.0 * math.sin(ph))),
        track(" Spine1",          lambda ph: q_euler(5.0 * math.sin(ph), 0.0, 8.0 + 5.0 * math.sin(ph))),
        track(" Neck",            lambda ph: q_euler(-3.0 * math.sin(ph), 0.0, 6.0)),
        track(" Head",            lambda ph: q_euler(-3.0 * math.sin(ph), 0.0, 8.0)),
        track("Bip01 R Clavicle", lambda ph: q_euler(0.0, 0.0, 5.0 * math.sin(ph))),
        track(" R UpperArm",      lambda ph: q_euler(6.0 * math.sin(ph), 0.0, 14.0 * math.sin(ph))),
        track(" R ForeArm",       lambda ph: q_euler(0.0, 0.0, -14.0 - 12.0 * math.sin(ph))),
        track(" R Hand",          lambda ph: q_euler(0.0, 0.0, 8.0 * math.sin(ph))),
        track("Bip01 L Clavicle", lambda ph: q_euler(0.0, 0.0, 5.0 * math.sin(ph))),
        track(" L UpperArm",      lambda ph: q_euler(6.0 * math.sin(ph), 0.0, -10.0 * math.sin(ph))),
        track(" L ForeArm",       lambda ph: q_euler(0.0, 0.0, -8.0 + 12.0 * math.sin(ph))),
        track(" L Hand",          lambda ph: q_euler(0.0, 0.0, -8.0 * math.sin(ph))),
    ])


def generate(out_path):
    clips = [make_carry_bag(), make_sweep_loop(), make_rain_shield(), make_phone_check(), make_work_dig()]
    body = pack_cstr(BLOCK_NAME, 24) + struct.pack("<I", len(clips)) + b"".join(clips)
    data = b"ANP3" + struct.pack("<I", len(body)) + body
    out_path.write_bytes(data)
    return len(data), len(clips)


if __name__ == "__main__":
    out = pathlib.Path(__file__).resolve().parent / "lively_peds.ifp"
    nbytes, nclips = generate(out)
    print(f"Wrote {out} ({nbytes} bytes, block={BLOCK_NAME}, {nclips} clips)")
