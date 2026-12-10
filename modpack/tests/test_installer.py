"""Integration tests against disposable game fixtures, never the real GTA install."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
POWERSHELL = shutil.which("powershell.exe")


def digest(data):
    return hashlib.sha256(data).hexdigest()


@unittest.skipUnless(POWERSHELL, "Windows PowerShell is required")
class InstallerTests(unittest.TestCase):
    def setUp(self):
        test_root = ROOT / ".modpack-test"
        test_root.mkdir(exist_ok=True)
        self.temporary = tempfile.TemporaryDirectory(prefix="installer ", dir=test_root)
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.game = self.root / "Game with spaces"
        self.release = self.root / "Release with spaces"
        self.payload = self.release / "payload"
        self.game.mkdir()
        self.payload.mkdir(parents=True)
        self.localappdata = self.root / "LocalAppData"
        self.localappdata.mkdir()
        self.put(self.game, "gta_sa.exe", b"fixture-executable")
        self.put(self.game, "models/gta3.img", b"fixture-base-game")
        self.put(self.game, "vorbisFile.dll", b"original-vorbis")
        shutil.copyfile(ROOT / "modpack/installer/Install.ps1", self.release / "Install.ps1")
        data = {
            "vorbisFile.dll": b"fixture-loader",
            "coop.asi": b"fixture-client",
            "coop/coop.ini": b"[game]\nwindowed=1\n",
            "scripts/ShoppingDatCompatibility.asi": b"fixture-shopping",
            "scripts/ShoppingDatLimitAdjusterSA.dll": b"fixture-vendor",
        }
        entries = []
        for name, content in data.items():
            self.put(self.payload, name, content)
            entries.append({"path": name, "sha256": digest(content), "size": len(content),
                            "preserveExisting": name == "coop/coop.ini"})
        self.manifest = {
            "schemaVersion": 1, "name": "Fixture Pack", "version": "0.1.0", "buildId": "fixture",
            "executableSha256": digest(b"fixture-executable"),
            "originalVorbisSha256": digest(b"original-vorbis"), "files": entries,
        }
        self.save_manifest()

    @staticmethod
    def put(root, relative, content):
        path = root / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(content)
        return path

    def save_manifest(self):
        (self.release / "manifest.json").write_text(json.dumps(self.manifest), encoding="utf-8")

    def run_setup(self, *args, succeeds=True):
        env = {k: v for k, v in os.environ.items() if k.upper() != "PSMODULEPATH"}
        env["LOCALAPPDATA"] = str(self.localappdata)
        result = subprocess.run(
            [POWERSHELL, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
             str(self.release / "Install.ps1"), "-GamePath", str(self.game), *args],
            env=env, capture_output=True, text=True, timeout=60,
        )
        if succeeds:
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        else:
            self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        return result.stdout + result.stderr

    def game_files(self):
        return {p.relative_to(self.game).as_posix(): p.read_bytes()
                for p in self.game.rglob("*") if p.is_file() and ".gta-sa-coop-pack" not in p.parts}

    def test_preflight_has_no_side_effects(self):
        before = self.game_files()
        self.assertIn("Preflight passed", self.run_setup("-CheckOnly"))
        self.assertEqual(self.game_files(), before)
        self.assertFalse((self.game / ".gta-sa-coop-pack").exists())

    def test_install_rerun_and_restore_originals(self):
        self.put(self.game, "coop.asi", b"previous-client")
        self.put(self.game, "coop/coop.ini", b"private-player-settings")
        self.put(self.game, "coop/server-data/profile.bin", b"private-progress")
        before = self.game_files()
        self.run_setup()
        self.assertEqual((self.game / "coop/coop.ini").read_bytes(), b"private-player-settings")
        self.assertEqual((self.game / "vorbisHooked.dll").read_bytes(), b"original-vorbis")
        self.assertIn("already installed", self.run_setup())
        transactions = self.game / ".gta-sa-coop-pack/transactions"
        self.assertEqual(len(list(transactions.iterdir())), 1)
        self.run_setup("-Uninstall")
        self.assertEqual(self.game_files(), before)
        self.run_setup()  # a completed uninstall does not block a fresh install

    def test_uninstall_saves_files_modified_after_install(self):
        self.run_setup()
        (self.game / "coop/coop.ini").write_bytes(b"new-personal-settings")
        self.run_setup("-Uninstall")
        saved = list((self.game / ".gta-sa-coop-pack").glob("transactions/*/modified/coop/coop.ini"))
        self.assertEqual(len(saved), 1)
        self.assertEqual(saved[0].read_bytes(), b"new-personal-settings")

    def test_unsupported_game_and_corrupt_payload_do_not_write(self):
        before = self.game_files()
        self.manifest["executableSha256"] = "0" * 64
        self.save_manifest()
        self.assertIn("Unsupported GTA executable", self.run_setup(succeeds=False))
        self.assertEqual(self.game_files(), before)
        self.manifest["executableSha256"] = digest(b"fixture-executable")
        self.save_manifest()
        (self.payload / "coop.asi").write_bytes(b"corrupted")
        self.assertIn("damaged", self.run_setup(succeeds=False))
        self.assertEqual(self.game_files(), before)

    def test_duplicate_vendor_plugin_is_rejected(self):
        self.put(self.game, "modloader/old/ShoppingDatLimitAdjusterSA.asi", b"old-plugin")
        before = self.game_files()
        self.assertIn("Conflicting duplicate plugin", self.run_setup(succeeds=False))
        self.assertEqual(self.game_files(), before)

    def test_virtualstore_overlay_is_rejected(self):
        relative = str(self.game)[3:]
        self.put(self.localappdata / "VirtualStore" / relative, "coop/coop.ini", b"redirected-settings")
        before = self.game_files()
        self.assertIn("VirtualStore", self.run_setup(succeeds=False))
        self.assertEqual(self.game_files(), before)

    def test_unknown_loader_is_not_overwritten(self):
        self.put(self.game, "vorbisFile.dll", b"other-loader")
        before = self.game_files()
        self.assertIn("different ASI loader", self.run_setup(succeeds=False))
        self.assertEqual(self.game_files(), before)

    def test_path_traversal_is_rejected(self):
        self.manifest["files"][0]["path"] = "../outside.dll"
        self.save_manifest()
        before = self.game_files()
        self.assertIn("Invalid manifest path", self.run_setup(succeeds=False))
        self.assertEqual(self.game_files(), before)
        self.assertFalse((self.root / "outside.dll").exists())

    def test_mid_install_failure_rolls_back(self):
        # A regular file in place of a directory makes the later scripts copy
        # fail after vorbisFile.dll/coop.asi have already been replaced.
        self.put(self.game, "scripts", b"existing-unrelated-file")
        self.put(self.game, "coop.asi", b"previous-client")
        before = self.game_files()
        self.assertIn("original files were restored", self.run_setup(succeeds=False))
        self.assertEqual(self.game_files(), before)
        self.assertFalse((self.game / ".gta-sa-coop-pack/active.json").exists())

    def test_corrupted_backup_stops_uninstall_without_changing_game(self):
        self.run_setup()
        backup = next((self.game / ".gta-sa-coop-pack").glob("transactions/*/backups/*"))
        backup.write_bytes(b"corrupt-backup")
        before = self.game_files()
        self.assertIn("Backup is missing or damaged", self.run_setup("-Uninstall", succeeds=False))
        self.assertEqual(self.game_files(), before)


if __name__ == "__main__":
    unittest.main()
