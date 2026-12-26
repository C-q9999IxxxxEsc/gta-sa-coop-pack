import copy
import tempfile
import unittest
from pathlib import Path

from tools.gameplay_tests import lively_peds, registry

TICK = 33
END = {name: i for i, name in enumerate(lively_peds.ENDS)}


def can(hand=.14, head=.4, **changes):
    return dict(handle=1, type=6, visible=1, pos=[0, 0, 1], hand_m=hand, head_m=head) | changes


def ped(owner=0, net=5, **changes):
    return dict(owner=owner, net_id=net, alive=1, pos=[0, 0, 0], move=4, slots=[-1, -1, -1, -1, 912], clip=-1, clip_s=0,
                clip_total=0, blend=0, blend_delta=0) | changes


class SipEvidence(unittest.TestCase):
    """Two synthetic timelines of one act, then one change at a time that must be noticed."""

    def act(self, name, *, stop=None, total=3.33, entry=0.0):
        clip, ends = lively_peds.ACTS[name]
        owner, observer = [], []

        def add(rows, tick, event="sample", who=None, **more):
            rows.append(dict(event=event, tick=tick, game_ms=tick, act=name, block=1, ammo=17, handle=9, phase=0, end=0,
                             sip_net=5, sip_s=0, sip_total=0, prepare_ms=66, stand_ms=300, slot_ms=0, blocker="",
                             made=1, drink_out=0, cans=[], ped=who) | more)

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
            lift = .2 if .3 < t < 1 else .45
            add(owner, tick, who=ped(clip_s=t, slots=[-1, 401, -1, -1, 912], **shape), phase=3, cans=[can(head=lift)])
            if t >= entry + .1:
                add(observer, tick, who=ped(clip_s=t - .05, **shape), cans=[can(head=lift)] if t >= entry + .3 else [])
        if name.endswith("-shot") or name == "shot-standing":
            shooter = observer if name in lively_peds.PEER_SHOOTS else owner
            add(shooter, tick, "trigger pulled", who=ped())
            add(shooter, tick + 5, who=ped(), ammo=16)
        tick += TICK
        add(owner, tick, "sip ended", who=ped(), end=END[sorted(ends)[0]], sip_s=length, sip_total=total if length else 0)
        left = [can()] if name == "kept-drink" else []
        for i in range(1, 60):
            pos = [i * .05, 0, 0]
            gone = name in lively_peds.WALKER_GONE
            add(owner, tick + i * TICK, who=None if gone else ped(pos=pos), cans=left)
            theirs = ped(1 if name == "handed-over" else 0, pos=pos)
            add(observer, tick + i * TICK, who=theirs, cans=left or ([can()] if i < 5 and length else []))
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
                for where in (can(), can(hand=-1, head=-1)):  # still in the hand, or lying where the walker was
                    with self.subTest(act=name, role=role, hand=where["hand_m"]):
                        rows = self.act(name, stop=None if name == "man" else .7)
                        end = next(r["tick"] for r in rows[0] if r["event"] == "sip ended")
                        for r in rows[side]:
                            if r["tick"] > end:
                                r["cans"] = [where]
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
        def change(what):
            return lambda r: r.update(cans=what(r["cans"])) if r["cans"] else None
        for side, role in enumerate(("owner", "observer")):
            for text, how in ((f"{role}: 2 cans", change(lambda c: c * 2)),
                              (f"{role}: no can in the hand", change(lambda c: [])),
                              (f"{role}: no can in the hand", change(lambda c: [c[0] | dict(visible=0)])),
                              (f"{role}: a can in nobody's hand", change(lambda c: [c[0] | dict(hand_m=.9)])),
                              (f"{role}: the can did not go to the mouth", change(lambda c: [c[0] | dict(head_m=.5)])),
                              (f"{role}: a can that a save would keep", change(lambda c: [c[0] | dict(type=2)]))):
                with self.subTest(role=role, text=text):
                    rows = self.act("man")
                    for r in rows[side]:
                        how(r)
                    self.rejects(text, "man", *rows)
        owner, observer = self.act("man")
        owner[0]["cans"] = [can()]
        self.rejects("owner: a can before the clip", "man", owner, observer)

    def test_loose_can_while_the_observer_is_away(self):
        """What the client did before 2026-12-26: the ped loses its ID, and its can hangs in the air on the other side."""
        for loose in (False, True):
            owner, observer = self.act("goes-away")
            start = next(i for i, r in enumerate(observer) if r["ped"] and r["ped"]["clip_s"] > .5)
            for i, r in enumerate(observer[start:start + 30]):
                r.update(ped=None, cans=[can(hand=-1, head=-1)] if loose or i < 4 else [])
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


if __name__ == "__main__":
    unittest.main()
