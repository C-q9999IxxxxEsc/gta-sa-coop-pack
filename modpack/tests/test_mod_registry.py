"""Tests for declarative mod registry, fast dev sync, scaffolding, and third-party mod import."""
import hashlib
import importlib.util
import json
from pathlib import Path
import shutil
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]


def load_tool(name: str, rel_path: str):
    spec = importlib.util.spec_from_file_location(name, ROOT / rel_path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


registry_mod = load_tool("mod_registry_test", "tools/mod_registry.py")
modpack_mod = load_tool("modpack_test", "tools/modpack.py")


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


class ModRegistryTests(unittest.TestCase):
    def test_real_repo_registry_discovers_core_deps_and_shopping_compat(self):
        reg = registry_mod.load_registry(ROOT)
        self.assertIn("core", reg)
        self.assertTrue(reg["core"]["required"])
        self.assertIn("shopping-compat", reg)
        self.assertEqual(reg["shopping-compat"]["kind"], "source")
        self.assertEqual(reg["shopping-compat"]["dependsOn"], ["shopping"])
        for dep_id in ("silentpatch", "modloader", "framerate", "clothing", "shopping"):
            self.assertIn(dep_id, reg)
            self.assertEqual(reg[dep_id]["kind"], "dependency")
        self.assertIn("widescreen", reg)
        self.assertEqual(reg["widescreen"]["kind"], "source")
        self.assertTrue(reg["widescreen"]["defaultEnabled"])
        self.assertNotIn("fastman92", reg)
        self.assertIn("directory-limits", reg)
        self.assertEqual(reg["directory-limits"]["kind"], "source")
        self.assertTrue(reg["directory-limits"]["defaultEnabled"])

        targets = registry_mod.build_targets(ROOT)
        self.assertIn("shopping", targets)
        self.assertEqual(targets["shopping"]["out"], "ShoppingDatCompatibility.asi")
        self.assertEqual(targets["shopping"]["sources"], ["modpack/shopping-compat/shopping-compat.cpp"])
        self.assertIn("directory_limits", targets)
        self.assertEqual(targets["directory_limits"]["out"], "DirectoryLimits.asi")
        self.assertEqual(targets["directory_limits"]["sources"], ["modpack/directory-limits/directory_limits.cpp"])
        self.assertIn("widescreen_fix", targets)
        self.assertEqual(targets["widescreen_fix"]["out"], "WidescreenFix.asi")
        self.assertEqual(targets["widescreen_fix"]["sources"], ["modpack/widescreen-fix/widescreen_fix.cpp"])

        self.assertIn("ped-robbery", reg)
        self.assertEqual(reg["ped-robbery"]["kind"], "source")
        self.assertTrue(reg["ped-robbery"]["defaultEnabled"])
        self.assertIn("ped_robbery", targets)
        self.assertEqual(targets["ped_robbery"]["out"], "PedRobbery.asi")
        hr_ids = {m["id"] for m in registry_mod.hot_reload_mods(ROOT)}
        self.assertIn("ped-robbery", hr_ids)

        self.assertIn("ask-for-ride", reg)
        self.assertEqual(reg["ask-for-ride"]["kind"], "source")
        self.assertTrue(reg["ask-for-ride"]["defaultEnabled"])
        self.assertEqual(reg["ask-for-ride"]["dependsOn"], ["ped-robbery", "self-driving"])
        self.assertIn("ask_for_ride", targets)
        self.assertEqual(targets["ask_for_ride"]["out"], "AskForRide.asi")
        self.assertIn("ask-for-ride", hr_ids)
        self.assertEqual(reg["self-driving"]["dependsOn"], [])
        self.assertTrue(reg["self-driving"]["defaultEnabled"])
        self.assertEqual(targets["self_driving"]["out"], "SelfDriving.asi")
        self.assertIn("self-driving", hr_ids)

        self.assertIn("pigeons", reg)
        self.assertEqual(reg["pigeons"]["kind"], "source")
        self.assertTrue(reg["pigeons"]["defaultEnabled"])
        self.assertIn("pigeons", targets)
        self.assertEqual(targets["pigeons"]["out"], "Pigeons.asi")
        self.assertIn("pigeons", hr_ids)

        self.assertIn("fair-police", hr_ids)
        self.assertEqual(targets["fair_police"]["out"], "FairPolice.asi")
        self.assertNotIn("fair-police", registry_mod.resolve_selection(reg, profile="default")[0])
        self.assertIn("fair-police", registry_mod.resolve_selection(reg, profile="full")[0])

        self.assertIn("gasoline", hr_ids)
        self.assertEqual(targets["gasoline"]["out"], "Gasoline.asi")
        self.assertNotIn("gasoline", registry_mod.resolve_selection(reg, profile="default")[0])
        self.assertIn("gasoline", registry_mod.resolve_selection(reg, profile="full")[0])

        self.assertIn("lively-peds", reg)
        self.assertEqual(reg["lively-peds"]["kind"], "source")
        self.assertFalse(reg["lively-peds"]["defaultEnabled"])
        self.assertTrue(reg["lively-peds"]["release"])
        self.assertIn("lively-peds", hr_ids)
        self.assertEqual(targets["lively_peds"]["out"], "LivelyPeds.asi")
        self.assertNotIn("lively-peds", registry_mod.resolve_selection(reg, profile="default")[0])
        self.assertIn("lively-peds", registry_mod.resolve_selection(reg, profile="full")[0])
        self.assertIn("lively-peds", registry_mod.resolve_selection(reg, profile="default", enable=["lively-peds"])[0])

    def test_resolve_selection_dependencies_and_profiles(self):
        reg = registry_mod.load_registry(ROOT)

        minimal, auto_en, auto_dis = registry_mod.resolve_selection(reg, profile="minimal")
        self.assertEqual(minimal, ["core"])
        self.assertEqual(auto_en, [])
        self.assertEqual(auto_dis, [])

        # Enabling clothing from minimal pulls in modloader, directory-limits, shopping-compat, and shopping.
        with_clothing, auto_en, _ = registry_mod.resolve_selection(reg, mods=["clothing"])
        self.assertIn("core", with_clothing)
        self.assertIn("clothing", with_clothing)
        for dep in ("modloader", "directory-limits", "shopping-compat", "shopping"):
            self.assertIn(dep, with_clothing)
            self.assertIn(dep, auto_en)
        self.assertNotIn("fastman92", with_clothing)

        # Disabling modloader from default auto-disables framerate and clothing.
        no_ml, _, auto_dis = registry_mod.resolve_selection(reg, disable=["modloader"])
        self.assertNotIn("modloader", no_ml)
        self.assertNotIn("framerate", no_ml)
        self.assertNotIn("clothing", no_ml)
        self.assertIn("framerate", auto_dis)
        self.assertIn("clothing", auto_dis)
        self.assertIn("silentpatch", no_ml)

        # Enabling ask-for-ride from minimal auto-enables ped-robbery and self-driving.
        with_ride, auto_en, _ = registry_mod.resolve_selection(reg, mods=["ask-for-ride"])
        self.assertIn("ask-for-ride", with_ride)
        self.assertIn("ped-robbery", with_ride)
        self.assertIn("ped-robbery", auto_en)
        self.assertIn("self-driving", auto_en)

        # Disabling ped-robbery from default auto-disables ask-for-ride, not driver-seat AI.
        no_robbery, _, auto_dis = registry_mod.resolve_selection(reg, disable=["ped-robbery"])
        self.assertNotIn("ped-robbery", no_robbery)
        self.assertNotIn("ask-for-ride", no_robbery)
        self.assertIn("self-driving", no_robbery)
        self.assertIn("ask-for-ride", auto_dis)

        # Disabling required core fails.
        with self.assertRaises(ValueError):
            registry_mod.resolve_selection(reg, disable=["core"])

        # Conflicting enable + disable fails.
        with self.assertRaises(ValueError):
            registry_mod.resolve_selection(reg, mods=["clothing"], disable=["modloader"])

    def test_auto_discovery_and_cycle_detection_in_temp_repo(self):
        test_root = ROOT / ".modpack-test"
        test_root.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=test_root) as tmp:
            repo = Path(tmp)
            (repo / "modpack" / "mods" / "alpha").mkdir(parents=True)
            (repo / "modpack" / "mods" / "alpha" / "alpha.cpp").write_text("// alpha\n", encoding="utf-8")
            (repo / "modpack" / "mods" / "alpha" / "Alpha.ini").write_text("[General]\nEnabled=1\n", encoding="utf-8")
            (repo / "modpack" / "mods" / "alpha" / "mod.json").write_text(json.dumps({
                "schemaVersion": 1,
                "id": "alpha",
                "name": "Alpha Mod",
                "description": "Test ASI mod",
                "build": {
                    "target": "alpha_mod",
                    "out": "Alpha.asi",
                    "sources": ["*.cpp"],
                    "hotReload": True,
                },
                "install": [{"from": "build:Alpha.asi", "to": "scripts/Alpha.asi"}],
                "configs": [{"from": "Alpha.ini", "to": "scripts/Alpha.ini", "preserveExisting": True}],
            }), encoding="utf-8")

            reg = registry_mod.load_registry(repo)
            self.assertIn("alpha", reg)
            targets = registry_mod.build_targets(repo)
            self.assertIn("alpha_mod", targets)
            hr = registry_mod.hot_reload_mods(repo)
            self.assertEqual(len(hr), 1)
            self.assertEqual(hr[0]["target"], "alpha_mod")
            self.assertEqual(hr[0]["ini_dst"], "scripts/Alpha.ini")

            # Introduce circular dependency alpha <-> beta.
            (repo / "modpack" / "mods" / "beta").mkdir(parents=True)
            (repo / "modpack" / "mods" / "beta" / "mod.json").write_text(json.dumps({
                "schemaVersion": 1, "id": "beta", "name": "Beta", "dependsOn": ["alpha"],
            }), encoding="utf-8")
            alpha_cfg = json.loads((repo / "modpack" / "mods" / "alpha" / "mod.json").read_text(encoding="utf-8"))
            alpha_cfg["dependsOn"] = ["beta"]
            (repo / "modpack" / "mods" / "alpha" / "mod.json").write_text(json.dumps(alpha_cfg), encoding="utf-8")
            with self.assertRaises(ValueError):
                registry_mod.load_registry(repo)


class ModpackSyncAndCliTests(unittest.TestCase):
    def setUp(self):
        test_root = ROOT / ".modpack-test"
        test_root.mkdir(exist_ok=True)
        self.tmp = tempfile.TemporaryDirectory(prefix="sync-test-", dir=test_root)
        self.addCleanup(self.tmp.cleanup)
        self.repo = Path(self.tmp.name) / "repo"
        self.game = Path(self.tmp.name) / "game"
        self._setup_fake_repo()
        self._setup_fake_game()

    def _put(self, base: Path, rel: str, content: bytes):
        p = base / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(content)
        return p

    def _setup_fake_repo(self):
        self._put(self.repo, "LICENSE", b"MIT")
        self._put(self.repo, "third_party/enet/LICENSE", b"ENet")
        self._put(self.repo, "third_party/minhook/LICENSE.txt", b"MinHook")
        self._put(self.repo, "third_party/fontawesome/LICENSE.txt", b"FA")
        self._put(self.repo, "third_party/zerotier/LICENSE-MPL.txt", b"MPL")
        self._put(self.repo, "third_party/zerotier/ext/prometheus-cpp-lite-1.0/LICENSE", b"prometheus")
        self._put(self.repo, "third_party/zerotier/ext/nlohmann/LICENSE.MIT", b"nlohmann")
        self._put(self.repo, "modpack/version.json", json.dumps({"version": "0.1.0", "dependencyRelease": "v1"}).encode())
        self._put(self.repo, "modpack/CREDITS.md", b"Credits")
        self._put(self.repo, "modpack/config/coop/coop.ini", b"[game]\nwindowed=1\n")
        self._put(self.repo, "modpack/launcher/Play-Modpack.cmd", b"@echo off\n")
        self._put(self.repo, "package/coop/packs/default.txt", b"pack")

        # Built binaries
        self._put(self.repo, "build/release/bin/coop.dll", b"coop-v1")
        self._put(self.repo, "build/release/bin/coop-server.exe", b"server-v1")
        self._put(self.repo, "build/release/bin/vorbisFile.dll", b"loader-v1")
        self._put(self.repo, "build/release/bin/TestMod.asi", b"testmod-v1")
        self._put(self.repo, "build/release/build-info.json", json.dumps({"version": "0.1.0", "buildId": "abc123"}).encode())

        # One repo-tracked source mod with INI
        self._put(self.repo, "modpack/mods/test-mod/main.cpp", b"// test\n")
        self._put(self.repo, "modpack/mods/test-mod/TestMod.ini", b"[General]\nEnabled=1\n")
        self._put(self.repo, "modpack/mods/test-mod/mod.json", json.dumps({
            "schemaVersion": 1,
            "id": "test-mod",
            "name": "Test Mod",
            "description": "Custom test ASI",
            "build": {"target": "test_mod", "out": "TestMod.asi", "sources": ["*.cpp"]},
            "install": [{"from": "build:TestMod.asi", "to": "scripts/TestMod.asi"}],
            "configs": [{"from": "TestMod.ini", "to": "scripts/TestMod.ini", "preserveExisting": True}],
        }).encode())

        # One dependency mod in cache + lock
        dep_bytes = b"dep-asi-bytes"
        self._put(self.repo, ".modpack-cache/dependencies/scripts/DepMod.asi", dep_bytes)
        self._put(self.repo, "modpack/dependencies.json", json.dumps({
            "schemaVersion": 1,
            "components": [{
                "id": "dep-mod",
                "name": "Dep Mod",
                "description": "Pinned dependency mod",
                "required": False,
                "defaultEnabled": True,
                "dependsOn": [],
                "files": ["scripts/DepMod.asi"],
            }],
        }).encode())
        self._put(self.repo, "modpack/dependencies.lock.json", json.dumps({
            "schemaVersion": 1,
            "archive": "modpack-dependencies.zip",
            "archiveSha256": "0" * 64,
            "files": [{
                "path": "scripts/DepMod.asi",
                "sha256": sha256_bytes(dep_bytes),
                "size": len(dep_bytes),
                "component": "dep-mod",
            }],
        }).encode())

    def _setup_fake_game(self):
        self._put(self.game, "gta_sa.exe", b"fake-gta")
        self._put(self.game, "vorbisFile.dll", b"orig-vorbis")

    def _patch_modpack_paths(self):
        return mock.patch.multiple(
            modpack_mod,
            ROOT=self.repo,
            PACK=self.repo / "modpack",
            CACHE=self.repo / ".modpack-cache",
            LOCK=self.repo / "modpack" / "dependencies.lock.json",
            DEV_CONFIG=self.repo / ".modpack-dev.json",
            VORBIS_SHA256=sha256_bytes(b"orig-vorbis"),
        )

    def test_sync_incremental_toggle_preserves_ini_and_removes_disabled_mods(self):
        with self._patch_modpack_paths(), \
             mock.patch.object(modpack_mod, "_is_game_running", return_value=False):
            # Dry run does not write anything.
            dry = modpack_mod.sync_game(self.game, no_build=True, dry_run=True)
            self.assertGreater(len(dry["added"]), 0)
            self.assertFalse((self.game / "coop.asi").exists())

            # First full sync installs core, dep-mod, test-mod and backs up vorbisFile.dll.
            res1 = modpack_mod.sync_game(self.game, no_build=True)
            self.assertEqual(res1["selectedMods"], ["core", "dep-mod", "test-mod"])
            self.assertEqual((self.game / "vorbisHooked.dll").read_bytes(), b"orig-vorbis")
            self.assertEqual((self.game / "scripts/TestMod.asi").read_bytes(), b"testmod-v1")
            self.assertEqual((self.game / "scripts/DepMod.asi").read_bytes(), b"dep-asi-bytes")

            # Edit user INI and re-sync with no changes -> 0 writes, INI preserved.
            (self.game / "scripts/TestMod.ini").write_bytes(b"[General]\nEnabled=0\n")
            res2 = modpack_mod.sync_game(self.game, no_build=True)
            self.assertEqual(res2["added"], [])
            self.assertEqual(res2["updated"], [])
            self.assertEqual(res2["removed"], [])
            self.assertIn("scripts/TestMod.ini", res2["preserved"])
            self.assertEqual((self.game / "scripts/TestMod.ini").read_bytes(), b"[General]\nEnabled=0\n")

            # Disable test-mod -> removes TestMod.asi & TestMod.ini (archiving modified INI!), leaves dep-mod intact.
            res3 = modpack_mod.sync_game(self.game, disable=["test-mod"], no_build=True)
            self.assertEqual(res3["selectedMods"], ["core", "dep-mod"])
            self.assertFalse((self.game / "scripts/TestMod.asi").exists())
            self.assertFalse((self.game / "scripts/TestMod.ini").exists())
            self.assertTrue((self.game / "scripts/DepMod.asi").is_file())
            archived = self.game / ".gta-sa-coop-pack/dev-sync-modified/scripts/TestMod.ini"
            self.assertEqual(archived.read_bytes(), b"[General]\nEnabled=0\n")

            # Incremental disable of dep-mod remembers test-mod is still disabled.
            res4 = modpack_mod.sync_game(self.game, disable=["dep-mod"], no_build=True)
            self.assertEqual(res4["selectedMods"], ["core"])
            self.assertFalse((self.game / "scripts/DepMod.asi").exists())

            # Re-enable test-mod with updated binary -> copies updated TestMod.asi cleanly.
            (self.repo / "build/release/bin/TestMod.asi").write_bytes(b"testmod-v2")
            res5 = modpack_mod.sync_game(self.game, enable=["test-mod"], no_build=True)
            self.assertEqual(res5["selectedMods"], ["core", "test-mod"])
            self.assertEqual((self.game / "scripts/TestMod.asi").read_bytes(), b"testmod-v2")

    def test_source_mod_replacing_same_id_ignores_stale_lockfile_entries(self):
        # A repo-built source mod may replace a retired dependency component under the same id
        # while dependencies.lock.json retains the old entries for pinned archive compatibility.
        self._put(self.repo, ".modpack-cache/dependencies/scripts/OldMod.asi", b"old-dep-bin")
        lock = json.loads((self.repo / "modpack/dependencies.lock.json").read_text(encoding="utf-8"))
        lock["files"].append({
            "path": "scripts/OldMod.asi",
            "sha256": sha256_bytes(b"old-dep-bin"),
            "size": len(b"old-dep-bin"),
            "component": "test-mod",
        })
        self._put(self.repo, "modpack/dependencies.lock.json", json.dumps(lock).encode())

        with self._patch_modpack_paths(), \
             mock.patch.object(modpack_mod, "_is_game_running", return_value=False):
            res = modpack_mod.sync_game(self.game, no_build=True)
            self.assertIn("test-mod", res["selectedMods"])
            self.assertTrue((self.game / "scripts/TestMod.asi").is_file())
            self.assertFalse((self.game / "scripts/OldMod.asi").exists())

    def test_scaffold_new_mod_and_remove_mod(self):
        with self._patch_modpack_paths():
            mod_dir = modpack_mod.scaffold_new_mod("cool-hud", name="Cool HUD", with_ini=True)
            self.assertTrue((mod_dir / "mod.json").is_file())
            self.assertTrue((mod_dir / "cool_hud.cpp").is_file())
            self.assertTrue((mod_dir / "CoolHud.ini").is_file())

            reg = registry_mod.load_registry(self.repo)
            self.assertIn("cool-hud", reg)
            targets = registry_mod.build_targets(self.repo)
            self.assertIn("cool_hud", targets)

            modpack_mod.remove_mod("cool-hud")
            self.assertFalse(mod_dir.exists())
            self.assertNotIn("cool-hud", registry_mod.load_registry(self.repo))

    def test_add_dependency_mod_and_remove_mod(self):
        ext_src = Path(self.tmp.name) / "external_mod"
        self._put(ext_src, "FancyCar.asi", b"fancy-car-bin")
        self._put(ext_src, "debug.log", b"ignored-log")

        # Fake make_zip to avoid requiring zlib in minimal embedded Python environments.
        def fake_make_zip(src_root: Path, dest: Path):
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(json.dumps(modpack_mod.records(src_root), sort_keys=True).encode())

        with self._patch_modpack_paths(), \
             mock.patch.object(modpack_mod, "make_zip", side_effect=fake_make_zip):
            modpack_mod.add_dependency_mod(ext_src, mod_id="fancy-car", dest="scripts", author="Modder")
            reg = registry_mod.load_registry(self.repo)
            self.assertIn("fancy-car", reg)
            self.assertTrue((self.repo / ".modpack-cache/dependencies/scripts/FancyCar.asi").is_file())
            self.assertFalse((self.repo / ".modpack-cache/dependencies/scripts/debug.log").exists())

            # Adding duplicate file collides cleanly.
            with self.assertRaises(ValueError):
                modpack_mod.add_dependency_mod(ext_src, mod_id="fancy-car-2", dest="scripts")

            # Removing cleans up dependencies.json, lockfile, and cached file.
            modpack_mod.remove_mod("fancy-car")
            self.assertNotIn("fancy-car", registry_mod.load_registry(self.repo))
            self.assertFalse((self.repo / ".modpack-cache/dependencies/scripts/FancyCar.asi").exists())

    def test_sync_rejects_missing_stock_vorbis_hooked(self):
        # Simulate a game folder where vorbisFile.dll is already a third-party loader and vorbisHooked.dll is absent.
        self._put(self.game, "vorbisFile.dll", b"third-party-asi-loader")
        with self._patch_modpack_paths(), \
             mock.patch.object(modpack_mod, "_is_game_running", return_value=False):
            with self.assertRaisesRegex(ValueError, "Missing stock vorbisHooked.dll"):
                modpack_mod.sync_game(self.game, no_build=True)
            # Must fail before clobbering vorbisFile.dll.
            self.assertEqual((self.game / "vorbisFile.dll").read_bytes(), b"third-party-asi-loader")
            self.assertFalse((self.game / "vorbisHooked.dll").exists())

    def test_local_build_stages_full_launcher_and_keeps_player_state(self):
        self._put(self.repo, "build/release/build-info.json",
                  b'{"version":"0.1.0","buildId":"abc123-dirty","dirty":true}')
        self._put(self.repo, "modpack/PLAYER-README.md", b"welcome")
        for name in ("Play-Coop.cmd", "Launcher.ps1", "Updater.ps1", "Instance.ps1", "IsoInstaller.ps1", "Reset-Instance.cmd"):
            self._put(self.repo, "modpack/launcher/" + name, name.encode())
        self._put(self.repo, "unshield.zip", b"offline fixture")
        with self._patch_modpack_paths(), mock.patch.object(modpack_mod, "_run_build"), \
             mock.patch.object(modpack_mod, "unshield_archive", return_value=self.repo / "unshield.zip"):
            with self.assertRaisesRegex(ValueError, "Commit changes"):
                modpack_mod.assemble()
            pack = modpack_mod.assemble(local=True)
            self.assertEqual(pack, self.repo / "dist/local")
            self.assertTrue((pack / "Play-Coop.cmd").is_file())
            self.assertTrue((pack / "Launcher.ps1").is_file())
            self.assertTrue((pack / "IsoInstaller.ps1").is_file())
            self.assertEqual((pack / "unshield.zip").read_bytes(), b"offline fixture")
            self.assertTrue((pack / "payload/scripts/DepMod.asi").is_file())
            release = modpack_mod.assemble(allow_dirty=True, no_zip=True)
            self.assertEqual((pack / "manifest.json").read_bytes(), (release / "manifest.json").read_bytes())
            self.assertFalse(modpack_mod.read_json(pack / "launcher-config.json")["checkUpdates"])
            keep = ["instance/scripts/TestMod.ini", "local-mods/custom.asi", "launcher-config.json"]
            for path in keep:
                self._put(pack, path, b"user settings")
            self._put(pack, "payload/stale.asi", b"removed")
            self._put(self.repo, "build/release/bin/TestMod.asi", b"testmod-v2")
            modpack_mod.assemble(local=True)
            for path in keep:
                self.assertEqual((pack / path).read_bytes(), b"user settings")
            self.assertFalse((pack / "payload/stale.asi").exists())
            entries = {e["path"]: e for e in modpack_mod.read_json(pack / "manifest.json")["files"]}
            self.assertEqual(entries["scripts/TestMod.asi"]["sha256"], sha256_bytes(b"testmod-v2"))
            self.assertFalse(list(pack.parent.glob("*.zip")))

    def test_create_instance_handles_split_vorbis_base_game(self):
        base = Path(self.tmp.name) / "base_gta"
        out = Path(self.tmp.name) / "out_instance"
        for d in modpack_mod.BASE_ASSET_DIRS:
            (base / d).mkdir(parents=True, exist_ok=True)
        self._put(base, "gta_sa.exe", b"fake-gta")
        self._put(base, "stream.ini", b"stream")
        self._put(base, "eax.dll", b"eax")
        self._put(base, "ogg.dll", b"ogg")
        self._put(base, "vorbis.dll", b"vorbis")
        # Base folder already has a split loader + stock vorbisHooked.dll (the exact failure case!).
        self._put(base, "vorbisFile.dll", b"third-party-loader")
        self._put(base, "vorbisHooked.dll", b"orig-vorbis")

        with self._patch_modpack_paths(), \
             mock.patch.object(modpack_mod, "GAME_SHA256", sha256_bytes(b"fake-gta")), \
             mock.patch.object(modpack_mod, "_is_game_running", return_value=False):
            try:
                res = modpack_mod.create_instance(base, out, no_build=True)
                self.assertEqual(res["selectedMods"], ["core", "dep-mod", "test-mod"])
                self.assertEqual((out / "vorbisHooked.dll").read_bytes(), b"orig-vorbis")
                self.assertEqual((out / "vorbisFile.dll").read_bytes(), b"loader-v1")
                self.assertTrue((out / "instance.json").is_file())
                # Refreshing an existing junctioned instance is idempotent.
                res2 = modpack_mod.create_instance(base, out, no_build=True)
                self.assertEqual(res2["added"], [])
                # Refuses creating an instance inside the base GTA folder.
                with self.assertRaises(ValueError):
                    modpack_mod.create_instance(base, base / "nested", no_build=True)
            finally:
                # Detach junctions before TemporaryDirectory cleanup.
                for d in modpack_mod.BASE_ASSET_DIRS:
                    link = out / d
                    if link.exists() or link.is_symlink():
                        link.rmdir()


if __name__ == "__main__":
    unittest.main()
