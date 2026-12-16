import configparser
import importlib.util
from pathlib import Path
import tempfile
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("modpack_builder", ROOT / "tools/modpack.py")
builder = importlib.util.module_from_spec(spec)
spec.loader.exec_module(builder)


class PackagingTests(unittest.TestCase):
    def test_path_validation(self):
        for name in ("../escape", "/absolute", "C:/escape", "x\\y", "x/../y", "x./file", "x//file"):
            with self.subTest(name=name), self.assertRaises(ValueError):
                builder.safe_path(ROOT, name)
        self.assertEqual(builder.safe_path(ROOT, "scripts/plugin.asi"), ROOT / "scripts/plugin.asi")

    def test_dependency_zip_reproducibility(self):
        test_root = ROOT / ".modpack-test"
        test_root.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=test_root) as tmp:
            root = Path(tmp)
            payload = root / "payload"
            payload.mkdir()
            (payload / "b.dat").write_bytes(b"second")
            (payload / "a.dat").write_bytes(b"first")
            builder.make_zip(payload, root / "one.zip")
            builder.make_zip(payload, root / "two.zip")
            self.assertEqual(builder.sha(root / "one.zip"), builder.sha(root / "two.zip"))
            with zipfile.ZipFile(root / "one.zip") as archive:
                self.assertEqual(archive.namelist(), ["a.dat", "b.dat"])
                self.assertEqual(archive.read("a.dat"), b"first")

    def test_default_coop_ini_uses_auto_borderless(self):
        cfg = configparser.ConfigParser()
        cfg.read(ROOT / "modpack/config/coop/coop.ini", encoding="utf-8")
        self.assertEqual(cfg.get("game", "windowed"), "1")
        self.assertEqual(cfg.get("game", "borderless"), "1")
        self.assertFalse(cfg.has_option("game", "width"))
        self.assertFalse(cfg.has_option("game", "height"))

    def test_default_coop_ini_has_discord_defaults(self):
        cfg = configparser.ConfigParser()
        cfg.read(ROOT / "modpack/config/coop/coop.ini", encoding="utf-8")
        self.assertEqual(cfg.get("discord", "enabled"), "1")
        self.assertEqual(cfg.get("discord", "large_image"), "sa_coop_logo")
        self.assertEqual(cfg.get("discord", "button_label"), "GitHub / Download")
        self.assertEqual(cfg.get("discord", "button_url"), "https://github.com/C-q9999IxxxxEsc/gta-sa-coop-pack")
        self.assertTrue(cfg.has_option("discord", "app_id"))
        self.assertTrue(cfg.has_option("discord", "button2_label"))
        self.assertTrue(cfg.has_option("discord", "button2_url"))

    def test_default_ped_robbery_ini_is_valid(self):
        cfg = configparser.ConfigParser()
        cfg.read(ROOT / "modpack/mods/ped-robbery/PedRobbery.ini", encoding="utf-8")
        self.assertEqual(cfg.get("General", "Enabled"), "1")
        self.assertEqual(cfg.get("Keys", "RobKey"), "R")
        self.assertEqual(cfg.get("Keys", "GreetKey"), "Y")
        self.assertEqual(cfg.get("Keys", "AntagonizeKey"), "N")
        self.assertEqual(cfg.get("Keys", "DefuseKey"), "X")

    def test_default_ask_for_ride_ini_is_valid(self):
        cfg = configparser.ConfigParser()
        cfg.read(ROOT / "modpack/mods/ask-for-ride/AskForRide.ini", encoding="utf-8")
        self.assertEqual(cfg.get("General", "Enabled"), "1")
        self.assertAlmostEqual(cfg.getfloat("General", "NormalCruiseSpeed"), 18.0)
        self.assertAlmostEqual(cfg.getfloat("General", "HurryCruiseSpeed"), 38.0)
        self.assertEqual(cfg.getint("General", "NormalDrivingStyle"), 0)
        self.assertEqual(cfg.getint("General", "HurryDrivingStyle"), 2)
        self.assertAlmostEqual(cfg.getfloat("General", "ArrivalRadius"), 18.0)
        self.assertAlmostEqual(cfg.getfloat("General", "WaypointAutoClearGraceRadius"), 45.0)
        self.assertAlmostEqual(cfg.getfloat("DriverAI", "LaneOffsetMeters"), 2.0)
        self.assertAlmostEqual(cfg.getfloat("DriverAI", "MinLookaheadMeters"), 6.0)
        self.assertAlmostEqual(cfg.getfloat("DriverAI", "MaxLookaheadMeters"), 24.0)
        self.assertEqual(cfg.getint("DriverAI", "EnableEmergencyReposition"), 1)
        self.assertEqual(cfg.get("Keys", "AskRideKey"), "HOST")
        self.assertEqual(cfg.get("Keys", "HurryKey"), "HOST")
        self.assertEqual(cfg.get("Keys", "PullOverKey"), "HOST")
        self.assertEqual(cfg.get("Keys", "ExitKey"), "HOST")

    def test_default_directory_limits_ini_is_valid(self):
        cfg = configparser.ConfigParser()
        cfg.read(ROOT / "modpack/directory-limits/DirectoryLimits.ini", encoding="utf-8")
        self.assertEqual(cfg.getint("DirectoryLimits", "ClothesDirectory"), 800)
        self.assertEqual(cfg.getint("DirectoryLimits", "CutsceneDirectory"), 800)

    def test_default_widescreen_fix_ini_is_valid(self):
        cfg = configparser.ConfigParser()
        cfg.read(ROOT / "modpack/widescreen-fix/WidescreenFix.ini", encoding="utf-8")
        self.assertEqual(cfg.get("WidescreenFix", "ForceAspectRatio"), "auto")
        self.assertEqual(cfg.getint("WidescreenFix", "HorPlusFOV"), 1)
        self.assertEqual(cfg.getint("WidescreenFix", "RestoreCutsceneFOV"), 1)
        self.assertAlmostEqual(cfg.getfloat("WidescreenFix", "FovMultiplier"), 1.0)
        self.assertEqual(cfg.getint("WidescreenFix", "FixHudAspect"), 1)
        self.assertAlmostEqual(cfg.getfloat("WidescreenFix", "HudScale"), 0.80)
        self.assertAlmostEqual(cfg.getfloat("WidescreenFix", "HudWidthScale"), 1.0)
        self.assertAlmostEqual(cfg.getfloat("WidescreenFix", "HudHeightScale"), 1.0)
        self.assertEqual(cfg.getint("WidescreenFix", "UnlockResolutions"), 1)

    def test_default_pigeons_ini_is_valid(self):
        cfg = configparser.ConfigParser()
        cfg.read(ROOT / "modpack/mods/pigeons/Pigeons.ini", encoding="utf-8")
        self.assertEqual(cfg.get("General", "Enabled"), "1")
        self.assertEqual(cfg.get("General", "MaxPigeons"), "18")
        self.assertEqual(cfg.get("Keys", "FeedKey"), "J")
        self.assertEqual(cfg.get("Keys", "CommandKey"), "K")
        self.assertEqual(cfg.get("Keys", "ProvokeKey"), "L")
        self.assertEqual(cfg.get("Combat", "EnableHostileRetaliation"), "1")

    def test_default_gasoline_ini_is_valid(self):
        cfg = configparser.ConfigParser()
        cfg.read(ROOT / "modpack/mods/gasoline/Gasoline.ini", encoding="utf-8")
        self.assertEqual(cfg.get("General", "Enabled"), "1")
        self.assertEqual(cfg.getint("Settings", "Time"), 2000)
        self.assertEqual(cfg.getint("Settings", "On Mission"), 0)
        self.assertEqual(cfg.getint("Fuel canister", "Price"), 150)
        self.assertEqual(cfg.getint("Fuel canister", "HoldMs"), 2000)


if __name__ == "__main__":
    unittest.main()
