import copy
import tempfile
import unittest
from pathlib import Path

from tools.gameplay_tests import lively_peds, registry

TICK = 33
END = {name: i for i, name in enumerate(lively_peds.ENDS)}


def can(pos=None, **changes):
    """pos None: in the hand, see SipEvidence.act."""
    return dict(handle=1, type=6, visible=1, pos=pos) | changes


def ped(owner=0, net=5, lift=.45, pos=(0, 0, 0), **changes):
    """lift: how far the hand is below the head."""
    x, y, z = pos
    return dict(owner=owner, net_id=net, alive=1, pos=[x, y, z], move=4, slots=[-1, -1, -1, -1, 912], clip=-1, clip_s=0,
                clip_total=0, blend=0, blend_delta=0, head=[x, y, z + .7], hand=[x, y, z + .7 - lift]) | changes


def shift(pos, x=0, z=0):
    return [pos[0] + x, pos[1], pos[2] + z]


class SipEvidence(unittest.TestCase):
    """Two synthetic timelines of one act, then one change at a time that must be noticed."""

    def act(self, name, *, stop=None, total=3.33, entry=0.0):
        clip, ends = lively_peds.ACTS[name]
        owner, observer = [], []

        def add(rows, tick, event="sample", who=None, **more):
            cans = more.pop("cans", [])
            for c in cans:  # where the hand was in the frame before, as the game draws it
                hand = next((r["ped"]["hand"] for r in reversed(rows) if r["ped"] and r["tick"] < tick), [0, 0, .25])
                c["pos"] = c["pos"] or [hand[0] + .1, hand[1] + .1, hand[2]]
            rows.append(dict(event=event, tick=tick, frame=tick // TICK, game_ms=tick, act=name, block=1, ammo=17, handle=9, phase=0, end=0,
                             sip_net=5, sip_s=0, sip_total=0, prepare_ms=66, stand_ms=300, slot_ms=0, blocker="",
                             made=1, drink_out=0, cans=cans, ped=who) | more)

        add(owner, 0, who=ped(), block=0)
        add(observer, 0, "out of sight" if entry else "mirrored", who=None if entry else ped(), block=0)
        if entry:
            add(observer, 100, "coming back")
        length = stop or total
        tick = 1000
        if name == "shot-standing":
            add(owner, tick, who=ped(move=1, slots=[-1, 203, -1, -1, 912]), phase=2)
            length = 0
        for i in range(int(length * 1000 / TICK) + 1 if length else 0):
            tick, t = 1000 + i * TICK, i * TICK / 1000
            shape = dict(move=1, clip=clip, clip_total=total, blend=min(1, t * 8), blend_delta=8)
            shape["lift"] = .2 if .3 < t < 1 else .7  # half a metre in one frame: the can is a frame behind
            add(owner, tick, who=ped(clip_s=t, slots=[-1, 401, -1, -1, 912], **shape), phase=3, cans=[can()])
            if t >= entry + .1:
                add(observer, tick, who=ped(clip_s=t - .05, **shape), cans=[can()] if t >= entry + .3 else [])
        if name.endswith("-shot") or name == "shot-standing":
            shooter = observer if name in lively_peds.PEER_SHOOTS else owner
            add(shooter, tick, "trigger pulled", who=ped())
            add(shooter, tick + 5, who=ped(), ammo=16)
        tick += TICK
        add(owner, tick, "sip ended", who=ped(), end=END[sorted(ends)[0]], sip_s=length, sip_total=total if length else 0)
        kept = name == "kept-drink"
        for i in range(1, 60):
            pos = [i * .05, 0, 0]
            gone = name in lively_peds.WALKER_GONE
            add(owner, tick + i * TICK, who=None if gone else ped(pos=pos), cans=[can()] if kept else [])
            theirs = ped(1 if name == "handed-over" else 0, pos=pos)
            add(observer, tick + i * TICK, who=theirs, cans=[can()] if kept or i < 5 and length else [])
        add(observer, tick + 60 * TICK, "mirror moved", who=ped(pos=[3, 0, 0]))
        return owner, observer

    def judge(self, name, owner, observer):
        return lively_peds.judge(name, owner, observer, 0)

    def rejects(self, text, name, owner, observer):
        self.assertTrue(any(text in p for p in self.judge(name, owner, observer)["problems"]),
                        f"{text!r} not in {self.judge(name, owner, observer)['problems']}")

    def test_good_acts_pass(self):
        for name in lively_peds.ACTS:
            with self.subTest(act=name):
                stop = None if name in lively_peds.COMPLETE else .7
                result = self.judge(name, *self.act(name, stop=stop, entry=1.2 if name == "late-view" else 0))
                self.assertEqual(result["problems"], [])
                self.assertEqual(result["untested"], [])

    def test_a_can_left_behind_is_noticed_on_either_client(self):
        for name in ("man", "removed", "dies", "switched-off", "raise-shot", "handed-over"):
            for side, role in enumerate(("owner", "observer")):
                for where in ("hand", "ground"):
                    with self.subTest(act=name, role=role, where=where):
                        rows = self.act(name, stop=None if name == "man" else .7)
                        end = next(r["tick"] for r in rows[0] if r["event"] == "sip ended")
                        for r in rows[side]:
                            if r["tick"] > end:
                                r["cans"] = [can(shift(r["ped"]["hand"], .1) if where == "hand" and r["ped"] else [0, 0, -1])]
                        self.rejects(f"{role}: a can ", name, *rows)
                        self.rejects("after the end", name, *rows)

    def test_the_control_fails_when_its_can_is_removed(self):
        for side, role in enumerate(("owner", "observer")):
            rows = self.act("kept-drink")
            end = next(r["tick"] for r in rows[0] if r["event"] == "sip ended")
            for r in rows[side]:
                if r["tick"] > end + 50:
                    r["cans"] = []
            self.rejects(f"{role}: the can left behind on purpose went unnoticed", "kept-drink", *rows)

    def test_can_must_be_one_in_the_hand_and_at_the_mouth(self):
        def moved(**by):
            return lambda c: [c[0] | dict(pos=shift(c[0]["pos"], **by))]
        for side, role in enumerate(("owner", "observer")):
            for text, how in ((f"{role}: 2 cans", lambda c: c * 2),
                              (f"{role}: no can in the hand", lambda c: []),
                              (f"{role}: no can in the hand", lambda c: [c[0] | dict(visible=0)]),
                              (f"{role}: no can in the hand", moved(x=.15)),  # beside the hand, for all to see
                              (f"{role}: no can in the hand", moved(z=-.25)),
                              (f"{role}: a can in nobody's hand", moved(x=.9)),
                              (f"{role}: a can in nobody's hand", moved(x=9)),
                              (f"{role}: a can that a save would keep", lambda c: [c[0] | dict(type=2)])):
                with self.subTest(role=role, text=text):
                    rows = self.act("man")
                    for r in rows[side]:
                        r["cans"] = how(r["cans"]) if r["cans"] else []
                    self.rejects(text, "man", *rows)
            with self.subTest(role=role, text="no sip"):
                rows = self.act("man")
                for r in rows[side]:  # the hand stays down, the can in it
                    if r["ped"]:
                        r["ped"]["hand"] = shift(r["ped"]["pos"], z=0)
                    for c in r["cans"]:
                        c["pos"] = [.1, .1, 0]
                self.rejects(f"{role}: the can did not go to the mouth", "man", *rows)
        owner, observer = self.act("man")
        owner[0]["cans"] = [can([.1, .1, .25])]
        self.rejects("owner: a can before the clip", "man", owner, observer)

    def test_the_can_is_measured_against_the_hand_it_was_drawn_in(self):
        """The first run of 2026-12-26 failed three good acts for a can a frame behind the raised hand."""
        owner, _ = self.act("man")
        measured = lively_peds.grips(owner)
        i = next(i for i, (r, _) in enumerate(measured) if r["ped"] and r["ped"]["clip_s"] > .3)
        row, (gap,) = measured[i]
        self.assertGreater(lively_peds.math.dist(row["cans"][0]["pos"], row["ped"]["hand"]), .4)
        self.assertAlmostEqual(gap[0], .1414, 3)
        # with frames missing there is no hand to go by: nothing is measured, and a clip without measurements fails
        for r in owner:
            r["frame"] *= 2
        self.rejects("owner: the hand could not be measured", "man", owner, self.act("man")[1])

    def test_bones_of_a_ped_that_is_not_drawn_are_no_evidence(self):
        for side, role in enumerate(("owner", "observer")):
            for bones in ("head", "far"):  # all in one place, as 233 of 419 samples in that run, or left behind
                rows = self.act("man")
                for r in rows[side]:
                    if r["ped"]:
                        r["ped"]["hand"] = r["ped"]["head"] if bones == "head" else [50, 0, 0]
                self.rejects(f"{role}: the hand could not be measured", "man", *rows)

    def test_each_copy_slides_by_itself(self):
        """In that run goes-away failed for 0.63 m between two copies. The first moved 0.38 m, the second not at all."""
        for second, slide, good in ((8, .4, True), (8, .6, False), (9, .4, False)):
            owner, observer = self.act("goes-away")
            clip = lively_peds.playing(observer, 0)
            for i, r in enumerate(clip):
                first = i < len(clip) // 2
                x = slide * min(1, i / 10) if first else .8
                r["handle"] = 9 if first else second
                for key in ("pos", "hand", "head"):
                    r["ped"][key] = shift(r["ped"][key], x)
                for c in r["cans"]:
                    c["pos"] = shift(c["pos"], x)
            problems = self.judge("goes-away", owner, observer)["problems"]
            self.assertEqual(not any("slid" in p for p in problems), good, problems)

    def test_the_new_owner_does_not_go_on_with_the_clip(self):
        """The fault of that run: 2.6 s and 3.3 m with the gesture of a sip, in the new owner's game."""
        owner, observer = self.act("handed-over", stop=.7)
        end = next(r["tick"] for r in owner if r["event"] == "sip ended")
        for r in observer:
            if r["ped"] and end < r["tick"] < end + 2600:
                r["ped"].update(clip=0, clip_s=.7 + (r["tick"] - end) / 1000, blend=1, blend_delta=0, clip_total=3.33)
        self.rejects("the clip went on", "handed-over", owner, observer)
        self.rejects("mirror: slid", "handed-over", owner, observer)

    def test_loose_can_while_the_observer_is_away(self):
        """What the client did before 2026-12-26: the ped loses its ID, and its can hangs in the air on the other side."""
        for loose in (False, True):
            owner, observer = self.act("goes-away")
            start = next(i for i, r in enumerate(observer) if r["ped"] and r["ped"]["clip_s"] > .5)
            for i, r in enumerate(observer[start:start + 30]):
                r.update(ped=None, cans=[can([0, 0, 1])] if loose or i < 4 else [])
            observer[start]["event"] = "going away"
            problems = self.judge("goes-away", owner, observer)["problems"]
            self.assertEqual(any("in nobody's hand" in p for p in problems), loose, problems)
            if not loose:
                self.assertEqual(problems, [])

    def test_frozen_copy_fails_though_it_shows_the_clip(self):
        owner, observer = self.act("drink2-cold")
        for row in lively_peds.playing(observer, 0):
            row["ped"]["clip_s"] = .4
        self.rejects("mirror: the clip did not advance", "drink2-cold", owner, observer)

    def test_long_frames_slow_the_clip_but_do_not_excuse_a_freeze(self):
        """The game moves a clip on by 60 ms at most in one frame: 0.65 s took 1.4 s in the live run of 2026-12-26."""
        def hitch(rows):
            late = 0
            for i, row in enumerate(rows):
                if row["ped"] and row["ped"]["clip"] >= 0 and i % 5 == 0:
                    late += 250
                    for later in rows[i:]:
                        if later["ped"] and later["ped"]["clip"] >= 0:
                            later["ped"]["clip_s"] += .027
                row["tick"] += late
                row["game_ms"] += late
        owner, observer = self.act("early-cut", stop=.7)
        hitch(owner)
        hitch(observer)
        self.assertEqual([p for p in self.judge("early-cut", owner, observer)["problems"] if "advance" in p], [])
        slow = copy.deepcopy(observer)
        for row in lively_peds.playing(slow, 0):
            row["ped"]["clip_s"] *= .8
        self.rejects("mirror: the clip did not advance", "early-cut", owner, slow)
        for row in lively_peds.playing(observer, 0)[3:]:
            row["ped"]["clip_s"] = .2
        self.rejects("mirror: the clip did not advance", "early-cut", owner, observer)

    def test_too_slow_or_too_fast_a_clip_fails(self):
        for factor in (.5, .8, 1.2):
            for side, name in enumerate(("owner", "mirror")):
                with self.subTest(factor=factor, side=name):
                    rows = self.act("drink2-cold")
                    for row in lively_peds.playing(rows[side], 0):
                        row["ped"]["clip_s"] *= factor
                    self.rejects(f"{name}: the clip did not advance", "drink2-cold", *rows)

    def test_copy_before_leaving_is_fine_but_not_while_away(self):
        """In the run of 2026-12-26 with the host as owner the copy was there for a moment before the observer left."""
        for away, allowed in ((False, True), (True, False)):
            owner, observer = self.act("late-view", entry=1.2)
            i = next(i for i, r in enumerate(observer) if r["event"] == "out of sight") + away
            observer.insert(i, dict(observer[0], event="sample", tick=50 * away, game_ms=50 * away, ped=ped()))
            self.assertEqual(self.judge("late-view", owner, observer)["problems"] == [], allowed)

    def test_replaced_walker_is_listed_and_only_before_the_sip(self):
        """In the run of 2026-12-26 with the host as owner the first walker fled before the sip (task 911)."""
        fleeing = ped(net=4, slots=[-1, -1, 911, -1, 912])
        for late in (False, True):
            owner, observer = self.act("drink2-cold")
            i = next(i for i, r in enumerate(owner) if r["phase"]) + 5 if late else 1
            owner[i:i] = [dict(owner[0], ped=fleeing, handle=8),
                          dict(owner[0], ped=fleeing, handle=8, event="disturbed before the sip")]
            result = self.judge("drink2-cold", owner, observer)
            self.assertEqual(result["problems"] == [], not late, result["problems"])
            self.assertEqual([r["ped"]["net_id"] for r in result["replaced"]], [] if late else [4])

    def test_an_early_return_is_no_late_view(self):
        self.assertIn("already", self.judge("late-view", *self.act("late-view", entry=.3))["untested"][0])

    def test_new_id_only_when_nobody_was_near(self):
        for name, allowed in (("late-view", True), ("drink2-cold", False)):
            owner, observer = self.act(name, entry=1.2 if allowed else 0)
            owner[0]["ped"]["net_id"] = 4
            self.assertEqual(self.judge(name, owner, observer)["problems"] == [], allowed, name)
        owner, observer = self.act("late-view", entry=1.2)
        for row in observer:
            if row["ped"]:
                row["ped"]["net_id"] = 6
        self.assertTrue(self.judge("late-view", owner, observer)["problems"])

    def test_missing_recovery_fails_though_the_mod_says_completed(self):
        owner, observer = self.act("drink2-cold")
        for row in owner:
            row["ped"]["pos"] = [0, 0, 0]
        self.rejects("no recovery", "drink2-cold", owner, observer)
        # moving under a foreign task, or in steps cut by reactions, is no recovery either
        owner, observer = self.act("drink2-cold")
        for i, row in enumerate(owner):
            if i % 10 == 0:
                row["ped"]["slots"] = [-1, 1300, -1, -1, 912]
        self.rejects("no recovery", "drink2-cold", owner, observer)

    def test_early_abort_is_not_a_sip(self):
        owner, observer = self.act("drink2-cold", stop=.7)
        self.rejects("the clip stopped at", "drink2-cold", owner, observer)
        owner, observer = self.act("early-cut", stop=.7)
        next(r for r in owner if r["event"] == "sip ended")["end"] = END["completed"]
        self.rejects("ended as completed", "early-cut", owner, observer)

    def test_copy_restarts_lags_or_goes_on(self):
        owner, observer = self.act("drink2-cold")
        for row in lively_peds.playing(observer, 0)[40:]:
            row["ped"]["clip_s"] -= 1.2
        self.rejects("began 2 times", "drink2-cold", owner, observer)
        owner, observer = self.act("late-view", entry=1.2)
        for row in lively_peds.playing(observer, 0):
            row["ped"]["clip_s"] -= 1.2
        self.rejects("the clip began anew", "late-view", owner, observer)
        self.rejects("away from the owner's clip", "late-view", owner, observer)
        owner, observer = self.act("owner-shot", stop=.7)
        for row in observer[-30:]:
            row["ped"].update(clip=0, clip_s=2, blend=1, blend_delta=8, clip_total=3.33)
        self.rejects("after the interruption", "owner-shot", owner, observer)

    def test_danger_needs_a_real_shot_and_a_reaction(self):
        owner, observer = self.act("peer-shot", stop=.7)
        for row in observer:
            row["ammo"] = 17
        self.rejects("no shot left the gun", "peer-shot", owner, observer)
        owner, observer = self.act("peer-shot", stop=.7)
        for row in owner:
            row["ped"]["pos"] = [0, 0, 0]
        self.rejects("after the shot", "peer-shot", owner, observer)

    def test_actor_and_wander(self):
        owner, observer = self.act("drink2-cold")
        observer[-1]["ped"]["net_id"] = 6
        self.rejects("the actor changed", "drink2-cold", owner, observer)
        owner, observer = self.act("drink2-cold")
        lively_peds.playing(owner, 0)[5]["ped"]["slots"][4] = 203
        self.rejects("the wander was displaced", "drink2-cold", owner, observer)
        self.assertEqual(self.judge("drink2-cold", owner[:20], observer)["problems"], ["the act did not run to its end"])

    def test_what_could_not_be_tested_is_said(self):
        owner, observer = self.act("drink2-cold")
        observer[0]["block"] = 1
        self.assertEqual(len(self.judge("drink2-cold", owner, observer)["untested"]), 1)
        owner, observer = self.act("late-view", entry=9)
        self.assertEqual(self.judge("late-view", owner, observer)["untested"], ["the copy appeared after the clip was over"])

    def test_verdict_of_the_whole_pair(self):
        def verdict(scenario, break_it=lambda rows: None):
            rows = dict(owner=[], observer=[])
            for name in lively_peds.SCENARIOS[scenario]:
                stop = None if name in lively_peds.COMPLETE else .7
                for role, part in zip(rows, self.act(name, stop=stop, entry=1.2 if name == "late-view" else 0)):
                    rows[role] += part
            kept = scenario.endswith("drink")
            for row in rows["observer"]:
                row["mod"] = int(not kept)
            rows["owner"][-1] |= dict(made=9, removed=8 - kept, gone=1)
            break_it(rows)
            report = dict(scenario=scenario, clients=dict(owner=dict(local=0), observer=dict(local=1)))
            with tempfile.TemporaryDirectory() as folder:
                lively_peds.verify_pair(Path(folder), report, {role: dict(verdict="PASS") for role in rows}, rows)
            return report

        def frozen(rows):
            next(r for r in rows["owner"] if r["event"] == "sip ended")["end"] = END["frozen"]

        for scenario in lively_peds.SCENARIOS:
            with self.subTest(scenario=scenario):
                self.assertEqual(verdict(scenario)["verdict"], "PASS", verdict(scenario)["actual"])
                self.assertEqual(verdict(scenario, frozen)["verdict"], "FAIL")
                self.assertIn("add up", verdict(scenario, lambda rows: rows["owner"][-1].update(made=10))["actual"])
                other = scenario.endswith("drink")
                self.assertIn("the mod", verdict(scenario, lambda rows: rows["observer"][0].update(mod=1) if other else
                                                 [r.update(mod=0) for r in rows["observer"]])["actual"])
                self.assertIsNotNone(registry.discover()[scenario].verify_pair)

    def test_roam_and_far_verdicts_and_negative_controls(self):
        def build_roam(far=False):
            owner, observer = [], []
            total = 3.33
            step = 50
            start_tick = 1000
            announced_tick = start_tick + 350
            clip_start_tick = start_tick + 400
            end_tick = clip_start_tick + int(total * 1000)
            recover_end_tick = end_tick + 2500
            disable_tick = recover_end_tick + 200
            done_tick = disable_tick + 3000

            def make_can(t_clip):
                raise_z = 1.45 if 0.5 <= t_clip <= 1.5 else 0.9
                return [dict(pos=[0.0, 0.0, raise_z], visible=1, type=6)]

            frame = 1
            for tick in range(start_tick, done_tick + 1, step):
                frame += 1
                in_stand = start_tick <= tick < clip_start_tick
                in_clip = clip_start_tick <= tick < end_tick
                after = tick >= end_tick
                disabled = tick >= disable_tick
                t_clip = max(0.0, (tick - clip_start_tick) / 1000.0) if in_clip else 0.0
                net_id = 0 if (far and tick < announced_tick) else 8242
                walk_x = (tick - end_tick) / 1000.0 * 1.5 if after else 0.0
                hand_z = 1.45 if (in_clip and 0.5 <= t_clip <= 1.5) else 0.9
                event = "sample"
                if tick == start_tick:
                    event = "far started" if far else "auto started"
                elif far and tick == announced_tick:
                    event = "announced"
                elif tick == end_tick:
                    event = "sip completed"
                elif tick == disable_tick:
                    event = "disabled and reset"
                elif tick == done_tick:
                    event = "disable verified"

                own_cans = make_can(t_clip) if in_clip else []
                owner.append(dict(
                    tick=tick, game_ms=tick, frame=frame, event=event, mode="far" if far else "roam",
                    mod=1, peer_dist=985.0 if (far and tick < announced_tick) else 12.0,
                    handle=5635, seq=1, phase=2 if in_stand else (3 if in_clip else 0),
                    end=END["completed"] if tick >= end_tick else 0,
                    sip_net=net_id, sip_handle=5635,
                    sip_s=t_clip if in_clip else total, sip_total=total,
                    prepare_ms=100, stand_ms=400, slot_ms=int(t_clip * 1000) + 400,
                    blocker="", drink_out=1 if in_clip else 0,
                    made=1 if tick >= clip_start_tick else 0,
                    removed=1 if tick >= end_tick else 0, gone=0,
                    auto_on=0 if disabled else 1,
                    scans=0 if disabled else 4, candidates=0 if disabled else 12,
                    eligible=0 if disabled else 2, auto_started=0 if disabled else 1,
                    completed=0 if disabled else (1 if tick >= end_tick else 0),
                    interrupted=0, pre_refused=0, recovered=0 if disabled else (1 if tick >= recover_end_tick else 0),
                    ped_cd=0 if disabled else (1 if tick >= end_tick else 0),
                    area_cd=0 if disabled else (1 if tick >= end_tick else 0),
                    skipped={} if disabled else {"reacting": 3, "not a civilian": 2, "unsettled": 2},
                    cans=own_cans,
                    ped=dict(owner=0, net_id=net_id, model=7, eligible=1, alive=1,
                             move=1 if (in_stand or in_clip) else 4,
                             slots=[-1, 401 if in_clip else (203 if in_stand else -1), -1, -1, 912],
                             pos=[walk_x, 0.0, 0.0], hand=[0.0, 0.0, hand_z], head=[0.0, 0.0, 1.65],
                             clip=0 if in_clip else -1, clip_s=t_clip, clip_total=total,
                             blend=1.0 if in_clip else 0.0, blend_delta=0.0, events=[None, None]),
                ))

                obs_ev = "sample"
                if far and tick == start_tick + 100:
                    obs_ev = "approaching"
                elif tick == announced_tick + 50:
                    obs_ev = "mirrored"
                elif tick == done_tick:
                    obs_ev = "mirror moved"
                obs_sees = (not far or tick >= announced_tick + 50)
                obs_clip = in_clip and obs_sees and tick >= clip_start_tick + 50
                obs_t = max(0.0, (tick - clip_start_tick - 50) / 1000.0) if obs_clip else 0.0
                obs_cans = make_can(obs_t) if obs_clip else []
                obs_hand_z = 1.45 if (obs_clip and 0.5 <= obs_t <= 1.5) else 0.9
                observer.append(dict(
                    tick=tick, game_ms=tick, frame=frame, event=obs_ev, mode="far" if far else "roam",
                    mod=1, peer_dist=985.0 if (far and tick < start_tick + 100) else 12.0,
                    handle=7173 if obs_sees else -1, seq=0, phase=0, end=0,
                    sip_net=0, sip_handle=-1, sip_s=0.0, sip_total=0.0,
                    prepare_ms=0, stand_ms=0, slot_ms=0, blocker="", drink_out=0,
                    made=0, removed=0, gone=0, auto_on=1, scans=3, candidates=0,
                    eligible=0, auto_started=0, completed=0, interrupted=0, pre_refused=0,
                    recovered=0, ped_cd=0, area_cd=0, skipped={"not ours": 4},
                    cans=obs_cans,
                    ped=(dict(owner=0, net_id=8242, model=7, eligible=1, alive=1,
                              move=1 if (in_stand or obs_clip) else 4,
                              slots=[-1, -1, -1, -1, 912],
                              pos=[walk_x, 0.0, 0.0], hand=[0.0, 0.0, obs_hand_z], head=[0.0, 0.0, 1.65],
                              clip=0 if obs_clip else -1, clip_s=obs_t, clip_total=total,
                              blend=1.0 if obs_clip else 0.0, blend_delta=0.0, events=[None, None])
                         if obs_sees else None),
                ))
            return dict(owner=owner, observer=observer)

        def run_verdict(scenario, mutate=lambda rows: None):
            rows = build_roam(far=scenario.endswith("far"))
            mutate(rows)
            report = dict(scenario=scenario, clients=dict(owner=dict(local=0), observer=dict(local=1)))
            with tempfile.TemporaryDirectory() as folder:
                lively_peds.verify_pair(Path(folder), report, {role: dict(verdict="PASS") for role in rows}, rows)
            return report

        for scenario in sorted(lively_peds.ROAM_SCENARIOS):
            with self.subTest(scenario=scenario):
                ok = run_verdict(scenario)
                self.assertEqual(ok["verdict"], "PASS", ok["actual"])
                self.assertIsNotNone(registry.discover()[scenario].verify_pair)
                # Negative control 1: frozen mirror clip.
                self.assertEqual(run_verdict(scenario, lambda r: [x["ped"].update(clip_s=0.5)
                                 for x in r["observer"] if x["ped"] and x["ped"]["clip"] == 0])["verdict"], "FAIL")
                # Negative control 2: lingering can after disable/reset.
                self.assertEqual(run_verdict(scenario, lambda r: r["owner"][-1]["cans"].append(
                    dict(pos=[0, 0, 0], visible=1, type=6)))["verdict"], "FAIL")
                # Negative control 3: stationary owner (no walking recovery).
                self.assertEqual(run_verdict(scenario, lambda r: [x["ped"].update(pos=[0.0, 0.0, 0.0])
                                 for x in r["owner"] if x["ped"]])["verdict"], "FAIL")
                # Negative control 4: observer scheduler hijacks mirrored walker.
                self.assertEqual(run_verdict(scenario, lambda r: r["observer"][20].update(
                    phase=3, sip_handle=7173))["verdict"], "FAIL")
                # Negative control 5: retained cooldown after reset.
                self.assertEqual(run_verdict(scenario, lambda r: r["owner"][-1].update(ped_cd=1))["verdict"], "FAIL")

        # Roam-specific negative control: zero refusal counts on busy street.
        self.assertEqual(run_verdict("lively-peds/paired-roam", lambda r: [x.update(skipped={}) for x in r["owner"]])["verdict"], "FAIL")
        # Far-specific negative controls: non-zero ID at far start, or model change on announcement.
        self.assertEqual(run_verdict("lively-peds/paired-far", lambda r: r["owner"][0]["ped"].update(net_id=100))["verdict"], "FAIL")
        self.assertEqual(run_verdict("lively-peds/paired-far", lambda r: next(
            x for x in r["owner"] if x["event"] == "announced")["ped"].update(model=99))["verdict"], "FAIL")


if __name__ == "__main__":
    unittest.main()
