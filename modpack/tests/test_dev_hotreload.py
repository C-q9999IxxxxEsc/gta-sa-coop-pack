import importlib.util
import json
from pathlib import Path
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]


def load_tool(name: str, rel: str):
    spec = importlib.util.spec_from_file_location(name, ROOT / rel)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


dev = load_tool("dev_hotreload", "tools/dev.py")
mod_registry = load_tool("mod_registry_hr", "tools/mod_registry.py")
modpack_mod = load_tool("modpack_hr", "tools/modpack.py")


class DevHotReloadTests(unittest.TestCase):
    def setUp(self):
        self.test_root = ROOT / ".modpack-test"
        self.test_root.mkdir(exist_ok=True)
        self.tmp = tempfile.TemporaryDirectory(dir=self.test_root)
        self.root = Path(self.tmp.name)
        self.game = self.root / "game"
        (self.game / "scripts").mkdir(parents=True)
        (self.game / "coop").mkdir(parents=True)
        (self.game / "gta_sa.exe").write_bytes(b"fake-exe")

        self.fake_bin = self.root / "bin"
        self.fake_bin.mkdir()
        (self.fake_bin / "DevHotReload.asi").write_bytes(b"host-asi-v1")
        (self.fake_bin / "SampleMod.asi").write_bytes(b"sample-asi-v1")
        (self.fake_bin / "SampleMod.pdb").write_bytes(b"sample-pdb-v1")
        (self.fake_bin / "coop.dll").write_bytes(b"coop-dll-v1")

    def tearDown(self):
        self.tmp.cleanup()

    def test_dev_host_registered_as_non_release_and_excluded_from_release_manifest(self):
        reg = mod_registry.load_registry(ROOT)
        self.assertIn("dev-hot-reload", reg)
        host = reg["dev-hot-reload"]
        self.assertFalse(host["release"])
        self.assertFalse(host["defaultEnabled"])
        self.assertEqual(host["build"]["target"], "hot_reload")
        self.assertEqual(host["build"]["out"], "DevHotReload.asi")

        # Excluded from player release manifest & default/full profiles.
        release_ids = [c["id"] for c in mod_registry.manifest_components(reg, release_only=True)]
        self.assertNotIn("dev-hot-reload", release_ids)
        default_sel, _, _ = mod_registry.resolve_selection(reg, profile="default", include_non_release=False)
        self.assertNotIn("dev-hot-reload", default_sel)
        full_sel, _, _ = mod_registry.resolve_selection(reg, profile="full", include_non_release=False)
        self.assertNotIn("dev-hot-reload", full_sel)

        # Auto-discovered by build_targets.
        targets = mod_registry.build_targets(ROOT)
        self.assertIn("hot_reload", targets)
        self.assertEqual(targets["hot_reload"]["out"], "DevHotReload.asi")

    def test_driver_watches_rust_but_only_shared_gps_also_rebuilds_client(self):
        driver = ROOT / 'modpack/mods/self-driving'
        watched = dev.snapshot_mtimes(dev.build_watch_spec('self_driving'))
        for name in ('src/app/driver.rs', 'Cargo.toml', 'Cargo.lock', 'rust-toolchain.toml', 'src/gps/Gps.cpp'):
            with self.subTest(name=name):
                path = driver / name
                self.assertIn(path, watched)
                plan = dev.classify_changed_paths([path], 'all')
                self.assertEqual(plan['mod_targets'], ['self_driving'])
                self.assertEqual(plan['coop_changed'], name == 'src/gps/Gps.cpp')

    def test_atomic_copy_replaces_without_temp_residue(self):
        src = self.root / "src.bin"
        dst = self.game / "scripts" / "hotreload" / "mod.asi"
        src.write_bytes(b"v1")
        dev.atomic_copy(src, dst)
        self.assertEqual(dst.read_bytes(), b"v1")

        src.write_bytes(b"v2-longer")
        dev.atomic_copy(src, dst)
        self.assertEqual(dst.read_bytes(), b"v2-longer")
        self.assertEqual(list(dst.parent.glob("*.tmp.*")), [])

    def test_scaffold_hot_reload_mod_is_auto_discovered_by_dev_and_registry(self):
        repo = self.root / "repo"
        (repo / "modpack" / "hot-reload").mkdir(parents=True)
        (repo / "modpack" / "hot-reload" / "hot_reload_api.h").write_text("// api\n", encoding="utf-8")

        with mock.patch.multiple(modpack_mod, ROOT=repo, PACK=repo / "modpack"):
            mod_dir = modpack_mod.scaffold_new_mod(
                "sample-mod", name="Sample Mod", with_ini=True, hot_reload=True
            )
            self.assertTrue((mod_dir / "mod.json").is_file())
            cpp_text = (mod_dir / "sample_mod.cpp").read_text(encoding="utf-8")
            self.assertIn("HotReloadGetApiVersion", cpp_text)
            self.assertIn("HotReloadInit", cpp_text)
            self.assertIn("HotReloadOnConfigChanged", cpp_text)

        discovered = dev.discover_hot_reload_mods(repo)
        self.assertEqual(len(discovered), 1)
        mod = discovered[0]
        self.assertEqual(mod["id"], "sample-mod")
        self.assertEqual(mod["target"], "sample_mod")
        self.assertEqual(mod["bin"], "SampleMod.asi")
        self.assertEqual(mod["install_to"], "scripts/SampleMod.asi")
        self.assertEqual(mod["ini_dst"], "scripts/SampleMod.ini")

        # Verify classify_changed_paths works dynamically with registry-discovered mods.
        plan = dev.classify_changed_paths([
            mod_dir / "sample_mod.cpp",
            mod_dir / "SampleMod.ini",
            mod_dir / "mod.json",
            repo / "src/client/app/core/Core.cpp",
        ], "all", mods=discovered, root=repo)
        self.assertEqual(plan["mod_targets"], ["sample_mod"])
        self.assertEqual(len(plan["ini_mods"]), 1)
        self.assertTrue(plan["registry_changed"])
        self.assertTrue(plan["coop_changed"])
        self.assertFalse(plan["host_changed"])

        # Changing shared ABI header triggers both host and discovered hot-reload mods.
        api_plan = dev.classify_changed_paths(
            [repo / "modpack/hot-reload/hot_reload_api.h"], "all", mods=discovered, root=repo
        )
        self.assertTrue(api_plan["host_changed"])
        self.assertEqual(api_plan["mod_targets"], ["sample_mod"])

    def test_deploy_and_teardown_roundtrip_preserves_static_backup(self):
        static_asi = self.game / "scripts" / "SampleMod.asi"
        static_asi.write_bytes(b"original-release-sample")
        fake_ini = self.root / "SampleMod.ini"
        fake_ini.write_text("[General]\nEnabled=1\n", encoding="utf-8")
        mod = {
            "id": "sample-mod",
            "target": "sample_mod",
            "bin": "SampleMod.asi",
            "pdb": "SampleMod.pdb",
            "install_to": "scripts/SampleMod.asi",
            "watch_dirs": ["modpack/mods/sample-mod"],
            "watch_exts": {".cpp", ".h"},
            "ini_src": str(fake_ini),
            "ini_dst": "scripts/SampleMod.ini",
        }

        with mock.patch.object(dev, "bin_dir", return_value=self.fake_bin), \
             mock.patch.object(dev, "is_game_running", return_value=False):
            self.assertTrue(dev.deploy_host(self.game, debug=False))
            dev.deploy_hot_reload_mod(self.game, mod, debug=False, deploy_ini=True)

            self.assertFalse(static_asi.exists())
            self.assertEqual((self.game / "scripts" / "SampleMod.asi.dev-backup").read_bytes(),
                             b"original-release-sample")
            self.assertEqual((self.game / "scripts" / "DevHotReload.asi").read_bytes(), b"host-asi-v1")
            self.assertEqual((self.game / "scripts" / "hotreload" / "SampleMod.asi").read_bytes(), b"sample-asi-v1")
            self.assertTrue((self.game / "scripts" / "SampleMod.ini").is_file())

            # Re-deploying preserves existing INI when overwrite_ini=False.
            (self.game / "scripts" / "SampleMod.ini").write_text("[General]\nEnabled=0\n", encoding="utf-8")
            (self.fake_bin / "SampleMod.asi").write_bytes(b"sample-asi-v2")
            dev.deploy_hot_reload_mod(self.game, mod, debug=False, deploy_ini=True, overwrite_ini=False)
            self.assertEqual((self.game / "scripts" / "hotreload" / "SampleMod.asi").read_bytes(), b"sample-asi-v2")
            self.assertIn("Enabled=0", (self.game / "scripts" / "SampleMod.ini").read_text(encoding="utf-8"))

            # Teardown removes dev host + hotreload dir and restores original static SampleMod.asi.
            dev.teardown_dev(self.game, debug=False, mods=[mod])
            self.assertFalse((self.game / "scripts" / "DevHotReload.asi").exists())
            self.assertFalse((self.game / "scripts" / "hotreload").exists())
            self.assertFalse((self.game / "scripts" / "SampleMod.asi.dev-backup").exists())
            self.assertEqual(static_asi.read_bytes(), b"original-release-sample")

    def test_shared_modpack_dev_json_preserves_selected_mods(self):
        cfg_file = self.root / ".modpack-dev.json"
        cfg_file.write_text(json.dumps({"selectedMods": ["core", "silentpatch"]}), encoding="utf-8")
        with mock.patch.object(dev, "CONFIG_FILE", cfg_file), \
             mock.patch.object(dev, "LEGACY_CONFIG_FILE", self.root / ".dev-config.json"):
            dev.remember_game_dir(self.game)
            saved = json.loads(cfg_file.read_text(encoding="utf-8"))
            self.assertEqual(saved["gameDir"], str(self.game))
            self.assertEqual(saved["selectedMods"], ["core", "silentpatch"])


if __name__ == "__main__":
    unittest.main()
