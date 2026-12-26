"""Judge the paired sips from both timelines. A cleared slot or a "completed" from the mod proves nothing here: clip time,
the copy's playback and the walk are recomputed from the samples of each client."""
import math

ENDS = ("none", "completed", "not-ready", "not-assigned", "stand-ended", "no-clip", "frozen", "cut", "danger",
        "replaced", "unavailable", "lost", "world-changed", "no-drink", "drink-lost")
WANDER = 912
# act -> (clip index, how the mod may report its end)
SIP = {
    "drink2-cold": (0, {"completed"}),
    "drink-released": (1, {"completed"}),
    "owner-shot": (0, {"danger"}),
    "peer-shot": (0, {"danger"}),
    "shot-standing": (0, {"danger"}),
    "new-order": (0, {"cut", "replaced"}),
    "early-cut": (0, {"cut"}),
    "late-view": (0, {"completed"}),
}
DRINK = {
    "man": (0, {"completed"}),
    "woman": (0, {"completed"}),
    "short-clip": (1, {"completed"}),
    "raise-shot": (0, {"danger"}),
    "lower-shot": (0, {"danger"}),
    "switched-off": (0, {"unavailable"}),
    "dies": (0, {"lost", "danger"}),
    "removed": (0, {"lost"}),
    "handed-over": (0, {"lost"}),
    "goes-away": (0, {"completed"}),
    "kept-drink": (0, {"completed"}),
}
SCENARIOS = {"lively-peds/paired-sip": SIP, "lively-peds/paired-drink": DRINK}
ROAM_SCENARIOS = {"lively-peds/paired-roam", "lively-peds/paired-far"}
ROUTINE_SCENARIOS = {"lively-peds/paired-routines", "lively-peds/paired-routines-noifp"}
WITHOUT_MOD = {("lively-peds/paired-drink", "observer"), ("lively-peds/paired-routines-noifp", "observer")}  # the client alone has to show the can / ignore unknown IFP
ACTS = SIP | DRINK
NEW_ID = {"late-view", "goes-away"}         # no onlooker for a while: the walker loses its ID and gets another
WALKER_GONE = {"dies", "removed", "handed-over"}
PEER_SHOOTS = {"peer-shot", "lower-shot"}
COMPLETE = {name for name, (_, ends) in ACTS.items() if ends == {"completed"}}
# CTimer::UpdateVariables (0x5618D0) limits ms_fTimeStep to 3.0, and 0x535F94 gives the animations that times 0.02 s
MAX_STEP_MS = 60
RATE = .85, 1.15       # clip time per game time; 1.00 to 1.01 was measured
END_SLACK = .15        # s, a tick and the fade at the end of a clip
MIRROR_LAG = .5        # s between the owner's clip and the copy's at the same moment
MIRROR_STOP_MS = 800   # for the copy to let a cut clip go
GRIP = .2              # m from the hand bone of the frame before (see grips): the can hangs 0.14 m from it
BONES = .05, 1.2       # m from the hand to the head. The bones of a ped that is not drawn are all in one place
BODY = 1.5             # m from the ped: farther off, a can is in nobody's hand, whatever its bones say
UNSEEN = .2            # of the samples of a clip may come without a hand to measure
MOUTH = .35            # m from the head bone at the sip
OWNER_CLEAR_MS = 100   # the mod removes the can in the tick that ends the sip
OBSERVER_CLEAR_MS = 600  # a scan every 100 ms, the way over, and a frame
OBSERVER_SHOWS_MS = 600  # the same for its appearance
STRAY_MS = 300         # a can that nobody holds


def verify(artifacts, result, rows):
    raise ValueError("lively-peds has paired cases only: use --coop")


def playing(rows, clip):
    """Samples in which that clip runs, not those in which it fades out."""
    return [r for r in rows if r["ped"] and r["ped"]["clip"] == clip and r["ped"]["blend_delta"] >= 0]


def progress(rows, clip):
    """What the clip did on one client: how far it got, at which rate, how often it began."""
    seen = playing(rows, clip)
    if not seen:
        return None
    times = [r["ped"]["clip_s"] for r in seen]
    span = sum(min(b["game_ms"] - a["game_ms"], MAX_STEP_MS) for a, b in zip(seen, seen[1:])) / 1000
    raw = (seen[-1]["game_ms"] - seen[0]["game_ms"]) / 1000
    origins = {}  # each body by itself: an observer who left and came back sees another copy, at its owner's place
    return dict(first_s=times[0], last_s=max(times), total_s=seen[0]["ped"]["clip_total"],
                samples=len(set(times)), blend=max(r["ped"]["blend"] for r in seen),
                rate=round((max(times) - times[0]) / span, 3) if span else 0,
                uncapped_rate=round((max(times) - times[0]) / raw, 3) if raw else 0,
                starts=1 + sum(b < a - .25 for a, b in zip(times, times[1:])),
                moved_m=round(max(math.dist(origins.setdefault(r["handle"], r["ped"]["pos"])[:2], r["ped"]["pos"][:2])
                                  for r in seen), 3), bodies=len(origins),
                from_tick=seen[0]["tick"], to_tick=seen[-1]["tick"])


def played(name, p, problems, *, whole):
    if not p:
        problems.append(f"{name}: the clip never played")
        return
    if p["samples"] < 5 or not RATE[0] <= p["rate"] <= RATE[1]:
        problems.append(f"{name}: the clip did not advance normally ({p['samples']} positions, rate {p['rate']})")
    if p["starts"] != 1:
        problems.append(f"{name}: the clip began {p['starts']} times")
    if whole and p["last_s"] < p["total_s"] - END_SLACK:
        problems.append(f"{name}: the clip stopped at {p['last_s']:.2f} of {p['total_s']:.2f} s")


def walked(rows, metres=1.5, ms=800):
    """The best uninterrupted walk under the walker's own wander."""
    best, start = 0, None
    for r in rows:
        ped = r["ped"]
        if not ped or ped["move"] != 4 or ped["slots"][:3] != [-1] * 3 or WANDER not in ped["slots"][3:]:
            start = None
            continue
        start = start or r
        if r["game_ms"] - start["game_ms"] >= ms:
            best = max(best, math.dist(start["ped"]["pos"][:2], ped["pos"][:2]))
    return round(best, 2) if best >= metres else 0


def lag(owner, observer, clip):
    """Largest distance between the two clip times at the same moment. Both games run on one PC and share its tick."""
    mine = {r["tick"]: r["ped"]["clip_s"] for r in playing(owner, clip)}
    worst = None
    for r in playing(observer, clip):
        near = min(mine, key=lambda t: abs(t - r["tick"]), default=None)
        if near is not None and abs(near - r["tick"]) <= 60 and r["ped"]["blend"] >= .3:
            worst = max(worst or 0, abs(mine[near] - r["ped"]["clip_s"]))
    return None if worst is None else round(worst, 3)


def grips(rows):
    """Each row with [metres from the hand, metres from the head] of its cans; inf: in nobody's hand, None: not measured.

    A sample is taken after the game has moved the ped and before it draws: the can is still where it was drawn last, in
    the hand of the frame before. In the first run of 2026-12-26 its way to the head fitted the hand of that frame to
    0.02 m (median), and that of its own frame to 0.12 m only, on both clients."""
    peds = {r["frame"]: r["ped"] for r in rows if r["ped"]}
    out = []
    for r in rows:
        then, cans = peds.get(r["frame"] - 1), []
        body = then or r["ped"]
        for c in r["cans"]:
            if not c["visible"] or not body or math.dist(c["pos"], body["pos"]) > BODY:
                cans.append((math.inf, math.inf))
            elif then and BONES[0] <= math.dist(then["hand"], then["head"]) <= BONES[1]:
                cans.append((math.dist(c["pos"], then["hand"]), math.dist(c["pos"], then["head"])))
            else:
                cans.append(None)
        out.append((r, cans))
    return out


def drinks(name, role, rows, start, ended, clip):
    """Where the can was on one client. start and ended are ticks of the owner's clip; both games share the PC's clock."""
    problems = []
    most = max((len(r["cans"]) for r in rows), default=0)
    if most > 1:
        problems.append(f"{role}: {most} cans at once")
    if any(r["cans"] for r in rows if r["tick"] < start - 50):
        problems.append(f"{role}: a can before the clip")
    late = [r["tick"] - ended for r in rows if r["cans"] and r["tick"] > ended]
    if late and max(late) > (OWNER_CLEAR_MS if role == "owner" else OBSERVER_CLEAR_MS):
        problems.append(f"{role}: a can {max(late)} ms after the end")
    measured = grips(rows)
    stray, since = 0, None
    for r, cans in measured:
        since = (since or r["tick"]) if any(c and c[0] > GRIP for c in cans) else None
        stray = max(stray, r["tick"] - since if since else 0)
    if stray > STRAY_MS:
        problems.append(f"{role}: a can in nobody's hand for {stray} ms")

    leaves = next((r["tick"] for r in rows if r["event"] == "going away"), math.inf)
    shown = [(r, cans) for r, cans in measured if r in playing(rows, clip) and r["tick"] <= ended and r["tick"] < leaves]
    out = dict(clear_ms=max(late, default=0), stray_ms=stray)
    if shown:
        begin = shown[0][0]["tick"]
        first = next((r["tick"] for r, cans in shown if cans), None)
        out["appears_ms"] = None if first is None else first - begin
        due = [cans for r, cans in shown if r["tick"] >= begin + (50 if role == "owner" else OBSERVER_SHOWS_MS)]
        unseen = sum(None in cans for cans in due)
        empty = sum(None not in cans and not any(c[0] <= GRIP for c in cans) for cans in due)
        out["measured"] = [len(due) - unseen, len(due)]
        if empty > .05 * len(due):
            problems.append(f"{role}: no can in the hand in {empty} of {len(due)} samples of the clip")
        if unseen > UNSEEN * len(due):
            problems.append(f"{role}: the hand could not be measured in {unseen} of {len(due)} samples of the clip")
        curve = [(r["ped"]["clip_s"], *c) for r, cans in shown for c in cans if c and c[0] <= GRIP]
        if curve:
            near = min(curve, key=lambda c: c[2])
            out.update(hand_m=[round(f(c[1] for c in curve), 3) for f in (min, max)],
                       head_m=dict(first=round(curve[0][2], 3), nearest=round(near[2], 3), at_s=round(near[0], 2),
                                   last=round(curve[-1][2], 3)))
            if name in COMPLETE - NEW_ID and (near[2] > MOUTH or curve[-1][2] < near[2] + .1):
                problems.append(f"{role}: the can did not go to the mouth and down again: {out['head_m']}")
    if any(c["type"] != 6 for r in rows for c in r["cans"]):
        problems.append(f"{role}: a can that a save would keep")
    return out, problems


def judge(name, owner, observer, local):
    clip, expected = ACTS[name]
    problems, untested = [], []
    # walkers that reacted to something else before the sip was asked for: listed, not judged
    asked = next((i for i, r in enumerate(owner) if r["phase"] or r["event"] in ("requested", "sip ended")), 0)
    dropped = [i for i in range(asked) if owner[i]["event"] == "disturbed before the sip"]
    replaced = [dict(tick=owner[i]["tick"], ped=owner[i]["ped"]) for i in dropped]
    owner = owner[dropped[-1] + 1:] if dropped else owner
    ended = next((r for r in owner if r["event"] == "sip ended"), None)
    if not ended:
        return dict(replaced=replaced, problems=["the act did not run to its end"], untested=[])
    before, after = owner[:owner.index(ended) + 1], owner[owner.index(ended) + 1:]
    end = ENDS[ended["end"]]
    mine, copy = progress(before, clip), progress(observer, clip)
    out = dict(replaced=replaced, end=end, net_id=ended["sip_net"], clip_s=ended["sip_s"], clip_total=ended["sip_total"],
               prepare_ms=ended["prepare_ms"], stand_ms=ended["stand_ms"], slot_ms=ended["slot_ms"],
               blocker=ended["blocker"], owner=mine, mirror=copy, lag_s=lag(owner, observer, clip))
    if end not in expected:
        problems.append(f"ended as {end}, expected {' or '.join(sorted(expected))}")

    # one actor for the whole act, owned by the same player on both clients
    for role, rows in (("owner", owner), ("observer", observer)):
        if name in NEW_ID:  # without an onlooker it has no ID, and then a new one: judge from the sip on
            rows = [r for r in rows if r["ped"] and r["tick"] >= next((x["tick"] for x in owner if x["phase"]), 0)]
        actors = {(r["ped"]["owner"], r["ped"]["net_id"]) for r in rows if r["ped"] and r["ped"]["net_id"]}
        if name == "goes-away":  # a new ID, but the same player's
            actors = {(o, ended["sip_net"]) for o, _ in actors}
        if name == "handed-over" and role == "observer":
            if not any(o != local for o, _ in actors):
                problems.append("the walker never changed hands")
        elif actors - {(local, ended["sip_net"])}:
            problems.append(f"{role}: the actor changed: {sorted(actors)}")
    if len({r["handle"] for r in owner if r["ped"] and r["ped"]["net_id"]}) > 1:
        problems.append("owner: the handle changed")
    if name != "dies" and any(r["ped"] and not r["ped"]["alive"] for r in owner):
        problems.append("the walker died")
    if any(WANDER not in r["ped"]["slots"][3:] for r in before if r["ped"] and r["phase"] >= 2):
        problems.append("the wander was displaced during the sip")

    if name == "raise-shot":  # over before the clip could be measured
        if not mine:
            problems.append("owner: the clip never played")
    elif name != "shot-standing":
        played("owner", mine, problems, whole=name in COMPLETE)
        if mine and mine["moved_m"] > .3 and name != "dies":
            problems.append(f"owner: slid {mine['moved_m']} m during the clip")
        if name not in NEW_ID:
            played("mirror", copy, problems, whole=name in COMPLETE)
        if copy and copy["moved_m"] > .5 and name != "dies":
            problems.append(f"mirror: slid {copy['moved_m']} m during the clip")
        if copy and copy["blend"] < .9:
            problems.append(f"mirror: blended in to {copy['blend']:.2f} only")
        if out["lag_s"] is not None and out["lag_s"] > MIRROR_LAG:
            problems.append(f"mirror: {out['lag_s']} s away from the owner's clip")
    elif mine or copy:
        problems.append("a clip played although the danger came first")

    if name not in COMPLETE:
        if ended["sip_total"] and ended["sip_s"] >= ended["sip_total"] - END_SLACK:
            problems.append("the interruption came after the clip's end")
        if playing(after, clip):
            problems.append("owner: the clip came back after the interruption")
        if copy and copy["to_tick"] - ended["tick"] > MIRROR_STOP_MS:
            problems.append(f"mirror: the clip went on {copy['to_tick'] - ended['tick']} ms after the interruption")
    if name.endswith("-shot") or name == "shot-standing":
        shooter = observer if name in PEER_SHOOTS else owner
        pull = next((r for r in shooter if r["event"] == "trigger pulled"), None)
        shot = pull and next((r for r in shooter if r["tick"] >= pull["tick"] and r["ammo"] < pull["ammo"]), None)
        if not shot:
            problems.append("no shot left the gun: the danger was not tested")
        else:
            out["reaction_ms"] = ended["tick"] - shot["tick"]
        spot = ended["ped"] and ended["ped"]["pos"]
        out["fled_m"] = round(max((math.dist(spot[:2], r["ped"]["pos"][:2]) for r in after if spot and r["ped"]), default=0), 2)
        if out["fled_m"] < 1.5:
            problems.append(f"the walker moved {out['fled_m']} m after the shot")
    elif name not in WALKER_GONE:
        out["walk_m"] = walked(after)
        if name == "new-order":  # the order is another script's: what follows it is not ours to restore
            if not out["walk_m"]:
                untested.append("no wander within 12 s of the foreign order")
        elif not out["walk_m"]:
            problems.append("no recovery: the walker did not walk 1.5 m over 0.8 s under its wander")

    if name == "drink2-cold":
        for role, rows in (("owner", owner), ("observer", observer)):
            first = next((r for r in rows if r["ped"]), None)
            loaded = next((r for r in rows if r["block"]), None)
            if not first or first["block"]:
                untested.append(f"{role}: the clip's block was already in memory")
            else:
                out[f"{role}_loaded_ms"] = loaded and loaded["tick"] - first["tick"]
    if name == "late-view":
        back = next((r for r in observer if r["event"] == "coming back"), None)
        gone = next((r for r in observer if r["event"] == "out of sight"), None)  # until then it saw the walker appear
        if not back or not gone or any(r["ped"] for r in observer[observer.index(gone):observer.index(back)]):
            problems.append("mirror: it was in sight before the entry")
        elif not copy:
            untested.append("the copy appeared after the clip was over")
        else:
            out["entry_ms"] = copy["from_tick"] - back["tick"]
            played("mirror", copy, problems, whole=True)
            if copy["first_s"] < .2:
                problems.append(f"mirror: the clip began anew at {copy['first_s']:.2f} s")
            elif copy["first_s"] < 1:
                untested.append(f"the observer was back at {copy['first_s']:.2f} s already, not in the middle of the clip")
    if copy and playing([r for r in observer if r["event"] == "mirror moved"], clip):
        problems.append("mirror: it walked off with the clip still playing")
    if name not in ("new-order", "dies", "removed", "goes-away") and not any(r["event"] == "mirror moved" for r in observer):
        problems.append("mirror: the copy did not move on")
    if name != "shot-standing":
        start = next((r["tick"] for r in owner if r["phase"] == 3), ended["tick"])
        found = {}
        for role, rows in (("owner", owner), ("observer", observer)):
            out[role + "_can"], found[role] = drinks(name, role, rows, start, ended["tick"], clip)
        if name == "kept-drink":  # the control: the mod left the can behind because it was told to
            out["control"] = [p for bad in found.values() for p in bad]
            for role, bad in found.items():
                if not any("after the end" in p for p in bad):
                    problems.append(f"{role}: the can left behind on purpose went unnoticed")
        else:
            problems += found["owner"] + found["observer"]
            if ended["made"] and not any(r["cans"] for r in owner):
                problems.append("owner: the can was never seen")
        last = owner[-1]
        if last["drink_out"]:
            problems.append("the mod still had the can at the end")
    elif any(r["cans"] for r in owner + observer):
        problems.append("a can although the danger came first")
    return out | dict(problems=problems, untested=untested)


def verify_roam(artifacts, report, results, rows):
    """Judge natural free-roam (`paired-roam`) and distant-guest convergence (`paired-far`) runs."""
    scenario = report["scenario"]
    far = scenario == "lively-peds/paired-far"
    local = report["clients"]["owner"]["local"]
    own = [r for r in rows["owner"] if "ped" in r]
    seen = [r for r in rows["observer"] if "ped" in r]
    problems, untested = [], []

    start_ev = "far started" if far else "auto started"
    ended = next((r for r in own if r["event"] == "sip completed"), None) or next(
        (r for r in reversed(own) if r["event"] == "sip interrupted"), None)
    started = next((r for r in reversed(own) if r["event"] == start_ev
                    and (not ended or r["tick"] <= ended["tick"])), None)
    if not started or not ended:
        report.update(verdict="FAIL", step="roam",
                      actual="no unforced drink break ran to completion")
        return

    before_end = [r for r in own if started["tick"] <= r["tick"] <= ended["tick"]]
    after_end = [r for r in own if r["tick"] > ended["tick"]]
    clip = next((r["ped"]["clip"] for r in before_end if r["ped"] and r["ped"]["clip"] >= 0), 0)
    mine = progress(before_end, clip)
    copy = progress([r for r in seen if r["tick"] >= started["tick"]], clip)
    end_name = ENDS[ended["end"]] if 0 <= ended["end"] < len(ENDS) else "unknown"

    # Stats from right before disable/reset (reset clears stats counters).
    pre_reset = [r for r in own if r["event"] == "disabled and reset"]
    stat_row = own[own.index(pre_reset[0]) - 1] if pre_reset and own.index(pre_reset[0]) > 0 else ended
    obs_last = seen[-1] if seen else {}
    own_last = own[-1] if own else {}

    out = dict(
        mode="far" if far else "roam",
        end=end_name,
        started_net=started["ped"]["net_id"] if started["ped"] else 0,
        ended_net=ended["sip_net"],
        start_peer_dist=started.get("peer_dist"),
        handle=started["handle"],
        model=started["ped"]["model"] if started["ped"] else -1,
        owner=mine,
        mirror=copy,
        lag_s=lag(before_end, [r for r in seen if r["tick"] >= started["tick"]], clip),
        walk_m=walked(after_end),
        stats={k: stat_row.get(k) for k in ("scans", "candidates", "eligible", "auto_started",
                                             "completed", "interrupted", "pre_refused", "recovered",
                                             "ped_cd", "area_cd", "skipped")},
    )

    if end_name != "completed":
        problems.append(f"unforced break ended as {end_name}, expected completed")
    if stat_row.get("scans", 0) < 2 or stat_row.get("auto_started", 0) < 1:
        problems.append(f"scheduler did not start automatically (scans={stat_row.get('scans')}, auto={stat_row.get('auto_started')})")
    if not far and not stat_row.get("skipped"):
        problems.append("no refusal counts recorded on the busy street")
    if far:
        if out["started_net"] != 0:
            problems.append(f"far start expected net_id 0, got {out['started_net']}")
        if (out["start_peer_dist"] or 0) < 400:
            problems.append(f"far start peer distance too close: {out['start_peer_dist']} m")
        announced = next((r for r in before_end if r["event"] == "announced"), None)
        if not announced or not announced["ped"] or not announced["ped"]["net_id"]:
            problems.append("walker never transitioned from ID 0 to announced on approach")
        else:
            out["announced_net"] = announced["ped"]["net_id"]
            if announced["handle"] != out["handle"] or announced["ped"]["model"] != out["model"]:
                problems.append("walker handle or model changed on ID 0 -> announced transition")

    # Handle and model stability across the entire active break.
    handles = {r["handle"] for r in before_end if r["ped"]}
    models = {r["ped"]["model"] for r in before_end if r["ped"]}
    if len(handles) != 1 or len(models) != 1:
        problems.append(f"owner actor identity unstable: handles={sorted(handles)} models={sorted(models)}")

    played("owner", mine, problems, whole=True)
    if mine and mine["moved_m"] > 0.3:
        problems.append(f"owner: slid {mine['moved_m']} m during the clip")
    if copy:
        played("mirror", copy, problems, whole=not far)
        if copy["moved_m"] > 0.5:
            problems.append(f"mirror: slid {copy['moved_m']} m during the clip")
        if out["lag_s"] is not None and out["lag_s"] > MIRROR_LAG:
            problems.append(f"mirror: {out['lag_s']} s away from the owner's clip")
    else:
        problems.append("mirror: the clip never played")

    # Mirror must never schedule a competing break on the owner's walker.
    if any(r["ped"] and r.get("phase", 0) >= 2 and r.get("sip_handle") == r["handle"] for r in seen):
        problems.append("observer scheduler targeted the mirrored walker")

    # Can lifecycle on owner and observer. Both clients run LivelyPeds.asi with Auto=1, so when the
    # observer's own scheduler is simultaneously running a break on a different civilian, exclude at
    # most one far (> BODY) can during the peer's drink_out window (+ replication clear margin).
    peer_drink_ticks = [r["tick"] for r in seen if r.get("drink_out")]

    def peer_busy(tick):
        return any(t - 100 <= tick <= t + OBSERVER_CLEAR_MS for t in peer_drink_ticks)

    def without_peer_can(rows_in):
        if not peer_drink_ticks:
            return rows_in
        filtered = []
        for r in rows_in:
            cans = r["cans"]
            if cans and peer_busy(r["tick"]):
                ped = r["ped"]
                dropped = False
                kept = []
                for c in cans:
                    if not dropped and (not ped or math.dist(c["pos"], ped["pos"]) > BODY):
                        dropped = True
                        continue
                    kept.append(c)
                if dropped:
                    r = r | dict(cans=kept)
            filtered.append(r)
        return filtered

    clip_start = next((r["tick"] for r in before_end if r["phase"] == 3), ended["tick"])
    can_window_own = without_peer_can([r for r in own if r["tick"] >= started["tick"]])
    obs_start = next((x["tick"] + 150 for x in seen if x["event"] == "approaching"), started["tick"]) if far else started["tick"]
    can_window_obs = without_peer_can([r for r in seen if r["tick"] >= obs_start])
    out["owner_can"], bad_own = drinks("man", "owner", can_window_own, clip_start, ended["tick"], clip)
    out["observer_can"], bad_obs = drinks("late-view" if far else "man", "observer", can_window_obs, clip_start, ended["tick"], clip)
    problems += bad_own + bad_obs

    # Recovery after break.
    if not out["walk_m"]:
        problems.append("no recovery: the walker did not walk 1.5 m over 0.8 s under its wander")

    # Disable / reset cleanliness (no retained resources).
    post_disable = own[own.index(pre_reset[0]):] if pre_reset else []
    if not post_disable or not any(r["event"] == "disable verified" for r in post_disable):
        problems.append("disable/reset verification did not complete")
    else:
        for r in post_disable[1:]:
            own_cans = without_peer_can([r])[0]["cans"]
            if r["auto_on"] or r["phase"] or r["drink_out"] or own_cans or r["ped_cd"] or r["area_cd"]:
                problems.append("retained state or can remained after disable/reset")
                break
        if any(without_peer_can([r])[0]["cans"] for r in seen if r["tick"] >= post_disable[-1]["tick"] - 500):
            problems.append("observer still showed a can after disable/reset")

    if own_last.get("made", 0) != own_last.get("removed", 0) + own_last.get("gone", 0):
        problems.append("cans made and removed do not add up")

    report["roam"] = out | dict(problems=problems, untested=untested)
    report["probes"] = {role: result["verdict"] for role, result in results.items()}
    report["cans"] = {k: own_last.get(k, 0) for k in ("made", "removed", "gone")}
    report["step"] = "roam"
    incomplete = [role for role, verdict in report["probes"].items() if verdict != "PASS"]
    if problems or incomplete:
        report.update(verdict="FAIL", actual="; ".join(problems) or f"probe incomplete: {incomplete}")
    else:
        report.update(verdict="PASS", actual=f"{scenario} passed ({out['stats'].get('auto_started', 0)} auto break, "
                      f"walk {out['walk_m']} m, skips {sum((out['stats'].get('skipped') or {}).values())})")


def verify_routines(artifacts, report, results, rows):
    own_all, obs_all = rows["owner"], rows["observer"]
    no_ifp = report["scenario"] == "lively-peds/paired-routines-noifp"
    acts = report["acts"] = {}
    problems = []

    for role in rows:
        for shot in (artifacts / role).glob("*.shot"):
            shot.replace(shot.with_suffix(".bmp"))

    def by_act(src, name):
        return [r for r in src if r.get("act") == name]

    def max_props(src):
        return max((len(r.get("props") or []) for r in src), default=0)

    def prop_hand_dists(src):
        ds = []
        for r in src:
            ped = r.get("ped")
            props = r.get("props") or []
            if ped and "rhand" in ped and len(props) == 1:
                ds.append(round(math.dist(props[0]["pos"], ped["rhand"]), 3))
        return ds

    def walk_disp(src):
        pts = [r["ped"]["pos"] for r in src if r.get("ped") and r["ped"].get("wander") == WANDER]
        if len(pts) < 2:
            return 0.0
        return round(math.dist(pts[0][:2], pts[-1][:2]), 3)

    # 1-2. Shopper exclusions
    if not no_ifp:
        for name, expected in (("shopper-night", "outside-hours"), ("shopper-outside", "outside-zone")):
            o = by_act(own_all, name)
            end = o[-1]["shop"]["end"] if o else None
            p = []
            if end != expected:
                p.append(f"expected {expected}, got {end}")
            if max_props(o) > 0:
                p.append("prop created despite exclusion")
            acts[name] = dict(end=end, problems=p)
            problems += [f"{name}: {x}" for x in p]

    # 3. Shopper live moving carry (+ custom lp_carry_bag clip=1)
    for name in ("shopper-walk",):
        o, s = by_act(own_all, name), by_act(obs_all, name)
        p = []
        ended = [r for r in o if r.get("event") == "ended"]
        post = [r for r in o if r.get("event") == "post"]
        active_o = [r for r in o if r["shop"]["phase"] == 3]
        st = ended[-1]["shop"] if ended else {}
        if st.get("end") != "completed":
            p.append(f"expected completed, got {st.get('end')}")
        if not st.get("gait"):
            p.append("gait not preserved")
        if st.get("walk_m", 0) < 1.0:
            p.append(f"walked only {st.get('walk_m', 0)} m during carry")
        own_carry = progress(active_o, 1)
        obs_carry = progress(s, 1)
        if not own_carry or own_carry["samples"] < 5:
            p.append("owner did not play custom lp_carry_bag clip")
        if no_ifp:
            if obs_carry is not None:
                p.append("observer unexpectedly played custom clip without IFP")
        else:
            if not obs_carry or obs_carry["samples"] < 5:
                p.append("observer did not replicate custom lp_carry_bag clip")
        o_hand = prop_hand_dists(active_o)
        s_hand = prop_hand_dists(s)
        if not o_hand:
            p.append("owner never saw bag prop")
        if not s_hand:
            p.append("observer never saw bag prop")
        if max_props(o) > 1 or max_props(s) > 1:
            p.append(f"duplicate bag prop (owner={max_props(o)}, obs={max_props(s)})")
        if post and max_props(post[-3:]) > 0:
            p.append("owner bag remained after completion")
        if s and max_props(s[-3:]) > 0:
            p.append("observer bag remained after completion")
        rec_m = walk_disp(post)
        if rec_m < 1.5:
            p.append(f"recovery walk {rec_m} m < 1.5 m")
        acts[name] = dict(end=st.get("end"), gait=st.get("gait"), carry_walk_m=st.get("walk_m"),
                          owner_clip=own_carry, mirror_clip=obs_carry, recovery_m=rec_m,
                          owner_hand_m=[min(o_hand), max(o_hand)] if o_hand else None,
                          obs_hand_m=[min(s_hand), max(s_hand)] if s_hand else None, problems=p)
        problems += [f"{name}: {x}" for x in p]

    # 4-8. Interruptions, faults, exclusions (full suite only)
    if not no_ifp:
        for name in ("shopper-shot",):
            o, s = by_act(own_all, name), by_act(obs_all, name)
            p = []
            ended = [r for r in o if r.get("event") == "ended"]
            post = [r for r in o if r.get("event") == "post"]
            end = ended[-1]["shop"]["end"] if ended else None
            if end not in ("danger", "running", "replaced"):
                p.append(f"expected danger/running interruption, got {end}")
            if post and max_props(post[-3:]) > 0:
                p.append("owner bag remained after shot")
            if s and max_props(s[-3:]) > 0:
                p.append("observer bag remained after shot")
            acts[name] = dict(end=end, problems=p)
            problems += [f"{name}: {x}" for x in p]

        for name in ("shopper-fault-keep-bag",):
            o = by_act(own_all, name)
            post = [r for r in o if r.get("event") == "post"]
            leaked = bool(post and max_props(post) >= 1 and post[0]["shop"]["prop_out"] == 1)
            p = [] if leaked else ["negative control failed: leaked bag not observed"]
            acts[name] = dict(fault_detected=leaked, problems=p)
            problems += [f"{name}: {x}" for x in p]

        for name, expected in (("cleaner-afternoon", "outside-hours"), ("cleaner-outside", "outside-zone"),
                               ("cleaner-occupied", "spot-occupied")):
            o = by_act(own_all, name)
            end = o[-1]["clean"]["end"] if o else None
            p = []
            if end != expected:
                p.append(f"expected {expected}, got {end}")
            if max_props(o) > 0:
                p.append("mop created despite exclusion")
            acts[name] = dict(end=end, problems=p)
            problems += [f"{name}: {x}" for x in p]

    # 9. Cleaner live scheduled sweep (+ custom lp_sweep_loop clip=0)
    for name in ("cleaner-sweep",):
        o, s = by_act(own_all, name), by_act(obs_all, name)
        p = []
        ended = [r for r in o if r.get("event") == "ended"]
        post = [r for r in o if r.get("event") == "post"]
        st = ended[-1]["clean"] if ended else {}
        if st.get("end") != "completed":
            p.append(f"expected completed, got {st.get('end')}")
        if st.get("claim") != 0 or st.get("rsent", 0) < 1:
            p.append("spot lease not released on completion")
        own_clip = progress(o, 0)
        obs_clip = progress(s, 0)
        played("owner", own_clip, p, whole=True)
        if no_ifp:
            if obs_clip is not None:
                p.append("observer unexpectedly played custom sweep clip without IFP")
        else:
            played("mirror", obs_clip, p, whole=True)
        o_hand = prop_hand_dists([r for r in o if r["clean"]["phase"] == 3])
        s_hand = prop_hand_dists(s)
        if not o_hand:
            p.append("owner never saw mop prop")
        if not s_hand:
            p.append("observer never saw mop prop")
        if post and max_props(post[-3:]) > 0:
            p.append("owner mop remained after sweep")
        if s and max_props(s[-3:]) > 0:
            p.append("observer mop remained after sweep")
        rec_m = walk_disp(post)
        if rec_m < 1.5:
            p.append(f"recovery walk {rec_m} m < 1.5 m")
        acts[name] = dict(end=st.get("end"), owner_clip=own_clip, mirror_clip=obs_clip, recovery_m=rec_m,
                          owner_hand_m=[min(o_hand), max(o_hand)] if o_hand else None,
                          obs_hand_m=[min(s_hand), max(s_hand)] if s_hand else None, problems=p)
        problems += [f"{name}: {x}" for x in p]

    # 10-12. Cleaner shot, contention, fault (full suite only)
    if not no_ifp:
        for name in ("cleaner-shot",):
            o, s = by_act(own_all, name), by_act(obs_all, name)
            p = []
            ended = [r for r in o if r.get("event") == "ended"]
            post = [r for r in o if r.get("event") == "post"]
            st = ended[-1]["clean"] if ended else {}
            if st.get("end") not in ("danger", "replaced", "cut"):
                p.append(f"expected danger interruption, got {st.get('end')}")
            if st.get("claim") != 0:
                p.append("spot claim not released after shot")
            if post and max_props(post[-3:]) > 0:
                p.append("owner mop remained after shot")
            if s and max_props(s[-3:]) > 0:
                p.append("observer mop remained after shot")
            acts[name] = dict(end=st.get("end"), problems=p)
            problems += [f"{name}: {x}" for x in p]

        for name in ("cleaner-contend",):
            o, s = by_act(own_all, name), by_act(obs_all, name)
            p = []
            oe = [r for r in o if r.get("event") == "ended"]
            se = [r for r in s if r.get("event") == "ended"]
            o_end = oe[-1]["clean"]["end"] if oe else None
            s_end = se[-1]["clean"]["end"] if se else None
            both_done = (o_end == "completed" and s_end == "completed")
            one_won = (o_end == "completed" and s_end in ("spot-claimed", "spot-yielded")) or (
                s_end == "completed" and o_end in ("spot-claimed", "spot-yielded"))
            if both_done or not one_won:
                p.append(f"expected exactly one winner and one yield/reject, got owner={o_end}, observer={s_end}")
            acts[name] = dict(owner_end=o_end, observer_end=s_end, problems=p)
            problems += [f"{name}: {x}" for x in p]

        for name in ("cleaner-fault-keep-prop",):
            o = by_act(own_all, name)
            post = [r for r in o if r.get("event") == "post"]
            leaked = bool(post and max_props(post) >= 1 and post[0]["clean"]["prop_out"] == 1)
            p = [] if leaked else ["negative control failed: leaked mop not observed"]
            acts[name] = dict(fault_detected=leaked, problems=p)
            problems += [f"{name}: {x}" for x in p]

    report["probes"] = {role: result["verdict"] for role, result in results.items()}
    report["step"] = "routines"
    incomplete = [role for role, verdict in report["probes"].items() if verdict != "PASS"]
    if problems or incomplete:
        report.update(verdict="FAIL", actual="; ".join(problems) or f"probe incomplete: {incomplete}")
    else:
        report.update(verdict="PASS", actual=f"{len(acts)} routine acts passed (shopper + cleaner)")


def verify_pair(artifacts, report, results, rows):
    if report["scenario"] in ROAM_SCENARIOS:
        return verify_roam(artifacts, report, results, rows)
    if report["scenario"] in ROUTINE_SCENARIOS:
        return verify_routines(artifacts, report, results, rows)
    local = report["clients"]["owner"]["local"]
    acts = report["acts"] = {}
    for name in SCENARIOS[report["scenario"]]:
        # the setup row of an act may still show the previous one
        own, seen = ([r for r in rows[role] if r.get("act") == name and "ped" in r] for role in ("owner", "observer"))
        acts[name] = judge(name, own, seen, local)
    bottle = [r["ped"]["right_m"] for r in rows["owner"] if r.get("act") == "emote" and r.get("ped")]
    report["emote_hand_m"] = [min(bottle), max(bottle)] if bottle else None
    report["probes"] = {role: result["verdict"] for role, result in results.items()}
    for role in rows:
        for shot in (artifacts / role).glob("*.shot"):
            shot.replace(shot.with_suffix(".bmp"))
    last = [r for r in rows["owner"] if "made" in r][-1]
    report["cans"] = {k: last[k] for k in ("made", "removed", "gone")}
    without = (report["scenario"], "observer") in WITHOUT_MOD
    report["observer_has_mod"] = any(r.get("mod") for r in rows["observer"])
    report["step"] = "acts"
    failed = [f"{name}: {act['problems'][0]}" for name, act in acts.items() if act["problems"]]
    kept = "kept-drink" in acts
    if last["made"] != last["removed"] + last["gone"] + kept:
        failed.append(f"cans made and removed do not add up: {report['cans']}")
    if report["observer_has_mod"] == without:
        failed.append(f"the observer {'has' if without else 'lacks'} the mod")
    incomplete = [role for role, verdict in report["probes"].items() if verdict != "PASS"]
    if failed or incomplete:
        report.update(verdict="FAIL", actual="; ".join(failed) or f"probe incomplete: {incomplete}")
    else:
        report.update(verdict="PASS", actual=f"{len(acts)} acts as expected, untested: "
                      f"{sum(len(act['untested']) for act in acts.values())}")
