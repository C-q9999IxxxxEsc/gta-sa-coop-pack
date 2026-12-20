"""Native trajectory planning bridge, offline ground-truth safety audit, and viewer overlay builder."""
import argparse
from base64 import b64encode
from collections import Counter, defaultdict
from dataclasses import dataclass
import json
import math
from pathlib import Path
import statistics
import struct
import subprocess

from .ride_predict import MODELS as PRED_MODELS, build_ground_truth_segments, interpolate_gt
from .ride_snapshot import Recording

TRAJ_MODELS = {
    "envelope": (0, "T1 · Kinematic envelope"),
    "axles": (1, "T2 · V2 Axles rollout"),
}

FAMILIES = ("lane", "straighten", "turn", "shift", "avoid", "follow", "bypass", "stop")
PROFILES = ("cruise", "moderate", "slow", "follow", "comfort_stop", "emergency_stop", "prev_tail")
STATUSES = ("feasible", "fallback", "none")


@dataclass(frozen=True, slots=True)
class EvalCand:
    family: int
    maneuver: int
    profile: int
    lateral_offset: float
    target_speed: float
    max_tracking_err: float
    skidding_steps: int
    violations: int
    min_static_gap: float
    min_dynamic_gap: float
    min_unc_gap: float
    first_static_t: float
    first_dynamic_t: float
    conflict_handle: int
    conflict_kind: int
    terminal_margin: float
    cost_progress: float
    cost_speed: float
    cost_lane: float
    cost_comfort: float
    cost_static_buf: float
    cost_dyn_risk: float
    cost_total: float
    samples: bytes  # N * <12f

    def points(self):
        return struct.iter_unpack("<12f", self.samples)

    @property
    def label(self):
        fam = FAMILIES[self.family] if 0 <= self.family < len(FAMILIES) else str(self.family)
        if fam == "bypass":
            fam = f"{'left' if self.maneuver > 0 else 'right'}{abs(self.maneuver)}"
        prof = PROFILES[self.profile] if 0 <= self.profile < len(PROFILES) else str(self.profile)
        return f"{fam}:{prof}"


@dataclass(frozen=True, slots=True)
class FramePlan:
    frame: int
    pred_us: float
    path_us: float
    gen_us: float
    eval_us: float
    status: int
    selected: int
    candidates: tuple[EvalCand, ...]


def planner_exe():
    from . import native
    mod = native.ROOT / "modpack/mods/ask-for-ride"
    return native.compile_cached(
        "ride_trajectories",
        [
            native.HERE / "ride_trajectories.cpp",
            mod / "trajectory_planning.cpp",
            mod / "world_prediction.cpp",
            mod / "local_paths.cpp",
            mod / "path_generation.cpp",
            mod / "vehicle_physics.cpp",
        ],
        [mod],
        optimized=True,
    )


def encode_batch(snapshots, *, traj_model="axles", pred_model="road", horizon_sec=3.5, dt_sec=0.1,
                 desired_speed_mps=18.0, use_prev_plan=False, allow_occupied_bypass=True,
                 check_terminal_stop=True, stride=1):
    buf = bytearray()

    def put(fmt, *args):
        buf.extend(struct.pack("<" + fmt, *args))

    def opt(val, fmt):
        put("?", val is not None)
        if val is not None:
            put(fmt, *(val if isinstance(val, tuple) else (val,)))

    def text(val):
        raw = (val or "").encode()
        put("I", len(raw))
        buf.extend(raw)

    def shape(m):
        put("i", m.model_id)
        text(m.name)
        opt((*m.bounds.minimum, *m.bounds.maximum) if m.bounds else None, "6f")

    def pose(p):
        put("13f", *p.position, p.heading_rad, *p.right, *p.forward, *p.up)

    def motion(m):
        pose(m.pose)
        put("6f", *m.velocity_mps, *m.angular_velocity_rad_s)

    def car(v):
        put("i", v.handle)
        p = v.profile
        shape(p)
        put("if", p.subclass, p.mass_kg)
        for val in (p.wheelbase_m, p.steering_lock_rad, p.estimated_radius_m, p.max_braking_mps2,
                    p.max_lateral_mps2, p.traction_multiplier, p.traction_loss, p.traction_bias,
                    p.brake_coefficient, p.brake_bias, p.rear_axle_y_m):
            opt(val, "f")
        for val, fmt in ((p.drag_multiplier, "f"), (p.engine_acceleration, "f"), (p.engine_inertia, "f"),
                         (p.max_velocity_mps, "f"), (p.max_reverse_velocity_mps, "f"),
                         (p.drive_type, "i"), (p.gear_count, "i"), (p.boost_multiplier, "i")):
            opt(val, fmt)
        gears = p.transmission_gears or ((0., 0., 0.),) * 6
        for gear in gears:
            put("3f", *gear)
        motion(v.motion)
        put("4f??i", v.steer_rad, v.gas, v.brake, v.health, v.has_driver, v.siren, v.status)
        put("iffI", v.gear, v.transmission_inertia_ratio, v.transmission_accel_smooth, len(v.autopilot_hints))
        for h in v.autopilot_hints:
            put("ii", h.link, h.lane)
            opt(h.anchor_xy, "2f")
            opt(h.direction_xy, "2f")
            put("iif", h.forward_lanes, h.opposite_lanes, h.median_half_width_m)

    put("IBB3f???II", 1, TRAJ_MODELS[traj_model][0], PRED_MODELS[pred_model][0],
        horizon_sec, dt_sec, desired_speed_mps, use_prev_plan, allow_occupied_bypass,
        check_terminal_stop, max(1, int(stride)), len(snapshots))

    for s in snapshots:
        put("III", s.frame, s.game_ms, s.elapsed_ms)
        opt(s.delta_ms, "I")
        car(s.ego)
        r, m = s.road, s.road.match
        put("II3f?", r.route_version, r.revision, *r.target_xy, r.reach, m is not None)
        if m:
            put("I7f", m.segment_index, *m.projected, m.fraction, m.distance_xy_m, m.lateral_m, m.elevation_error_m)
        put("I", len(r.waypoints))
        for node in r.waypoints:
            put("I3fI", node.node_id, *node.position, node.asset_flags)
            text(node.class_hint)
            put("i", node.traffic_level)
            opt(node.width_m, "f")
            opt(node.speed_limit_mps, "f")
            put("I", len(node.exits))
            for link in node.exits:
                put("I3fif", link.destination_id, *link.end, link.link_id, link.length_m)
                opt(link.direction_xy, "2f")
                put("?", link.lanes is not None)
                if link.lanes is not None:
                    put("I", len(link.lanes))
                    for lane in link.lanes:
                        put("ii3f", lane.index, lane.direction, *lane.anchor_xy, lane.offset_m)
        put("?", r.truncated)
        opt(r.available_m, "f")
        put("I", len(s.vehicles))
        for v in s.vehicles:
            car(v)
        put("I", len(s.pedestrians))
        for p in s.pedestrians:
            put("i", p.handle)
            shape(p.model)
            motion(p.motion)
            put("?", p.is_player)
        # Only transmit collision-enabled objects
        objs = [o for o in s.objects if o.collision_enabled]
        put("I", len(objs))
        for o in objs:
            shape(o.model)
            pose(o.pose)
            put("i?", o.entity_type, o.collision_enabled)
            opt(o.velocity_mps, "3f")
            put("?", o.solids is not None)
            if o.solids is not None:
                put("I", len(o.solids))
                for part in o.solids:
                    put("7f", *part)
    return struct.pack("<I", len(buf)) + buf


def run_batch(snapshots, *, exe=None, **kwargs):
    exe = exe or planner_exe()
    stride = max(1, int(kwargs.get("stride", 1)))
    packet = encode_batch(snapshots, **kwargs)
    raw = subprocess.check_output([exe], input=packet, timeout=180)
    mv = memoryview(raw)
    pos = 0

    def take(fmt):
        nonlocal pos
        sz = struct.calcsize("<" + fmt)
        vals = struct.unpack_from("<" + fmt, mv, pos)
        pos += sz
        return vals

    out = []
    expected = (len(snapshots) + stride - 1) // stride
    cand_fmt = "iiB3fiI5fiB8fI"
    cand_sz = struct.calcsize("<" + cand_fmt)
    for _ in range(expected):
        frame, pred_us, path_us, gen_us, eval_us, status, selected, count = take("I4fBiI")
        cands = []
        for _ in range(count):
            *fields, n_samp = struct.unpack_from("<" + cand_fmt, mv, pos)
            pos += cand_sz
            samples = bytes(mv[pos:pos + 48 * n_samp])
            pos += 48 * n_samp
            cands.append(EvalCand(*fields, samples))
        out.append(FramePlan(frame, pred_us, path_us, gen_us, eval_us, status, selected, tuple(cands)))
    if pos != len(raw):
        raise RuntimeError(f"unconsumed trajectory bytes: {len(raw) - pos}")
    return out


def obb_gap(cx1, cy1, h1, hx1, hy1, cx2, cy2, h2, hx2, hy2):
    r1x, r1y = math.cos(h1), math.sin(h1)
    f1x, f1y = -math.sin(h1), math.cos(h1)
    r2x, r2y = math.cos(h2), math.sin(h2)
    f2x, f2y = -math.sin(h2), math.cos(h2)
    dx, dy = cx2 - cx1, cy2 - cy1
    gap = -1e6
    for ax, ay in ((r1x, r1y), (f1x, f1y), (r2x, r2y), (f2x, f2y)):
        rad1 = abs(r1x * ax + r1y * ay) * hx1 + abs(f1x * ax + f1y * ay) * hy1
        rad2 = abs(r2x * ax + r2y * ay) * hx2 + abs(f2x * ax + f2y * ay) * hy2
        gap = max(gap, abs(dx * ax + dy * ay) - rad1 - rad2)
    return gap


def audit_against_ground_truth(snap, plan, gt_lookup, profiles, check_horizons=(1.0, 2.0, 3.0)):
    """Check selected trajectory against ACTUAL recorded future positions of nearby actors."""
    if plan.selected < 0:
        return None
    sel = plan.candidates[plan.selected]
    ego_b = snap.ego.profile.bounds
    if not ego_b:
        return None
    ecx = 0.5 * (ego_b.minimum.x + ego_b.maximum.x)
    ecy = 0.5 * (ego_b.minimum.y + ego_b.maximum.y)
    ehx = 0.5 * (ego_b.maximum.x - ego_b.minimum.x)
    ehy = 0.5 * (ego_b.maximum.y - ego_b.minimum.y)
    t0 = snap.elapsed_ms
    ego_z = snap.ego.motion.pose.position.z

    # Actors present at snap.frame with valid GT segments
    actors = []
    for v in snap.vehicles:
        if abs(v.motion.pose.position.z - ego_z) > 3.5:
            continue
        entry = gt_lookup.get((0, v.handle, snap.frame))
        if not entry or not v.profile.bounds:
            continue
        b = v.profile.bounds
        actors.append((0, v.handle, entry, 0.5 * (b.minimum.x + b.maximum.x), 0.5 * (b.minimum.y + b.maximum.y),
                       0.5 * (b.maximum.x - b.minimum.x), 0.5 * (b.maximum.y - b.minimum.y)))
    for p in snap.pedestrians:
        if abs(p.motion.pose.position.z - ego_z) > 3.5:
            continue
        entry = gt_lookup.get((1, p.handle, snap.frame))
        if not entry:
            continue
        actors.append((1, p.handle, entry, 0.0, 0.0, 0.35, 0.35))

    min_gap_by_h = {h: 1e6 for h in check_horizons}
    pts = list(sel.points())
    for pt in pts[1:]:
        t_s, px, py, pz, ph = pt[0], pt[1], pt[2], pt[3], pt[4]
        if t_s > max(check_horizons) + 1e-4:
            break
        r1x, r1y = math.cos(ph), math.sin(ph)
        f1x, f1y = -math.sin(ph), math.cos(ph)
        ec_wx = px + r1x * ecx + f1x * ecy
        ec_wy = py + r1y * ecx + f1y * ecy
        target_ms = t0 + round(t_s * 1000)
        for kind, handle, (seg, seg_idx), acx, acy, ahx, ahy in actors:
            gt = interpolate_gt(seg, seg_idx, target_ms)
            if gt is None:
                continue
            gx, gy, gh, _ = gt
            if abs(gx - ec_wx) > ehx + ehy + ahx + ahy + 2.0 or abs(gy - ec_wy) > ehx + ehy + ahx + ahy + 2.0:
                continue
            r2x, r2y = math.cos(gh), math.sin(gh)
            f2x, f2y = -math.sin(gh), math.cos(gh)
            ac_wx = gx + r2x * acx + f2x * acy
            ac_wy = gy + r2y * acx + f2y * acy
            g = obb_gap(ec_wx, ec_wy, ph, ehx, ehy, ac_wx, ac_wy, gh, ahx, ahy)
            for h in check_horizons:
                if t_s <= h + 1e-4:
                    min_gap_by_h[h] = min(min_gap_by_h[h], g)
    return min_gap_by_h


def inspect_frame(directory, frame_idx, *, traj_model="axles", pred_model="road", desired_speed=18.0, exe=None):
    rec = Recording(directory)
    snaps = list(rec.snapshots(waypoints=20))
    # Pass up to 20 frames of history before frame_idx
    start = max(0, frame_idx - 20)
    window = snaps[start:frame_idx + 1]
    plans = run_batch(window, exe=exe, traj_model=traj_model, pred_model=pred_model,
                      desired_speed_mps=desired_speed, stride=1)
    fp = plans[-1]
    snap = snaps[frame_idx]
    print(f"\n=== {rec.run_id[:8]} frame {frame_idx} (t={snap.elapsed_ms/1000:.2f}s, ego v={snap.ego.motion.speed_mps:.1f} m/s) "
          f"[{traj_model}/{pred_model}] ===")
    print(f"Status={STATUSES[fp.status]}  selected={fp.selected}  cands={len(fp.candidates)}  "
          f"time: pred={fp.pred_us:.0f}us path={fp.path_us:.0f}us gen={fp.gen_us:.0f}us eval={fp.eval_us:.0f}us "
          f"(total={fp.pred_us+fp.path_us+fp.gen_us+fp.eval_us:.0f}us)")
    for i, c in enumerate(fp.candidates):
        mark = ">>>" if i == fp.selected else "   "
        pts = list(c.points())
        end_d = pts[-1][11] if pts else 0.0
        end_v = pts[-1][5] if pts else 0.0
        vbits = []
        if c.violations & 1: vbits.append("EMPTY")
        if c.violations & 2: vbits.append(f"STAT@{c.first_static_t:.1f}s")
        if c.violations & 4: vbits.append(f"DYN@{c.first_dynamic_t:.1f}s(#{c.conflict_handle})")
        if c.violations & 8: vbits.append(f"TRK({c.max_tracking_err:.2f}m)")
        if c.violations & 16: vbits.append(f"ICS({c.terminal_margin:+.1f}m)")
        feas = "OK" if not vbits else ",".join(vbits)
        print(f" {mark} [{i:2d}] {c.label:22} lat={c.lateral_offset:+5.2f}m dist={end_d:5.1f}m vEnd={end_v:4.1f} "
              f"trk={c.max_tracking_err:.2f}m skid={c.skidding_steps:2d} "
              f"gap(st={min(9.9,c.min_static_gap):4.2f},dyn={min(9.9,c.min_dynamic_gap):5.2f},unc={min(9.9,c.min_unc_gap):5.2f}) "
              f"cost={c.cost_total:+6.2f} (p={c.cost_progress:+.2f} l={c.cost_lane:.2f} r={c.cost_dyn_risk:.2f}) [{feas}]")


def evaluate_corpus(directories, *, traj_model="axles", pred_model="road", desired_speed=18.0,
                    use_prev_plan=False, stride=5, exe=None):
    exe = exe or planner_exe()
    statuses = Counter()
    chosen_profiles = Counter()
    chosen_families = Counter()
    switches = 0
    prev_choice = None
    timings = defaultdict(list)
    gt_collisions = {1.0: 0, 2.0: 0, 3.0: 0}
    gt_total = 0
    track_errs = []
    skid_frames = 0
    cand_counts = []

    for directory in directories:
        rec = Recording(directory)
        snaps = list(rec.snapshots(waypoints=20))
        gt_lookup = build_ground_truth_segments(snaps)
        plans = run_batch(snaps, exe=exe, traj_model=traj_model, pred_model=pred_model,
                          desired_speed_mps=desired_speed, use_prev_plan=use_prev_plan, stride=stride)
        prev_choice = None
        for fp in plans:
            snap = snaps[fp.frame]
            if not snap.road.match:
                continue
            statuses[STATUSES[fp.status]] += 1
            cand_counts.append(len(fp.candidates))
            timings["pred"].append(fp.pred_us)
            timings["path"].append(fp.path_us)
            timings["gen"].append(fp.gen_us)
            timings["eval"].append(fp.eval_us)
            timings["total"].append(fp.pred_us + fp.path_us + fp.gen_us + fp.eval_us)
            if fp.selected >= 0:
                sel = fp.candidates[fp.selected]
                chosen_profiles[PROFILES[sel.profile]] += 1
                fam_key = (FAMILIES[sel.family], 0 if sel.maneuver == 0 else (1 if sel.maneuver > 0 else -1))
                chosen_families[fam_key] += 1
                if prev_choice is not None and fam_key != prev_choice:
                    switches += 1
                prev_choice = fam_key
                track_errs.append(sel.max_tracking_err)
                if sel.skidding_steps > 0:
                    skid_frames += 1
                gaps = audit_against_ground_truth(snap, fp, gt_lookup, rec.profiles)
                if gaps is not None:
                    gt_total += 1
                    for h, g in gaps.items():
                        if g < 0.0:
                            gt_collisions[h] += 1

    def pstat(vals):
        if not vals:
            return {}
        s = sorted(vals)
        n = len(s)
        return dict(med=round(statistics.median(s), 1), p95=round(s[min(n - 1, math.ceil(0.95 * n) - 1)], 1),
                    p99=round(s[min(n - 1, math.ceil(0.99 * n) - 1)], 1))

    n_frames = sum(statuses.values())
    return dict(
        config=dict(traj_model=traj_model, pred_model=pred_model, desired_speed=desired_speed,
                    use_prev_plan=use_prev_plan, stride=stride),
        frames=n_frames,
        statuses=dict(statuses),
        feasible_pct=round(100 * statuses["feasible"] / max(1, n_frames), 2),
        mean_cands=round(statistics.mean(cand_counts), 1) if cand_counts else 0,
        chosen_profiles=dict(chosen_profiles),
        chosen_families={f"{k[0]}:{k[1]}": v for k, v in chosen_families.items()},
        family_switch_pct=round(100 * switches / max(1, n_frames - 1), 2),
        tracking_err_med_p95=(round(statistics.median(track_errs), 3),
                              round(sorted(track_errs)[math.ceil(0.95 * len(track_errs)) - 1], 3)) if track_errs else None,
        skid_frame_pct=round(100 * skid_frames / max(1, gt_total), 2),
        gt_audit_frames=gt_total,
        gt_collision_pct={str(h): round(100 * gt_collisions[h] / max(1, gt_total), 2) for h in (1.0, 2.0, 3.0)},
        timings_us={k: pstat(v) for k, v in timings.items()},
    )


def trajectory_overlay(directory, frames, *, models=("envelope", "axles"), pred_model="road",
                       desired_speed=18.0, exe=None):
    """Build compact base64-packed per-frame trajectory plans for the unified viewer."""
    rec = Recording(directory)
    snaps = list(rec.snapshots(waypoints=20))
    exe = exe or planner_exe()

    # Keep up to 8 representative trajectories per frame (selected + top feasible + top rejected bypass/follow)
    # Packed binary per candidate: 12 knots at 0.25 s..3.5 s? Use 15 knots at 0.25 s steps (dt=0.25s, 3.5s -> 15 knots)
    # Each knot: <hhhB (dx_2cm, dy_2cm, h_mrad, speed_dm) = 7 bytes -> 15 knots = 105 bytes!
    summary = {"models": {m: TRAJ_MODELS[m][1] for m in models}, "pred_model": pred_model,
               "desired_speed": desired_speed, "stats": {}}

    for m in models:
        plans = run_batch(snaps, exe=exe, traj_model=m, pred_model=pred_model,
                          horizon_sec=3.5, dt_sec=0.10, desired_speed_mps=desired_speed,
                          use_prev_plan=True, allow_occupied_bypass=True, stride=1)
        tot_us = []
        feas_n = fb_n = 0
        worst_fb_frame = -1
        for fp in plans:
            tot_us.append(fp.pred_us + fp.path_us + fp.gen_us + fp.eval_us)
            if fp.status == 0:
                feas_n += 1
            elif fp.status == 1:
                fb_n += 1
                if worst_fb_frame < 0:
                    worst_fb_frame = fp.frame

            snap = snaps[fp.frame]
            ep = snap.ego.motion.pose.position
            # Select subset of candidates to embed: always winner, plus best distinct moving candidate per path
            # (avoid hiding rejected moving curves behind duplicate 0 m stationary stop variants).
            keep_idx = []
            win_dist = list(fp.candidates[fp.selected].points())[-1][11] if fp.selected >= 0 else 0.0
            if fp.selected >= 0:
                keep_idx.append(fp.selected)
            by_path = {}
            for idx, c in enumerate(fp.candidates):
                if idx == fp.selected:
                    continue
                c_dist = list(c.points())[-1][11]
                if win_dist < 0.2 and c_dist < 0.2:
                    continue
                key = (c.family, c.maneuver)
                cur = by_path.get(key)
                rank = (0 if c.violations == 0 else 1, c.cost_total)
                if cur is None or rank < cur[0]:
                    by_path[key] = (rank, idx)
            for _, idx in sorted(by_path.values(), key=lambda x: x[0])[:7]:
                keep_idx.append(idx)

            packed = []
            for idx in keep_idx:
                c = fp.candidates[idx]
                pts = list(c.points())
                # Subsample every 2 steps (0.20 s) + endpoint -> ~19 knots
                sub = pts[::2]
                if sub[-1][0] != pts[-1][0]:
                    sub.append(pts[-1])
                xyhs = bytearray()
                for pt in sub:
                    xyhs.extend(struct.pack(
                        "<hhhB",
                        max(-32767, min(32767, round((pt[1] - ep.x) * 50))),
                        max(-32767, min(32767, round((pt[2] - ep.y) * 50))),
                        max(-32767, min(32767, round(pt[4] * 1000))),
                        max(0, min(255, round(max(0.0, pt[5]) * 5))),  # 0.2 m/s steps, up to 51 m/s
                    ))
                packed.append([
                    1 if idx == fp.selected else 0,
                    c.label,
                    c.violations,
                    round(c.cost_total, 2),
                    round(min(9.9, c.min_static_gap), 2),
                    round(min(9.9, c.min_dynamic_gap), 2),
                    round(c.first_dynamic_t, 1) if c.first_dynamic_t >= 0 else -1,
                    c.conflict_handle,
                    round(c.max_tracking_err, 2),
                    round(pts[-1][11], 1),  # travel distance
                    round(pts[-1][5], 1),   # end speed
                    [round(c.cost_progress, 2), round(c.cost_speed, 2), round(c.cost_lane, 2),
                     round(c.cost_comfort, 2), round(c.cost_static_buf, 2), round(c.cost_dyn_risk, 2)],
                    b64encode(xyhs).decode("ascii"),
                ])
            frames[fp.frame].setdefault("traj", {})[m] = [fp.status, packed]

        summary["stats"][m] = dict(
            feasible=feas_n,
            fallback=fb_n,
            total_us_med=round(statistics.median(tot_us), 1) if tot_us else 0.0,
            fallback_frame=worst_fb_frame,
        )
    return summary


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runs", type=Path, nargs="+")
    parser.add_argument("--frame", type=int, help="inspect a single frame in detail (first run)")
    parser.add_argument("--stride", type=int, default=5)
    parser.add_argument("--speed", type=float, default=18.0)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()

    exe = planner_exe()
    if args.frame is not None:
        for tm in ("envelope", "axles"):
            inspect_frame(args.runs[0], args.frame, traj_model=tm, pred_model="road",
                          desired_speed=args.speed, exe=exe)
        return

    configs = [
        ("T1_env+P3_road", dict(traj_model="envelope", pred_model="road", use_prev_plan=False)),
        ("T2_axles+P1a_cv", dict(traj_model="axles", pred_model="cv_raw", use_prev_plan=False)),
        ("T2_axles+P3_road", dict(traj_model="axles", pred_model="road", use_prev_plan=False)),
        ("T2_axles+P3_road+prev", dict(traj_model="axles", pred_model="road", use_prev_plan=True)),
    ]
    report = {}
    for name, kw in configs:
        res = evaluate_corpus(args.runs, desired_speed=args.speed, stride=args.stride, exe=exe, **kw)
        report[name] = res
        t = res["timings_us"]
        print(f"\n=== {name} (n={res['frames']} matched frames) ===")
        print(f"  Feasible: {res['feasible_pct']:.1f}% ({res['statuses']})  mean_cands={res['mean_cands']}  "
              f"switch_rate={res['family_switch_pct']:.1f}%  skid={res['skid_frame_pct']:.1f}%  trk={res['tracking_err_med_p95']}")
        print(f"  GT future collision rate (open-loop): 1s={res['gt_collision_pct']['1.0']}%  "
              f"2s={res['gt_collision_pct']['2.0']}%  3s={res['gt_collision_pct']['3.0']}%")
        print(f"  Chosen profiles: {res['chosen_profiles']}")
        print(f"  Runtime med/p95 (us): total={t['total']['med']}/{t['total']['p95']} "
              f"(pred={t['pred']['med']}, path={t['path']['med']}, gen={t['gen']['med']}, eval={t['eval']['med']})")

    if args.output:
        args.output.write_text(json.dumps(report, indent=2, allow_nan=False), encoding="utf-8")


if __name__ == "__main__":
    main()
