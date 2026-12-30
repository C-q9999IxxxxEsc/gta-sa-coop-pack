import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from tools.gameplay_tests import manifests, native, registry


class ManifestTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        # Deliberately different directory, mod ID, target and ASI name.
        self.mod = self.root / "modpack/mods/sample"
        self.mod.mkdir(parents=True)
        (self.mod / "mod.json").write_text(json.dumps({
            "id": "test-traffic", "build": {"target": "traffic_sim", "out": "Roads.asi", "hotReload": True}
        }))
        self.path = self.mod / "gameplay-tests.json"
        self.cases = self.root / "cases"
        (self.cases / "test-traffic").mkdir(parents=True)
        (self.cases / "test-traffic/stop.cpp").touch()
        self.entry = self.root / "modpack/tests/test_traffic_sim.cpp"
        self.entry.parent.mkdir()
        self.entry.touch()
        (self.mod / "logic.cpp").touch()

    def test_new_mod_drives_discovery_without_runner_edits(self):
        self.path.write_text(json.dumps({
            "live": {"trigger": "green light", "verifier": "gasoline", "outputs": ["road.bin"]},
            "native": {"sources": ["logic.cpp"], "named": True}
        }))
        catalog = manifests.discover(self.root)
        suite = registry.discover(self.cases, catalog=catalog)["test-traffic/stop"]
        self.assertEqual((suite.target, suite.plugin, suite.trigger), ("traffic_sim", "Roads", "green light"))
        self.assertTrue(suite.hot_reload and callable(suite.verify))
        self.assertEqual(suite.outputs, ("road.bin",))
        spec = catalog.native["traffic_sim"]
        self.assertEqual((spec.entry, spec.sources), (self.entry, (self.mod / "logic.cpp",)))
        with patch.object(native, "ROOT", self.root):
            for path in (self.path, self.entry, self.mod / "logic.cpp"):
                self.assertEqual(native.affected(catalog.native, [path.relative_to(self.root).as_posix()]),
                                 ["traffic_sim"])

    def test_client_feature_has_its_own_suite_and_shared_inputs(self):
        feature = self.root / "src/client/features/status"
        feature.mkdir(parents=True)
        shared = self.root / "src/common/lib/log/Log.cpp"
        shared.parent.mkdir(parents=True)
        shared.touch()
        (feature / "Status.cpp").touch()
        entry = self.entry.with_name("test_status_ipc.cpp")
        entry.touch()
        path = feature / "gameplay-tests.json"
        spec = dict(name="status_ipc", native=dict(sources=["Status.cpp"], common=["lib/log/Log.cpp"]))
        path.write_text(json.dumps(spec))
        catalog = manifests.discover(self.root)
        self.assertEqual(catalog.native["status_ipc"].entry, entry)
        self.assertEqual(catalog.native["status_ipc"].sources, (feature / "Status.cpp", shared))
        with patch.object(native, "ROOT", self.root):
            self.assertEqual(native.affected(catalog.native, ["src/common/lib/log/Log.h"]), ["status_ipc"])

        self.path.write_text('{"native":{"sources":[]}}')
        path.write_text(json.dumps(spec | {"name": "traffic_sim"}))
        with self.assertRaisesRegex(ValueError, "duplicate native suite"):
            manifests.discover(self.root)
        path.write_text(json.dumps(spec | {"native": dict(sources=[], common=["../other.cpp"])}))
        with self.assertRaisesRegex(ValueError, "invalid or duplicate filenames"):
            manifests.discover(self.root)

    def test_missing_live_settings_or_verifier_cannot_downgrade_to_core(self):
        with self.assertRaisesRegex(ValueError, "missing live settings"):
            registry.discover(self.cases, catalog=manifests.discover(self.root))
        self.path.write_text('{"live":{"trigger":"stop","verifier":"nonexistent_verifier"}}')
        with self.assertRaisesRegex(ValueError, "cannot load verifier"):
            registry.discover(self.cases, catalog=manifests.discover(self.root))

    def test_replay_manifest_adds_primary_output_and_identifies_replaceable_source(self):
        spec = {"live": {"trigger": "green light", "verifier": "gasoline"},
                "native": {"sources": ["logic.cpp"]},
                "replay": {"capture": "road.trc", "adapter": "fuel_replay.cpp", "source": "logic.cpp"}}
        self.path.write_text(json.dumps(spec))
        catalog = manifests.discover(self.root)
        self.assertEqual(catalog.live["test-traffic"].outputs, ("road.trc",))
        self.assertEqual(catalog.native["traffic_sim"].replay.source, self.mod / "logic.cpp")
        for change in (dict(source="unlinked.cpp"), dict(capture="../road.trc"), dict(adapter="missing.cpp")):
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "gameplay-tests.json"):
                self.path.write_text(json.dumps(spec | {"replay": spec["replay"] | change}))
                manifests.discover(self.root)

    def test_reject_unsafe_paths_missing_sources_and_misspelled_options(self):
        for data in (
            {"live": {"trigger": "stop", "verifier": "gasoline", "outputs": ["../other.bin"]}},
            {"live": {"trigger": "stop", "verifier": "gasoline", "outputs": ["timeline.jsonl"]}},
            {"native": {"sources": ["missing.cpp"]}},
            {"native": {"sources": ["logic.cpp", "LOGIC.cpp"]}},
            {"native": {"sources": [], "name": True}},
            {"native": {"sources": [], "fixture": "../test_other.cpp"}},
        ):
            with self.subTest(data=data):
                self.path.write_text(json.dumps(data))
                with self.assertRaisesRegex(ValueError, "gameplay-tests.json"):
                    manifests.discover(self.root)

    def test_mutations_require_named_case_and_linked_source(self):
        spec = dict(source="logic.cpp", before="green", after="red", case="property-stop", assertion="stopped")
        for change in (dict(source="../logic.cpp"), dict(after="green"), dict(case="stop"), dict(assertion="")):
            native_spec = dict(named=True, sources=["logic.cpp"], mutations={"red": spec | change})
            self.path.write_text(json.dumps({"native": native_spec}))
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "invalid mutation"):
                manifests.discover(self.root)

    def test_probe_headers_keep_one_state_for_all_cases(self):
        """Each case that includes an anonymous namespace gets its own variables, but the linker keeps one copy of a class's
        functions: in paired-sip the trigger was pulled for paired-drink, and no gun fired (2026-12-26)."""
        for header in (native.ROOT / "tools/gameplay_tests/probe").rglob("*.h"):
            self.assertNotRegex(header.read_text(encoding="utf-8"), r"(?m)^\s*namespace\s*\{", header.name)

    def test_changed_includes_shared_header_fixture_and_replay_dependencies(self):
        catalog = native.suites()
        self.assertEqual(native.affected(catalog, ["modpack/tests/test_hot_mod.cpp"]), ["hot_reload"])
        self.assertCountEqual(native.affected(catalog, ["modpack/tests/NativeCases.h"]),
                              ["discord_presence", "entrances", "fair_police", "gasoline", "jobs", "lively_peds", "peds", "props",
                               "self_driving", "traffic", "waypoint_gps", "replay"])
        self.assertEqual(native.affected(catalog, ["src/client/features/waypoint/Waypoint.cpp"]), ["waypoint_gps"])
        # a built-in feature below a group folder (story/) has its suite too
        self.assertEqual(native.affected(catalog, ["src/client/features/story/jobs/Jobs.cpp"]), ["jobs"])
        for path in ("src/gps/GpsLogic.cpp", "include/drive/RoadGeometry.h"):
            self.assertCountEqual(native.affected(catalog, ["modpack/mods/self-driving/" + path]),
                                  ["self_driving", "self_driving_hooks", "waypoint_gps"])
        self.assertEqual(native.affected(catalog, ["src/client/entities/ped/PedAdopt.cpp"]), ["peds"])
        self.assertEqual(native.affected(catalog, ["modpack/tests/bike-055.fpf"]), ["replay"])
        self.assertEqual(native.affected(catalog, ["docs/notes.md"]), [])
