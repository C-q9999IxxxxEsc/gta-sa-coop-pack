"""A probe PASS and matching totals are insufficient without the intervening gameplay."""
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from tools.gameplay_tests import diagnostics
from tools.gameplay_tests.gasoline import CAN, DRAIN, STATION
from tools.gameplay_tests.registry import check


class GasolineEvidenceTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.path = Path(tmp.name)

    def arrange(self, scenario, price=20):
        """Short reference traces at 5 Hz. Callbacks see the previous gauge reading."""
        self.rows = []
        self.log = ["Connected to co-op vehicle fuel API v1."]
        state = dict(run_id="a" * 32, scenario=scenario, world=3, step="test", elapsed_ms=0, game_ms=0, tick=0, tick_ms=0,
                     veh_handle=-1, driver_handle=-1, reported_handle=-1, canister=0, engine_on_calls=0, engine_off_calls=0,
                     money=5000, money_delta=0, hold=0, refueling=0, stalled=0)

        def emit(event, **changes):
            state.update(changes)
            self.rows.append(dict(state, event=event))

        def advance():
            state["tick"] += 1
            state["tick_ms"] += 200
            state["game_ms"] += 200
            state["elapsed_ms"] += 200

        def pay(amount):
            emit("charge money", money=state["money"] - amount, money_delta=state["money_delta"] - amount)

        emit("enter")
        if scenario == CAN:
            emit("pulse buy canister")
            advance()
            emit("buy applied")
            pay(150)
            emit("fuel state", canister=1)
            self.log.append("canister bought price=150 money=5000")
        advance()
        emit("fuel state", veh_handle=7, driver_handle=7, model=445, net_id=8, reported_handle=7,
             reported_net_id=8, engine_on=int(scenario == DRAIN), fuel=1000, stopped=1)
        self.log.append("init handle=7 netId=8 model=445 sub=0 fuel=1000 garage=1")
        if scenario == DRAIN:
            emit("seed low fuel", seed_handle=7, seed_fuel=57)
            levels = [57] * 9 + [56] * 10 + [55] * 10 + [54]
            self.log.append("stall handle=7 netId=8 sub=0 fuel=54")
        elif scenario == CAN:
            emit("seed stalled and hold canister", seed_handle=7, seed_fuel=30, hold=1)
            levels = [30] * 9 + [1000]
            self.log.append("canister refuel handle=7 fuel=1000")
        else:
            emit("seed stalled empty", seed_handle=7, seed_fuel=30)
            levels = [*range(42, 1000, 12), 1000]
            self.log.extend(["restart handle=7 fuel=66 (station)", "refuel complete handle=7 fuel=1000"])
        for i, fuel in enumerate(levels, 1):
            advance()
            if i == 1:
                emit("seed applied")
                state.update(seed_handle=-1, seed_fuel=-1)
            if scenario == STATION and i % 5 == 0:
                pay(price)
            if scenario == DRAIN and i == 30:
                emit("engine off", engine_target=7, engine_on=0, engine_off_calls=1)
            if (scenario == CAN and i == 10) or (scenario == STATION and i == 3):
                emit("engine on", engine_target=7, engine_on=1, engine_on_calls=1)
            emit("fuel state", fuel=fuel, stalled=int(fuel < 55), engine_target=-1,
                 refueling=int(scenario == STATION and i < 81), canister=int(scenario == CAN and i < 10))
        emit("all conditions satisfied", final_fuel=fuel, hold=0)
        self.result = dict(state, verdict="PASS", scenario_ms=state["elapsed_ms"], reset_ms=0)
        emit("removed", step="reset")

    def verify(self):
        (self.path / "result.json").write_text(json.dumps(self.result))
        (self.path / "timeline.jsonl").write_text("\n".join(map(json.dumps, self.rows)))
        (self.path / "Gasoline.log").write_text("\n".join(self.log))
        # These synthetic rows exercise the timeline oracle independently of
        # the binary input recording tested with real captures in test_replay.
        with patch("tools.gameplay_tests.gasoline.capture", return_value={}):
            return check(self.path, self.result["run_id"], self.result["scenario"])

    def test_require_complete_trace_and_matching_vehicle_log(self):
        for scenario in (DRAIN, CAN, STATION):
            with self.subTest(scenario=scenario):
                self.arrange(scenario)
                self.assertEqual(self.verify()["verdict"], "PASS")
                removed = self.rows.pop(-6)
                with self.assertRaisesRegex(ValueError, "missing or out-of-order"):
                    self.verify()
                self.rows.insert(-5, removed)
                self.log[-1] = self.log[-1].replace("handle=7", "handle=17")
                with self.assertRaisesRegex(ValueError, "Gasoline.log"):
                    self.verify()

    def test_expensive_station_fails_at_first_debit_even_with_consistent_totals(self):
        self.arrange(STATION, price=200)
        report = self.verify()
        self.assertEqual(report["verdict"], "FAIL")
        self.assertEqual(report["step"], "station-price")
        failure = report["divergence"]
        self.assertEqual((failure["expected"], failure["actual"], failure["tick"]), (-20, -200, 6))

    def test_contradictory_intermediate_state(self):
        for scenario, change, step in (
            (DRAIN, dict(fuel=56), "idle-drain"),
            (STATION, dict(fuel=959), "station-fill-rate"),
            (CAN, dict(hold=0), "canister-hold"),
            (CAN, dict(canister=0), "canister-inventory"),
            (CAN, dict(engine_on=1), "engine-threshold"),
            (CAN, dict(fuel=1000), "canister-refill"),
        ):
            with self.subTest(scenario=scenario, change=change):
                self.arrange(scenario)
                sample = [r for r in self.rows if r["event"] == "fuel state"][-4]
                sample.update(change)
                report = self.verify()
                self.assertEqual((report["verdict"], report["step"]), ("FAIL", step))

    def test_diagnose_finds_charge_and_state_instead_of_final_probe_pass(self):
        self.arrange(STATION, price=200)
        report = self.verify() | dict(seed=0, rerun="rerun station")
        (self.path / "summary.json").write_text(json.dumps(report))
        evidence = diagnostics.describe(self.path)
        self.assertEqual(evidence["verdict"], "FAIL")
        self.assertEqual(evidence["rerun"], "rerun station")
        before, sample = evidence["timeline_changes"][2:4]
        self.assertEqual((before["event"], before["money_delta"]), ("charge money", -200))
        self.assertEqual((sample["line"], sample["tick"]), (evidence["divergence_line"], 6))
        self.rows[-1]["run_id"] = "b" * 32
        (self.path / "timeline.jsonl").write_text("\n".join(map(json.dumps, self.rows)))
        with self.assertRaisesRegex(ValueError, "unrelated timeline"):
            diagnostics.describe(self.path)

    def test_mixed_identities_and_mismatched_native_money(self):
        for change, reason in ((dict(reported_handle=17), "reported_handle"), (dict(driver_handle=-1), "driver"),
                               (dict(net_id=9, reported_net_id=9), "network"), (dict(money=5000), "balance"),
                               (dict(tick_ms=1), "backwards"), (dict(engine_on_calls=1), "counter")):
            with self.subTest(change=change):
                self.arrange(CAN)
                self.rows[-6].update(change)
                with self.assertRaisesRegex(ValueError, reason):
                    self.verify()

    def test_hold_duration_counts_clamped_simulation_time(self):
        self.arrange(CAN)
        # A long penultimate frame contributes 250 ms, the last just 149.
        for r in self.rows[-5:]:
            r["tick_ms"] += 1000
        for r in self.rows[-4:]:
            r["tick_ms"] -= 51
        self.assertEqual(self.verify()["step"], "canister-refill")

    def test_duplicate_seed_and_wrong_engine_target(self):
        self.arrange(DRAIN)
        seed = next(r for r in self.rows if r["event"] == "seed applied")
        self.rows.insert(self.rows.index(seed), seed)
        with self.assertRaisesRegex(ValueError, "exactly one"):
            self.verify()
        self.rows.remove(seed)
        next(r for r in self.rows if r["event"] == "engine off")["engine_target"] = 17
        with self.assertRaisesRegex(ValueError, "engine transition"):
            self.verify()
