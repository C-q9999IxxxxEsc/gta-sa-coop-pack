import importlib.util
from pathlib import Path
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("dev_hotreload", ROOT / "tools/dev.py")
dev = importlib.util.module_from_spec(spec)
spec.loader.exec_module(dev)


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
        (self.fake_bin / "PedRobbery.asi").write_bytes(b"pedrob-asi-v1")
        (self.fake_bin / "PedRobbery.pdb").write_bytes(b"pedrob-pdb-v1")
        (self.fake_bin / "coop.dll").write_bytes(b"coop-dll-v1")

    def tearDown(self):
        self.tmp.cleanup()

    def test_atomic_copy_replaces_without_temp_residue(self):
        src = self.root / "src.bin"
        dst = self.game / "scripts" / "hotreload" / "mod.asi"
        src.write_bytes(b"v1")
        dev.atomic_copy(src, dst)
        self.assertEqual(dst.read_bytes(), b"v1")

        src.write_bytes(b"v2-longer")
        dev.atomic_copy(src, dst)
        self.assertEqual(dst.read_bytes(), b"v2-longer")
        leftovers = list(dst.parent.glob("*.tmp.*"))
        self.assertEqual(leftovers, [])

    def test_deploy_and_teardown_roundtrip_preserves_static_backup(self):
        static_asi = self.game / "scripts" / "PedRobbery.asi"
        static_asi.write_bytes(b"original-release-pedrob")
        fake_ini = self.root / "PedRobbery.ini"
        fake_ini.write_text("[General]\nEnabled=1\n[Keys]\nRobKey=R\n", encoding="utf-8")
        mod = dict(dev.HOT_RELOAD_MODS[0], ini_src=str(fake_ini))

        with mock.patch.object(dev, "bin_dir", return_value=self.fake_bin), \
             mock.patch.object(dev, "is_game_running", return_value=False):
            self.assertTrue(dev.deploy_host(self.game, debug=False))
            dev.deploy_hot_reload_mod(self.game, mod, debug=False, deploy_ini=True)

            # Static release copy is safely parked, hot-reload copy & host are in place.
            self.assertFalse(static_asi.exists())
            self.assertEqual((self.game / "scripts" / "PedRobbery.asi.dev-backup").read_bytes(),
                             b"original-release-pedrob")
            self.assertEqual((self.game / "scripts" / "DevHotReload.asi").read_bytes(), b"host-asi-v1")
            self.assertEqual((self.game / "scripts" / "hotreload" / "PedRobbery.asi").read_bytes(), b"pedrob-asi-v1")
            self.assertTrue((self.game / "scripts" / "PedRobbery.ini").is_file())

            # Re-deploying does not clobber existing INI when overwrite_ini=False.
            (self.game / "scripts" / "PedRobbery.ini").write_text("[Keys]\nRobKey=E\n", encoding="utf-8")
            (self.fake_bin / "PedRobbery.asi").write_bytes(b"pedrob-asi-v2")
            dev.deploy_hot_reload_mod(self.game, mod, debug=False, deploy_ini=True, overwrite_ini=False)
            self.assertEqual((self.game / "scripts" / "hotreload" / "PedRobbery.asi").read_bytes(), b"pedrob-asi-v2")
            self.assertIn("RobKey=E", (self.game / "scripts" / "PedRobbery.ini").read_text(encoding="utf-8"))

            # Teardown removes dev host + hotreload dir and restores original static PedRobbery.asi.
            dev.teardown_dev(self.game, debug=False)
            self.assertFalse((self.game / "scripts" / "DevHotReload.asi").exists())
            self.assertFalse((self.game / "scripts" / "hotreload").exists())
            self.assertFalse((self.game / "scripts" / "PedRobbery.asi.dev-backup").exists())
            self.assertEqual(static_asi.read_bytes(), b"original-release-pedrob")

    def test_classify_changed_paths(self):
        plan = dev.classify_changed_paths([
            ROOT / "modpack/ped-robbery/hud.cpp",
            ROOT / "modpack/config/scripts/PedRobbery.ini",
            ROOT / "src/client/app/core/Core.cpp",
        ], "all")
        self.assertEqual(plan["mod_targets"], ["ped_robbery"])
        self.assertEqual(len(plan["ini_mods"]), 1)
        self.assertFalse(plan["host_changed"])
        self.assertTrue(plan["coop_changed"])

        # Changing shared ABI header triggers both host and active hot-reloadable mod rebuilds.
        with mock.patch.object(dev, "active_hot_reload_mods", return_value=dev.HOT_RELOAD_MODS):
            api_plan = dev.classify_changed_paths([ROOT / "modpack/hot-reload/hot_reload_api.h"], "all")
        self.assertTrue(api_plan["host_changed"])
        self.assertIn("ped_robbery", api_plan["mod_targets"])

    def test_dev_host_is_excluded_from_release_modpack_builder(self):
        modpack_src = (ROOT / "tools/modpack.py").read_text(encoding="utf-8")
        self.assertNotIn("DevHotReload", modpack_src)


if __name__ == "__main__":
    unittest.main()
