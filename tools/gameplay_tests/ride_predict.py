"""Native PredictWorld bridge, quantitative evaluation suite, and viewer overlay builder."""
import argparse
from base64 import b64encode
from collections import defaultdict
from dataclasses import dataclass
import json
import math
from pathlib import Path
import statistics
import struct
import subprocess

from .ride_snapshot import Recording

MODELS = {
    "cp": (0, "P0 · Constant position"),
    "cv_raw": (1, "P1a · Constant velocity (raw)"),
    "cv_hist": (2, "P1b · Constant velocity (history)"),
    "cv_cal": (3, "P1c · Constant velocity (calibrated)"),
    "ctra": (4, "P2 · Damped CTRA"),
    "road": (5, "P3 · Road-guided + lead cap"),
    "road_nolead": (6, "P3a · Road-guided (no lead cap)"),
}

HORIZONS_MS = (500, 1000, 2000, 3000, 4000, 5000)
CHI2_90 = 4.605170185988092
CHI2_95 = 5.991464547107979


@dataclass(frozen=True, slots=True)
class PredSample:
    t: float
    x: float
    y: float
    z: float
    heading: float
    speed: float
    sigma_long: float
    sigma_lat: float
    sigma_heading: float


@dataclass(frozen=True, slots=True)
class PredMode:
    probability: float
    flags: int
    samples: tuple[PredSample, ...]


@dataclass(frozen=True, slots=True)
class PredActor:
    kind: int  # 0=vehicle, 1=pedestrian
    handle: int
    model_id: int
    status: int
    has_driver: bool
    initial_speed: float
    modes: tuple[PredMode, ...]


def predictor():
    from . import native
    mod = native.ROOT / "modpack/mods/ask-for-ride"
    return native.compile_cached(
        "ride_predict",
        [native.HERE / "ride_predict.cpp", mod / "world_prediction.cpp"],
        [mod],
        optimized=True,
    )


def encode_batch(snapshots, model_names, *, horizon_sec=5.0, dt_sec=0.2, max_range_m=100.0,
                 include_ego_as_leader=False, uncertainty_tuple=None, stride=1):
    buf = bytearray()

    def put(fmt, *args):
        buf.extend(struct.pack("<" + fmt, *args))

    def opt(val, fmt):
        put("?", val is not None)
        if val is not None:
            put(fmt, *(val if isinstance(val, tuple) else (val,)))

    def motion(m):
        p = m.pose
        put("19f", *p.position, p.heading_rad, *p.right, *p.forward, *p.up,
            *m.velocity_mps, *m.angular_velocity_rad_s)

    def vehicle(v):
        put("ii", v.handle, v.profile.model_id)
        opt((*v.profile.bounds.minimum, *v.profile.bounds.maximum) if v.profile.bounds else None, "6f")
        opt(v.profile.wheelbase_m, "f")
        motion(v.motion)
        put("4f??iI", v.steer_rad, v.gas, v.brake, v.health, v.has_driver, v.siren, v.status, len(v.autopilot_hints))
        for h in v.autopilot_hints:
            put("ii", h.link, h.lane)
            opt(h.anchor_xy, "2f")
            opt(h.direction_xy, "2f")
            put("iif", h.forward_lanes, h.opposite_lanes, h.median_half_width_m)

    model_ids = [MODELS[m][0] for m in model_names]
    put("IB", 1, len(model_ids))
    buf.extend(bytes(model_ids))
    put("3f?", horizon_sec, dt_sec, max_range_m, include_ego_as_leader)
    put("?", uncertainty_tuple is not None)
    if uncertainty_tuple is not None:
        put(f"{len(uncertainty_tuple)}f", *uncertainty_tuple)
    put("II", max(1, int(stride)), len(snapshots))

    for s in snapshots:
        put("III", s.frame, s.game_ms, s.elapsed_ms)
        opt(s.delta_ms, "I")
        vehicle(s.ego)
        put("I", len(s.vehicles))
        for v in s.vehicles:
            vehicle(v)
        put("I", len(s.pedestrians))
        for p in s.pedestrians:
            put("ii", p.handle, p.model.model_id)
            opt((*p.model.bounds.minimum, *p.model.bounds.maximum) if p.model.bounds else None, "6f")
            motion(p.motion)
            put("?", p.is_player)

    return struct.pack("<I", len(buf)) + buf


def run_batch(snapshots, model_names, *, exe=None, horizon_sec=5.0, dt_sec=0.2, max_range_m=100.0,
              include_ego_as_leader=False, uncertainty_tuple=None, stride=1):
    exe = exe or predictor()
    packet = encode_batch(
        snapshots, model_names, horizon_sec=horizon_sec, dt_sec=dt_sec,
        max_range_m=max_range_m, include_ego_as_leader=include_ego_as_leader,
        uncertainty_tuple=uncertainty_tuple, stride=stride,
    )
    raw = subprocess.check_output([exe], input=packet, timeout=120)
    mv = memoryview(raw)
    pos = 0

    def take(fmt):
        nonlocal pos
        sz = struct.calcsize("<" + fmt)
        vals = struct.unpack_from("<" + fmt, mv, pos)
        pos += sz
        return vals

    results = []  # list of (frame, {model_name: (micros, [PredActor, ...])})
    expected = (len(snapshots) + stride - 1) // stride
    for _ in range(expected):
        (frame,) = take("I")
        per_model = {}
        for mname in model_names:
            micros, actor_count = take("fI")
            actors = []
            for _ in range(actor_count):
                kind, handle, model_id, status, has_driver, init_spd, mode_count = take("BiiiBfB")
                modes = []
                for _ in range(mode_count):
                    prob, flags, n_samp = take("fBI")
                    samples = tuple(
                        PredSample(*struct.unpack_from("<9f", mv, pos + 36 * k))
                        for k in range(n_samp)
                    )
                    pos += 36 * n_samp
                    modes.append(PredMode(prob, flags, samples))
                actors.append(PredActor(kind, handle, model_id, status, bool(has_driver), init_spd, tuple(modes)))
            per_model[mname] = (micros, actors)
        results.append((frame, per_model))
    if pos != len(raw):
        raise RuntimeError(f"unconsumed prediction bytes: {len(raw) - pos}")
    return results


def wrap(a):
    return math.remainder(a, math.tau)


def interpolate_pred(samples, t_sec):
    if t_sec <= samples[0].t:
        return samples[0]
    if t_sec >= samples[-1].t:
        return samples[-1]
    dt = samples[1].t - samples[0].t if len(samples) > 1 else 1.0
    idx = min(len(samples) - 2, max(0, int(t_sec / dt)))
    while idx + 1 < len(samples) - 1 and samples[idx + 1].t < t_sec:
        idx += 1
    while idx > 0 and samples[idx].t > t_sec:
        idx -= 1
    a, b = samples[idx], samples[idx + 1]
    f = (t_sec - a.t) / (b.t - a.t) if b.t > a.t else 0.0
    return PredSample(
        t_sec,
        a.x + f * (b.x - a.x),
        a.y + f * (b.y - a.y),
        a.z + f * (b.z - a.z),
        wrap(a.heading + f * wrap(b.heading - a.heading)),
        a.speed + f * (b.speed - a.speed),
        a.sigma_long + f * (b.sigma_long - a.sigma_long),
        a.sigma_lat + f * (b.sigma_lat - a.sigma_lat),
        a.sigma_heading + f * (b.sigma_heading - a.sigma_heading),
    )


def build_ground_truth_segments(snapshots):
    """Split each (kind, handle) into contiguous, same-model, jump-free tracks."""
    # Map (kind, handle) -> list of (frame_idx, elapsed_ms, model_id, x, y, heading, speed, status, has_driver)
    raw = defaultdict(list)
    for fi, s in enumerate(snapshots):
        for v in s.vehicles:
            p = v.motion.pose.position
            raw[(0, v.handle)].append((fi, s.elapsed_ms, v.profile.model_id, p.x, p.y,
                                       v.motion.pose.heading_rad, v.motion.speed_mps, v.status, v.has_driver))
        for ped in s.pedestrians:
            p = ped.motion.pose.position
            raw[(1, ped.handle)].append((fi, s.elapsed_ms, ped.model.model_id, p.x, p.y,
                                         ped.motion.pose.heading_rad, ped.motion.speed_mps, 0, False))

    # Build lookup: (kind, handle, frame_idx) -> (segment_list, index_in_segment)
    lookup = {}
    for key, obs in raw.items():
        jump_base = 2.0 if key[0] == 1 else 5.0
        max_spd = 15.0 if key[0] == 1 else 45.0
        segs = []
        cur = [obs[0]]
        for a, b in zip(obs, obs[1:]):
            dt_s = (b[1] - a[1]) / 1000.0
            dxy = math.hypot(b[3] - a[3], b[4] - a[4])
            if b[0] == a[0] + 1 and b[2] == a[2] and dt_s > 0 and dxy <= max(jump_base, max_spd * dt_s):
                cur.append(b)
            else:
                segs.append(cur)
                cur = [b]
        segs.append(cur)
        for seg in segs:
            for idx, item in enumerate(seg):
                lookup[(key[0], key[1], item[0])] = (seg, idx)
    return lookup


def interpolate_gt(seg, idx, target_ms):
    n = len(seg)
    k = idx + 1
    while k < n and seg[k][1] < target_ms:
        k += 1
    if k >= n:
        return None
    a, b = seg[k - 1], seg[k]
    f = (target_ms - a[1]) / (b[1] - a[1]) if b[1] > a[1] else 0.0
    gx = a[3] + f * (b[3] - a[3])
    gy = a[4] + f * (b[4] - a[4])
    gh = wrap(a[5] + f * wrap(b[5] - a[5]))
    gs = a[6] + f * (b[6] - a[6])
    return gx, gy, gh, gs


def quantiles(vals):
    if not vals:
        return None
    s = sorted(vals)
    n = len(s)
    return dict(
        count=n,
        median=round(statistics.median(s), 4),
        p90=round(s[min(n - 1, math.ceil(0.90 * n) - 1)], 4),
        p95=round(s[min(n - 1, math.ceil(0.95 * n) - 1)], 4),
        maximum=round(s[-1], 4),
    )


def evaluate_runs(directories, model_names, *, stride=5, horizons_ms=HORIZONS_MS,
                  horizon_sec=5.0, dt_sec=0.2, include_ego_as_leader=False,
                  uncertainty_tuple=None, exe=None, collect_residuals=False):
    exe = exe or predictor()
    timings = defaultdict(list)
    # metrics[kind_str][category][model][horizon_ms] -> list of (pos_err, abs_long, abs_lat, hdg_deg, m2, nll, area95)
    buckets = defaultdict(lambda: defaultdict(lambda: defaultdict(lambda: defaultdict(list))))
    residuals = [] if collect_residuals else None

    for directory in directories:
        rec = Recording(directory)
        snaps = list(rec.snapshots(waypoints=20))
        gt_lookup = build_ground_truth_segments(snaps)
        batch = run_batch(
            snaps, model_names, exe=exe, horizon_sec=horizon_sec, dt_sec=dt_sec,
            max_range_m=100.0, include_ego_as_leader=include_ego_as_leader,
            uncertainty_tuple=uncertainty_tuple, stride=stride,
        )

        for frame_idx, per_model in batch:
            snap = snaps[frame_idx]
            t0 = snap.elapsed_ms
            ego_p = snap.ego.motion.pose.position
            for mname, (micros, _) in per_model.items():
                timings[mname].append(micros)

            # Index actors per model for identical comparison
            model_actors = {
                mname: {(a.kind, a.handle): a for a in actors}
                for mname, (_, actors) in per_model.items()
            }
            common_keys = set.intersection(*(set(d.keys()) for d in model_actors.values()))

            for key in common_keys:
                kind, handle = key
                gt_entry = gt_lookup.get((kind, handle, frame_idx))
                if not gt_entry:
                    continue
                seg, seg_idx = gt_entry
                a0 = seg[seg_idx]
                dist_ego = math.hypot(a0[3] - ego_p.x, a0[4] - ego_p.y)
                near = dist_ego <= 35.0
                v0 = a0[6]
                status = a0[7]
                has_driver = a0[8]

                # Precompute valid horizons for this actor
                gt_by_h = {}
                for h_ms in horizons_ms:
                    gt = interpolate_gt(seg, seg_idx, t0 + h_ms)
                    if gt is not None:
                        gt_by_h[h_ms] = gt
                if not gt_by_h:
                    continue

                # Determine ground-truth motion category (at t=3s if available, else longest horizon)
                ref_h = 3000 if 3000 in gt_by_h else max(gt_by_h)
                ref_gt = gt_by_h[ref_h]
                actual_dh = abs(wrap(ref_gt[2] - a0[5]))

                cats = ["all"]
                if near:
                    cats.append("near_ego")
                if kind == 0:
                    if not has_driver or status == 4:
                        cats.append("parked")
                    elif v0 < 0.25:
                        cats.append("queued")
                    else:
                        cats.append("moving")
                        if actual_dh > math.radians(20):
                            cats.append("turning")
                        else:
                            cats.append("straight")
                    if status == 2:
                        cats.append("status2")
                    elif status == 3:
                        cats.append("status3")
                else:
                    if v0 < 0.15:
                        cats.append("stationary")
                    else:
                        cats.append("walking")

                kind_name = "vehicles" if kind == 0 else "pedestrians"
                for h_ms, (gx, gy, gh, gs) in gt_by_h.items():
                    dt = h_ms / 1000.0
                    for mname in model_names:
                        actor = model_actors[mname][key]
                        mode = actor.modes[0]
                        pred = interpolate_pred(mode.samples, dt)
                        dx = gx - pred.x
                        dy = gy - pred.y
                        err = math.hypot(dx, dy)
                        # Error in predicted actor frame (+fwd, +right)
                        c, s_ang = math.cos(pred.heading), math.sin(pred.heading)
                        e_long = dy * c - dx * s_ang
                        e_lat = dx * c + dy * s_ang
                        hdg_err = abs(math.degrees(wrap(gh - pred.heading)))

                        sl = max(0.05, pred.sigma_long)
                        sr = max(0.05, pred.sigma_lat)
                        m2 = (e_long / sl) ** 2 + (e_lat / sr) ** 2
                        nll = math.log(math.tau * sl * sr) + 0.5 * m2
                        area95 = math.pi * CHI2_95 * sl * sr

                        entry = (err, abs(e_long), abs(e_lat), hdg_err, m2, nll, area95)
                        for cat in cats:
                            buckets[kind_name][cat][mname][h_ms].append(entry)
                        if collect_residuals and mname == "road":
                            residuals.append((rec.run_id, kind, mode.flags, h_ms, e_long, e_lat, hdg_err))

    # Summarize
    summary = {"timings_us": {}, "results": {}}
    for mname, ts in timings.items():
        s = sorted(ts)
        n = len(s)
        summary["timings_us"][mname] = dict(
            frames=n,
            median=round(statistics.median(s), 1),
            p95=round(s[min(n - 1, math.ceil(0.95 * n) - 1)], 1),
            p99=round(s[min(n - 1, math.ceil(0.99 * n) - 1)], 1),
        )

    for kind_name, cat_map in buckets.items():
        summary["results"][kind_name] = {}
        for cat, model_map in cat_map.items():
            summary["results"][kind_name][cat] = {}
            for mname, h_map in model_map.items():
                summary["results"][kind_name][cat][mname] = {}
                for h_ms, rows in sorted(h_map.items()):
                    n = len(rows)
                    summary["results"][kind_name][cat][mname][h_ms] = dict(
                        count=n,
                        pos_m=quantiles([r[0] for r in rows]),
                        long_m=quantiles([r[1] for r in rows]),
                        lat_m=quantiles([r[2] for r in rows]),
                        hdg_deg=quantiles([r[3] for r in rows]),
                        contain_90=round(sum(r[4] <= CHI2_90 for r in rows) / n, 4),
                        contain_95=round(sum(r[4] <= CHI2_95 for r in rows) / n, 4),
                        mean_nll=round(sum(r[5] for r in rows) / n, 3),
                        median_area95_m2=round(statistics.median(r[6] for r in rows), 2),
                    )
    return summary, residuals


def prediction_overlay(directory, frames, *, models=("cv_raw", "ctra", "road"),
                       horizon_sec=4.0, dt_sec=0.25, exe=None):
    """Build compact base64-packed per-frame prediction overlays and run summary for the unified viewer."""
    rec = Recording(directory)
    snaps = list(rec.snapshots(waypoints=20))
    gt_lookup = build_ground_truth_segments(snaps)
    exe = exe or predictor()
    batch = run_batch(snaps, models, exe=exe, horizon_sec=horizon_sec, dt_sec=dt_sec,
                      max_range_m=75.0, stride=1)

    # Compact binary encoding per frame & model:
    # Stored knots at 0.5, 1.0, 2.0, 3.0, 4.0 s (sample indices 2, 4, 8, 12, 16 at dt=0.25s).
    # Record: <BiB (kind | (128 if stationary else 0), handle, flags)
    #   stationary -> 5 * <BB (sl_dm, sr_dm) [16 B total]
    #   moving     -> 5 * <hhhBB (dx_5cm, dy_5cm, h_mrad, sl_dm, sr_dm) [46 B total]
    knot_indices = (2, 4, 8, 12, 16)
    knot_ms = (500, 1000, 2000, 3000, 4000)
    eval_horizons = (1000, 2000, 3000)
    worst = {m: {h: [-1.0, 0, 0, 0] for h in eval_horizons} for m in models}
    err_lists = {m: {h: [] for h in eval_horizons} for m in models}
    contain_lists = {m: {h: [] for h in eval_horizons} for m in models}
    timings = {m: [] for m in models}

    def clamp_i16(v):
        return max(-32767, min(32767, round(v)))

    def clamp_u8(v):
        return max(0, min(255, round(v)))

    for frame_idx, per_model in batch:
        snap = snaps[frame_idx]
        t0 = snap.elapsed_ms
        ego_p = snap.ego.motion.pose.position
        frame_pred = {}
        for mname, (micros, actors) in per_model.items():
            timings[mname].append(micros)
            buf = bytearray()
            for a in actors:
                mode = a.modes[0]
                s0 = mode.samples[0]
                send = mode.samples[min(knot_indices[-1], len(mode.samples) - 1)]
                stationary = (abs(send.x - s0.x) < 0.02 and abs(send.y - s0.y) < 0.02)
                buf.extend(struct.pack("<BiB", a.kind | (128 if stationary else 0), a.handle, mode.flags))
                for idx in knot_indices:
                    sk = mode.samples[min(idx, len(mode.samples) - 1)]
                    if stationary:
                        buf.extend(struct.pack("<BB", clamp_u8(sk.sigma_long * 10), clamp_u8(sk.sigma_lat * 10)))
                    else:
                        buf.extend(struct.pack(
                            "<hhhBB",
                            clamp_i16((sk.x - s0.x) * 20),
                            clamp_i16((sk.y - s0.y) * 20),
                            clamp_i16(sk.heading * 1000),
                            clamp_u8(sk.sigma_long * 10),
                            clamp_u8(sk.sigma_lat * 10),
                        ))

                if a.kind == 0:
                    gt_entry = gt_lookup.get((0, a.handle, frame_idx))
                    if gt_entry:
                        seg, seg_idx = gt_entry
                        dist_ego = math.hypot(s0.x - ego_p.x, s0.y - ego_p.y)
                        for h_ms in eval_horizons:
                            gt = interpolate_gt(seg, seg_idx, t0 + h_ms)
                            if gt is None:
                                continue
                            pr = interpolate_pred(mode.samples, h_ms / 1000.0)
                            dx, dy = gt[0] - pr.x, gt[1] - pr.y
                            err = math.hypot(dx, dy)
                            c, sa = math.cos(pr.heading), math.sin(pr.heading)
                            el = dy * c - dx * sa
                            er = dx * c + dy * sa
                            m2 = (el / max(0.05, pr.sigma_long)) ** 2 + (er / max(0.05, pr.sigma_lat)) ** 2
                            err_lists[mname][h_ms].append(err)
                            contain_lists[mname][h_ms].append(m2 <= CHI2_95)
                            if dist_ego <= 45.0 and err > worst[mname][h_ms][0]:
                                worst[mname][h_ms] = [round(err, 2), frame_idx, a.kind, a.handle]
            frame_pred[mname] = b64encode(buf).decode("ascii")
        frames[frame_idx]["pred"] = frame_pred

    report = {
        "models": {m: MODELS[m][1] for m in models},
        "knots_ms": list(knot_ms),
        "horizon_ms": round(horizon_sec * 1000),
        "timings_us": {m: round(statistics.median(v), 1) for m, v in timings.items()},
        "vehicles": {
            m: {
                str(h): dict(
                    count=len(err_lists[m][h]),
                    median=round(statistics.median(err_lists[m][h]), 2) if err_lists[m][h] else None,
                    p95=round(sorted(err_lists[m][h])[math.ceil(0.95 * len(err_lists[m][h])) - 1], 2)
                        if err_lists[m][h] else None,
                    contain95=round(sum(contain_lists[m][h]) / len(contain_lists[m][h]), 3)
                        if contain_lists[m][h] else None,
                    worst_frame=worst[m][h][1],
                    worst_err=worst[m][h][0],
                    worst_handle=worst[m][h][3],
                )
                for h in eval_horizons
            }
            for m in models
        },
    }
    return report


def print_table(summary, model_names):
    print("\n=== NATIVE C++ RUNTIME (us / snapshot) ===")
    for m in model_names:
        t = summary["timings_us"][m]
        print(f"  {m:12} frames={t['frames']}  med={t['median']:6.1f} us  p95={t['p95']:6.1f} us  p99={t['p99']:6.1f} us")

    for kind in ("vehicles", "pedestrians"):
        if kind not in summary["results"]:
            continue
        print(f"\n=== {kind.upper()} ===")
        cats = ["all", "near_ego", "moving", "straight", "turning", "queued", "parked", "status2", "status3"] \
            if kind == "vehicles" else ["all", "near_ego", "walking", "stationary"]
        for cat in cats:
            if cat not in summary["results"][kind]:
                continue
            print(f"\n  [{cat}]  (med / p95 pos m | c90 / c95 | NLL | area95 m2)")
            for h_ms in (500, 1000, 2000, 3000, 4000, 5000):
                first_m = model_names[0]
                if h_ms not in summary["results"][kind][cat][first_m]:
                    continue
                n = summary["results"][kind][cat][first_m][h_ms]["count"]
                print(f"    t={h_ms/1000:.1f}s (n={n}):")
                for m in model_names:
                    r = summary["results"][kind][cat][m][h_ms]
                    p = r["pos_m"]
                    lg = r["long_m"]
                    lt = r["lat_m"]
                    print(f"      {m:12} pos={p['median']:5.2f}/{p['p95']:5.2f}  "
                          f"long={lg['median']:5.2f}/{lg['p95']:5.2f}  lat={lt['median']:4.2f}/{lt['p95']:5.2f}  "
                          f"hdg={r['hdg_deg']['median']:4.1f}/{r['hdg_deg']['p95']:5.1f}d  "
                          f"c90={100*r['contain_90']:4.1f}% c95={100*r['contain_95']:4.1f}%  "
                          f"NLL={r['mean_nll']:5.2f}  A95={r['median_area95_m2']:5.1f}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runs", type=Path, nargs="+")
    parser.add_argument("--models", nargs="+", default=list(MODELS.keys()))
    parser.add_argument("--stride", type=int, default=5)
    parser.add_argument("--include-ego-leader", action="store_true")
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()

    summary, _ = evaluate_runs(
        args.runs, args.models, stride=args.stride,
        include_ego_as_leader=args.include_ego_leader,
    )
    print_table(summary, args.models)
    if args.output:
        args.output.write_text(json.dumps(summary, indent=2, allow_nan=False), encoding="utf-8")


if __name__ == "__main__":
    main()
