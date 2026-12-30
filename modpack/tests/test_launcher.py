#!/usr/bin/env python3
"""End-to-end verification tests for GTA SA Co-op Pack Launcher (Instance.ps1 + Launcher.ps1)."""
from __future__ import annotations

import ctypes
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from tools.gameplay_tests import native

LAUNCHER_DIR = Path(__file__).resolve().parent.parent / "launcher"
INSTANCE_PS1 = LAUNCHER_DIR / "Instance.ps1"
LAUNCHER_PS1 = LAUNCHER_DIR / "Launcher.ps1"
FILE_ATTRIBUTE_REPARSE_POINT = 0x0400


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def is_reparse_point(path: Path) -> bool:
    attrs = ctypes.windll.kernel32.GetFileAttributesW(str(path))
    return attrs != -1 and bool(attrs & FILE_ATTRIBUTE_REPARSE_POINT)


def snapshot_tree(root: Path) -> dict[str, str]:
    result: dict[str, str] = {}
    for p in sorted(root.rglob("*")):
        if p.is_file():
            result[p.relative_to(root).as_posix()] = sha256_file(p)
    return result


def write_bytes(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


def run_instance(*args: str) -> subprocess.CompletedProcess[str]:
    cmd = [
        "powershell.exe",
        "-NoProfile",
        "-ExecutionPolicy",
        "Bypass",
        "-File",
        str(INSTANCE_PS1),
        "-NonInteractive",
        *args,
    ]
    return subprocess.run(cmd, capture_output=True, text=True, check=False)


@unittest.skipUnless(os.name == "nt" and native.build.CXX.exists(), "requires Windows and llvm-mingw")
class LoaderPathTest(unittest.TestCase):
    def test_game_and_asi_use_the_same_safe_directory(self):
        exe = native.compile_cached("loader_paths", [native.TESTS / "loader_paths.cpp"], [])
        loader = native.compile_cached("loader", [native.ROOT / "src/loader/app/entry/main.cpp"], [], dll=True)
        plugin = native.compile_cached("test_hot_mod", [native.TESTS / "test_hot_mod.cpp"],
                                       [native.ROOT / "modpack/hot-reload"], dll=True)
        with tempfile.TemporaryDirectory() as tmp:
            for length in (104, 105, 123):
                with self.subTest(length=length):
                    padding = length - len(tmp.encode("mbcs")) - 1
                    if padding < 1:
                        self.skipTest("temporary directory already exceeds the test path length")
                    game = Path(tmp) / ("x" * padding)
                    game.mkdir()
                    if length > 104:
                        alias = ctypes.create_unicode_buffer(260)
                        n = ctypes.windll.kernel32.GetShortPathNameW(str(game), alias, len(alias))
                        if not n or n >= len(alias) or len(alias.value.encode("mbcs")) > 104:
                            self.skipTest("no usable Windows short name on this volume")
                    shutil.copyfile(exe, game / "game.exe")
                    shutil.copyfile(loader, game / "loader.dll")
                    shutil.copyfile(plugin, game / "fixture.asi")
                    subprocess.run([game / "game.exe"], cwd=game, check=True, timeout=15)


class LauncherTest(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = Path(tempfile.mkdtemp(prefix="sa-coop-launcher-"))
        self.base_game = self.tmp / "dirty-gta-sa"
        self.pack_dir = self.tmp / "pack-0.3.0"
        self.instance_dir = self.tmp / "instance"
        self.local_mods = self.tmp / "local-mods"

        # Base game binaries
        self.exe_bytes = b"GTA_SA_1.0_US_MOCK_BINARY"
        self.stock_vorbis_bytes = b"STOCK_ORIGINAL_VORBISFILE_DLL"
        write_bytes(self.base_game / "gta_sa.exe", self.exe_bytes)
        write_bytes(self.base_game / "eax.dll", b"EAX_DLL")
        write_bytes(self.base_game / "ogg.dll", b"OGG_DLL")
        write_bytes(self.base_game / "vorbis.dll", b"VORBIS_DLL")

        # Base asset directories
        for d in ("anim", "audio", "data", "models", "movies", "text"):
            write_bytes(self.base_game / d / f"{d}_sentinel.bin", f"BASE_{d}".encode())
        write_bytes(self.base_game / "models" / "gta3.img", b"BASE_GTA3_IMG")

        # Make base_game UNCLEAN:
        write_bytes(self.base_game / "vorbisFile.dll", b"OTHER_SILENT_ASI_LOADER")
        write_bytes(self.base_game / "vorbisHooked.dll", self.stock_vorbis_bytes)
        write_bytes(self.base_game / "scripts" / "Pigeons.asi", b"OLD_STALE_PIGEONS_ASI")
        write_bytes(self.base_game / "scripts" / "OldTrash.asi", b"OLD_TRASH_ASI")
        write_bytes(self.base_game / "scripts" / "hotreload" / "Pigeons.asi", b"DEV_HOTRELOAD_PIGEONS")
        write_bytes(self.base_game / "CLEO.asi", b"OLD_CLEO_ASI")
        write_bytes(self.base_game / "dinput8.dll", b"ULTIMATE_ASI_LOADER")
        write_bytes(self.base_game / "modloader" / "BadCarMod" / "infernus.dff", b"BAD_CAR_MOD")

        # Build mock v0.3.0 pack payload + manifest
        payload = self.pack_dir / "payload"
        pack_files = [
            ("vorbisFile.dll", b"PACK_VORBIS_LOADER", "core", False),
            ("coop.asi", b"PACK_COOP_ASI_030", "core", False),
            ("coop/coop.ini", b"[game]\nborderless=1\n", "core", True),
            ("Play-Modpack.cmd", b"@echo off\nstart \"\" \"gta_sa.exe\"\n", "core", False),
            ("SilentPatchSA.asi", b"PACK_SILENTPATCH", "silentpatch", False),
            ("scripts/Pigeons.asi", b"PACK_PIGEONS_030", "pigeons", False),
            ("scripts/Pigeons.ini", b"[pigeons]\nflock=12\n", "pigeons", True),
        ]
        manifest_entries = []
        for rel, data, comp, preserve in pack_files:
            write_bytes(payload / rel, data)
            manifest_entries.append(
                {
                    "path": rel,
                    "sha256": sha256_bytes(data),
                    "size": len(data),
                    "component": comp,
                    "preserveExisting": preserve,
                }
            )

        manifest = {
            "schemaVersion": 2,
            "name": "GTA SA Co-op Pack",
            "version": "0.3.0-poc",
            "buildId": "launcher-test",
            "executableSha256": sha256_bytes(self.exe_bytes),
            "originalVorbisSha256": sha256_bytes(self.stock_vorbis_bytes),
            "components": [
                {"id": "core", "name": "SA:COOP Core", "required": True, "defaultEnabled": True, "dependsOn": []},
                {"id": "silentpatch", "name": "SilentPatch SA", "required": False, "defaultEnabled": True, "dependsOn": []},
                {"id": "pigeons", "name": "Pigeon Flock", "required": False, "defaultEnabled": True, "dependsOn": []},
            ],
            "files": manifest_entries,
        }
        (self.pack_dir / "manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")

        # Private third-party mods in local-mods/
        write_bytes(self.local_mods / "scripts" / "MyPrivateMod.asi", b"PRIVATE_ASI_MOD")
        write_bytes(self.local_mods / "modloader" / "MyCarPack" / "elegy.dff", b"PRIVATE_ELEGY_MODEL")

    def tearDown(self) -> None:
        if (self.instance_dir / "instance.json").is_file():
            run_instance("-InstanceDir", str(self.instance_dir), "-Reset")
        shutil.rmtree(self.tmp, ignore_errors=True)

    def test_powershell_scripts_parse_cleanly(self) -> None:
        for ps1 in (INSTANCE_PS1, LAUNCHER_PS1):
            raw = ps1.read_bytes().removeprefix(b"\xef\xbb\xbf")
            self.assertTrue(all(b < 128 for b in raw), f"Non-ASCII byte found in {ps1.name}")
            check = (
                "$errs = $null; "
                f"[void][System.Management.Automation.Language.Parser]::ParseFile('{ps1}', [ref]$null, [ref]$errs); "
                "if ($errs -and $errs.Count -gt 0) { $errs | ForEach-Object { [Console]::Error.WriteLine($_.Message) }; exit 1 }"
            )
            res = subprocess.run(
                ["powershell.exe", "-NoProfile", "-Command", check],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res.returncode, 0, msg=f"Syntax errors in {ps1.name}:\n{res.stderr}")

    def test_launcher_gui_initializes_and_loads_pack(self) -> None:
        harness_code = (
            LAUNCHER_PS1.read_text(encoding="utf-8-sig")
            .replace(
                "[void]$form.ShowDialog()",
                "$btnCoreOnly.PerformClick(); $btnAll.PerformClick(); $btnDefaults.PerformClick(); "
                "Write-Host ('LAUNCHER_OK|' + $script:activePackDir + '|' + $list.Items.Count + '|' + $script:baseGameValid)",
            )
            .replace(
                "Show-ErrorBox $_.Exception.Message",
                "[Console]::Error.WriteLine($_.Exception.Message + ' @ L' + $_.InvocationInfo.ScriptLineNumber)",
            )
        )
        harness = self.tmp / "launcher_harness.ps1"
        harness.write_text(harness_code, encoding="ascii")
        shutil.copyfile(INSTANCE_PS1, self.tmp / "Instance.ps1")

        res = subprocess.run(
            [
                "powershell.exe",
                "-NoProfile",
                "-STA",
                "-ExecutionPolicy",
                "Bypass",
                "-File",
                str(harness),
                "-PackDir",
                str(self.pack_dir),
                "-BaseGame",
                str(self.base_game),
                "-InstanceDir",
                str(self.instance_dir),
                "-LocalModsDir",
                str(self.local_mods),
            ],
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(res.returncode, 0, msg=f"STDOUT:\n{res.stdout}\nSTDERR:\n{res.stderr}")
        self.assertIn(f"LAUNCHER_OK|{self.pack_dir}|3|True", res.stdout)

    def test_light_instance_rebuilds_after_optional_assets_are_added(self):
        manifest_path = self.pack_dir / "manifest.json"
        manifest = json.loads(manifest_path.read_text())
        manifest["assetComponents"] = []
        voice = "coop/voices/speech.pak"
        manifest["files"].append({"path": voice, "asset": True, "component": "core", "size": 6,
                                  "sha256": sha256_bytes(b"speech")})
        manifest_path.write_text(json.dumps(manifest))
        args = ("-BaseGame", str(self.base_game), "-PackDir", str(self.pack_dir), "-InstanceDir", str(self.instance_dir))
        first = run_instance(*args)
        self.assertEqual(first.returncode, 0, first.stderr)
        self.assertFalse((self.instance_dir / voice).exists())
        self.assertTrue((self.instance_dir / "coop.asi").is_file())
        write_bytes(self.pack_dir / "payload" / voice, b"speech")
        second = run_instance(*args)
        self.assertEqual(second.returncode, 0, second.stderr)
        self.assertEqual((self.instance_dir / voice).read_bytes(), b"speech")

    def test_failed_overlay_allows_retry_and_preserves_previous_instance(self):
        args = ("-BaseGame", str(self.base_game), "-PackDir", str(self.pack_dir),
                "-InstanceDir", str(self.instance_dir), "-LocalModsDir", str(self.local_mods))
        invalid = self.local_mods / "gta_sa.exe"
        invalid.write_bytes(b"forbidden")
        self.assertIn("cannot override", run_instance(*args).stderr)
        self.assertFalse(self.instance_dir.exists())
        invalid.unlink()
        result = run_instance(*args)
        self.assertEqual(result.returncode, 0, result.stderr)
        config = self.instance_dir / "coop/coop.ini"
        config.write_bytes(b"edited")
        invalid.write_bytes(b"forbidden")
        self.assertIn("cannot override", run_instance(*args).stderr)
        self.assertEqual(config.read_bytes(), b"edited")
        self.assertTrue((self.instance_dir / "instance.json").is_file())
        self.assertFalse(list(self.tmp.glob("instance.build-*")))

    def test_dirty_base_isolation_local_overlay_cache_and_safe_reset(self) -> None:
        base_before = snapshot_tree(self.base_game)
        local_before = snapshot_tree(self.local_mods)

        res = run_instance(
            "-BaseGame", str(self.base_game),
            "-PackDir", str(self.pack_dir),
            "-InstanceDir", str(self.instance_dir),
            "-LocalModsDir", str(self.local_mods),
        )
        self.assertEqual(res.returncode, 0, msg=f"STDOUT:\n{res.stdout}\nSTDERR:\n{res.stderr}")
        self.assertEqual(snapshot_tree(self.base_game), base_before)
        self.assertEqual(snapshot_tree(self.local_mods), local_before)

        for d in ("anim", "audio", "data", "models", "movies", "text"):
            link = self.instance_dir / d
            self.assertTrue(link.is_dir() and is_reparse_point(link), f"Expected junction: {d}")

        self.assertEqual((self.instance_dir / "scripts" / "MyPrivateMod.asi").read_bytes(), b"PRIVATE_ASI_MOD")
        car_link = self.instance_dir / "modloader" / "MyCarPack"
        self.assertTrue(car_link.is_dir() and is_reparse_point(car_link))
        self.assertEqual((car_link / "elegy.dff").read_bytes(), b"PRIVATE_ELEGY_MODEL")

        for leaked in (
            "scripts/OldTrash.asi",
            "scripts/hotreload/Pigeons.asi",
            "CLEO.asi",
            "dinput8.dll",
            "modloader/BadCarMod/infernus.dff",
        ):
            self.assertFalse((self.instance_dir / leaked).exists(), f"Dirty file leaked: {leaked}")

        # Fast-launch cache hit
        res_cached = run_instance(
            "-PackDir", str(self.pack_dir),
            "-InstanceDir", str(self.instance_dir),
            "-LocalModsDir", str(self.local_mods),
        )
        self.assertEqual(res_cached.returncode, 0, msg=res_cached.stderr)
        self.assertIn("fast launch", res_cached.stdout.lower())

        # Edit coop.ini + disable pigeons & local-mods -> cleanly removed, coop.ini preserved
        custom_coop_ini = b"[game]\nborderless=1\nnickname=PlayerOne\n"
        (self.instance_dir / "coop" / "coop.ini").write_bytes(custom_coop_ini)
        # what the game and its server wrote: the partners' profiles must survive an update (they were lost: the
        # partners came back with the host's CJ, money and clothes)
        user_data = {
            "coop/server-data/profiles/6AC12249/partner.bin": b"PARTNER_PROFILE",
            "coop/server-data/zerotier/identity.secret": b"SERVER_ZT_ID",
            "coop/skins/MySkin.dff": b"OWN_SKIN",
            "coop/zerotier/identity.secret": b"CLIENT_ZT_ID",
        }
        for rel, data in user_data.items():
            write_bytes(self.instance_dir / rel, data)
        write_bytes(self.instance_dir / "coop" / "coop.log", b"OLD_LOG")

        res2 = run_instance(
            "-PackDir", str(self.pack_dir),
            "-InstanceDir", str(self.instance_dir),
            "-DisableMods", "pigeons",
            "-DisableLocalMods",
        )
        self.assertEqual(res2.returncode, 0, msg=f"STDOUT:\n{res2.stdout}\nSTDERR:\n{res2.stderr}")
        self.assertFalse((self.instance_dir / "scripts" / "Pigeons.asi").exists())
        self.assertFalse((self.instance_dir / "scripts" / "Pigeons.ini").exists())
        self.assertFalse((self.instance_dir / "scripts" / "MyPrivateMod.asi").exists())
        self.assertFalse((self.instance_dir / "modloader" / "MyCarPack").exists())
        self.assertEqual((self.instance_dir / "coop" / "coop.ini").read_bytes(), custom_coop_ini)
        for rel, data in user_data.items():
            self.assertEqual((self.instance_dir / rel).read_bytes(), data, f"User data lost on rebuild: {rel}")
        self.assertFalse((self.instance_dir / "coop" / "coop.log").exists())
        self.assertEqual([p.name for p in self.tmp.iterdir() if ".build-" in p.name], [])
        self.assertEqual(snapshot_tree(self.base_game), base_before)
        self.assertEqual(snapshot_tree(self.local_mods), local_before)

        # Re-enable local-mods then Reset -> base_game & local_mods survive completely untouched
        res3 = run_instance(
            "-PackDir", str(self.pack_dir),
            "-InstanceDir", str(self.instance_dir),
            "-LocalModsDir", str(self.local_mods),
        )
        self.assertEqual(res3.returncode, 0, msg=res3.stderr)
        self.assertTrue((self.instance_dir / "modloader" / "MyCarPack").is_dir())

        res_reset = run_instance("-InstanceDir", str(self.instance_dir), "-Reset")
        self.assertEqual(res_reset.returncode, 0, msg=f"STDOUT:\n{res_reset.stdout}\nSTDERR:\n{res_reset.stderr}")
        self.assertFalse(self.instance_dir.exists())
        self.assertEqual(snapshot_tree(self.base_game), base_before)
        self.assertEqual(snapshot_tree(self.local_mods), local_before)

    def test_rejects_overlapping_paths_and_forbidden_local_override(self) -> None:
        res = run_instance(
            "-BaseGame", str(self.base_game),
            "-PackDir", str(self.pack_dir),
            "-InstanceDir", str(self.base_game / "nested-instance"),
        )
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("cannot be the same as or nested", res.stderr)

        bad_local = self.tmp / "bad-local-mods"
        write_bytes(bad_local / "models" / "hack.img", b"NOPE")
        res2 = run_instance(
            "-BaseGame", str(self.base_game),
            "-PackDir", str(self.pack_dir),
            "-InstanceDir", str(self.instance_dir),
            "-LocalModsDir", str(bad_local),
        )
        self.assertNotEqual(res2.returncode, 0)
        self.assertIn("cannot override base game/instance entry", res2.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
