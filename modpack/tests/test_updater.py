"""Exercise the Windows launcher update flow with an offline release fixture."""
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
import zipfile

from tools import modpack as builder


LAUNCHER = Path(__file__).resolve().parents[1] / "launcher"


class UpdaterTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="pack update ")
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        for name in ("Instance.ps1", "Updater.ps1", "Launcher.ps1"):
            shutil.copyfile(LAUNCHER / name, self.root / name)
        manifest = {"schemaVersion": 2, "name": "GTA SA Co-op Pack", "version": "1.0.0", "buildId": "test"}
        (self.root / "manifest.json").write_text(json.dumps(manifest))
        for path in ("instance/coop.ini", "local-mods/custom.asi", "payload/obsolete"):
            file = self.root / path
            file.parent.mkdir()
            file.write_text("original")
        manifest.update(version="1.10.0", baseVersion=builder.BASE_VERSION, files=[
            {"path": "new", "size": 3, "sha256": hashlib.sha256(b"new").hexdigest()}
        ])
        with zipfile.ZipFile(self.root / "fixture.zip", "w") as archive:
            archive.writestr("manifest.json", json.dumps(manifest))
            archive.writestr("payload/new", "new")
            for name in ("Instance.ps1", "Updater.ps1", "Launcher.ps1", "Play-Coop.cmd", "Reset-Instance.cmd",
                         "IsoInstaller.ps1", "unshield.zip", "START-HERE.md", "dependencies.json", "dependencies.lock.json"):
                archive.writestr(name, "updated")
        with (self.root / "Updater.ps1").open("a") as script:
            script.write(r"""
function Assert-PackIdle {}
function Receive-PackZip($Release, $Destination, $ProgressState) {
    $file = Join-Path $PSScriptRoot $Release.File
    if (!(Test-Path -LiteralPath $file)) { $file = Join-Path $PSScriptRoot 'fixture.zip' }
    Add-Content -LiteralPath (Join-Path $PSScriptRoot 'downloads') -Value $Release.File
    Copy-Item -LiteralPath $file -Destination $Destination
}
function Invoke-RestMethod {
    foreach ($v in '1.10.0','1.9.0','2.0.0','3.0.0') {
        $file = "GTA-SA-Coop-Update-$v.zip"
        $assets = @(@{name=$file})
        if ($v -ne '3.0.0') { $assets += @{name="$file.sha256"} }
        [pscustomobject]@{draft=$false; prerelease=($v -eq '2.0.0'); tag_name="pack-v$v"; assets=$assets}
    }
}
function Start-Process {
    if (Test-Path (Join-Path $PSScriptRoot 'fail')) { throw 'restart failure' }
    Set-Content -LiteralPath (Join-Path $PSScriptRoot 'restart') -Value $args
}
""")

    def run_script(self, source):
        harness = self.root / "harness.ps1"
        harness.write_text(source, encoding="ascii")
        result = subprocess.run(
            ["powershell.exe", "-NoProfile", "-STA", "-ExecutionPolicy", "Bypass", "-File", str(harness)],
            capture_output=True, text=True, timeout=20,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def run_gui(self, actions=""):
        gui = (LAUNCHER / "Launcher.ps1").read_text(encoding="utf-8-sig")
        self.run_script(gui.replace("[void]$form.ShowDialog()", """
            $form.Opacity = 0
            $form.Show()
            [Windows.Forms.Application]::DoEvents()
            """ + actions + """
            while ($form.Visible -and $updateTimer.Enabled) {
                [Windows.Forms.Application]::DoEvents()
                Start-Sleep -Milliseconds 20
            }
            if ($form.Visible) { throw $lblStatus.Text }
        """).replace("Show-ErrorBox $failure", "throw $failure")
            .replace("Show-ErrorBox $_.Exception.Message", "throw"))

    def test_current_release_does_not_offer_an_update(self):
        manifest_path = self.root / "manifest.json"
        manifest = json.loads(manifest_path.read_text())
        manifest["version"] = "1.10.0"
        manifest_path.write_text(json.dumps(manifest))
        self.run_gui("""
            while ($updateTimer.Enabled) { [Windows.Forms.Application]::DoEvents(); Start-Sleep -Milliseconds 20 }
            if ($script:availableRelease -or !$btnUpdate.Enabled) { throw 'Unexpected startup update' }
            $btnUpdate.PerformClick()
            while ($updateTimer.Enabled) { [Windows.Forms.Application]::DoEvents(); Start-Sleep -Milliseconds 20 }
            if ($lblStatus.Text -ne 'Your pack is up to date.') { throw $lblStatus.Text }
            $form.Close()
        """)
        self.assertFalse((self.root / "restart").exists())

    def test_manual_install(self):
        self.run_gui("""
            while ($updateTimer.Enabled) { [Windows.Forms.Application]::DoEvents(); Start-Sleep -Milliseconds 20 }
            if ($btnUpdate.Text -ne 'Update to v1.10.0') { throw $btnUpdate.Text }
            if (Test-Path "$PSScriptRoot\\restart") { throw 'Installed without consent' }
            $btnUpdate.PerformClick()
        """)
        self.assertTrue((self.root / "restart").exists())

    def test_background_check_and_install(self):
        (self.root / "launcher-config.json").write_text('{"autoInstall":true,"closeOnLaunch":false}')
        self.run_gui()
        self.assertEqual((self.root / "payload/new").read_text(), "new")
        self.assertEqual((self.root / "IsoInstaller.ps1").read_text(), "updated")
        self.assertEqual((self.root / "unshield.zip").read_text(), "updated")
        self.assertFalse((self.root / "payload/obsolete").exists())
        self.assertEqual((self.root / "instance/coop.ini").read_text(), "original")
        self.assertEqual((self.root / "local-mods/custom.asi").read_text(), "original")
        self.assertIn("Launcher.ps1", (self.root / "restart").read_text())
        cfg = json.loads((self.root / "launcher-config.json").read_text(encoding="utf-8-sig"))
        self.assertFalse(cfg["closeOnLaunch"])
        self.assertTrue(cfg["autoInstall"])

    def prepare_asset_update(self):
        out = self.root / "GTA-SA-Coop-Pack-1.10.0"
        with zipfile.ZipFile(self.root / "fixture.zip") as archive:
            archive.extractall(out)
        voices = Path("payload/coop/voices")
        (out / voices / "female").mkdir(parents=True)
        (out / voices / "female/INTRO.ogg").write_bytes(b"intro")
        (out / voices / "speech.pak").write_bytes(b"speech")
        for path in ("coop/skinpacks/gang/model.dff", "coop/packs/dance.ifp", "modloader/CJ CLOTHING/models/player.img"):
            asset = out / "payload" / path
            asset.parent.mkdir(parents=True)
            asset.write_bytes(b"asset")
        for folder in ("payload/coop", "payload/modloader"):
            shutil.copytree(out / folder, self.root / folder)
        (out / "payload/new").unlink()
        base_hashes = {e["path"]: e["sha256"] for e in builder.records(out / "payload")}
        builder.make_zip(out, self.root / f"GTA-SA-Coop-Pack-{builder.BASE_VERSION}.zip")
        # A file changed since the pinned installer must ship even when other assets match.
        (out / "payload/new").write_bytes(b"new")
        (out / "payload/coop/packs/dance.ifp").write_bytes(b"updated dance")
        manifest = builder.read_json(out / "manifest.json")
        manifest["files"] = builder.records(out / "payload")
        manifest["assetComponents"] = ["clothing"]
        manifest["components"] = [
            {"id": "core", "name": "Core", "required": True, "defaultEnabled": True},
            {"id": "clothing", "name": "Clothing", "required": False, "defaultEnabled": True},
        ]
        for entry in manifest["files"]:
            if entry["path"] in base_hashes:
                entry["asset"] = True
        builder.write_json(out / "manifest.json", manifest)
        (self.root / "launcher-config.json").write_text('{"autoInstall":true}')
        return builder.make_update_zip(out, manifest, base_hashes)

    def prepare_light_install(self):
        update = self.prepare_asset_update()
        shutil.rmtree(self.root / "payload")
        with zipfile.ZipFile(update) as archive:
            for name in archive.namelist():
                if name.startswith("payload/") or name == "manifest.json":
                    archive.extract(name, self.root)
        (self.root / "launcher-config.json").write_text('{"checkUpdates":false}')

    def test_light_install_can_add_assets_from_local_zip_or_folder(self):
        for source in (f"GTA-SA-Coop-Pack-{builder.BASE_VERSION}.zip", "GTA-SA-Coop-Pack-1.10.0"):
            with self.subTest(source=source):
                if not (self.root / "GTA-SA-Coop-Pack-1.10.0").exists():
                    self.prepare_light_install()
                else:
                    (self.root / "payload/coop/voices/speech.pak").unlink()
                self.run_gui(r"""
                    if (!$btnAssetZip.Visible -or $list.Items.Count -ne 1 -or $updateTimer.Enabled) { throw 'Expected light install' }
                    & $startUpdate $false -Setup -Source (Join-Path $PSScriptRoot 'SOURCE')
                    while ($updateTimer.Enabled) { [Windows.Forms.Application]::DoEvents(); Start-Sleep -Milliseconds 20 }
                    if ($btnAssetZip.Visible -or $list.Items.Count -ne 2) { throw $lblStatus.Text }
                    $form.Close()
                """.replace("SOURCE", source))
                self.assertEqual((self.root / "payload/coop/voices/speech.pak").read_bytes(), b"speech")
                self.assertEqual((self.root / "payload/coop/packs/dance.ifp").read_bytes(), b"updated dance")
                self.assertFalse((self.root / "downloads").exists())

    def test_light_install_download_is_opt_in(self):
        self.prepare_light_install()
        self.run_gui(r"""
            if (Test-Path "$PSScriptRoot\downloads") { throw 'Unexpected automatic download' }
            $btnAssetDownload.PerformClick()
            while ($updateTimer.Enabled) { [Windows.Forms.Application]::DoEvents(); Start-Sleep -Milliseconds 20 }
            if ($btnAssetDownload.Visible) { throw $lblStatus.Text }
            $form.Close()
        """)
        self.assertEqual((self.root / "downloads").read_text().splitlines(), [f"GTA-SA-Coop-Pack-{builder.BASE_VERSION}.zip"])

    def test_light_install_stays_light_on_update(self):
        self.prepare_light_install()
        manifest = builder.read_json(self.root / "manifest.json")
        builder.write_json(self.root / "manifest.json", dict(manifest, version="1.0.0"))
        (self.root / "launcher-config.json").write_text('{"autoInstall":true}')
        self.run_gui()
        self.assertEqual((self.root / "downloads").read_text().splitlines(), ["GTA-SA-Coop-Update-1.10.0.zip"])
        self.assertFalse((self.root / "payload/coop/voices").exists())

    def test_update_reuses_matching_assets(self):
        update = self.prepare_asset_update()
        with zipfile.ZipFile(update) as archive:
            self.assertCountEqual([name for name in archive.namelist() if name.startswith("payload/")],
                                  ["payload/new", "payload/coop/packs/dance.ifp"])
        self.run_gui()
        self.assertEqual((self.root / "downloads").read_text().splitlines(), [update.name])
        self.assertEqual((self.root / "payload/coop/voices/female/INTRO.ogg").read_bytes(), b"intro")
        self.assertEqual((self.root / "payload/modloader/CJ CLOTHING/models/player.img").read_bytes(), b"asset")
        self.assertEqual((self.root / "payload/coop/packs/dance.ifp").read_bytes(), b"updated dance")
        self.assertEqual((self.root / "payload/new").read_bytes(), b"new")

    def test_missing_and_damaged_files_use_one_pinned_base(self):
        update = self.prepare_asset_update()
        skin = self.root / "payload/coop/skinpacks/gang/model.dff"
        skin.unlink()
        speech = self.root / "payload/coop/voices/speech.pak"
        speech.write_bytes(b"broken")
        self.run_gui()
        self.assertEqual((self.root / "downloads").read_text().splitlines(),
                         [update.name, f"GTA-SA-Coop-Pack-{builder.BASE_VERSION}.zip"])
        self.assertEqual(skin.read_bytes(), b"asset")
        self.assertEqual(speech.read_bytes(), b"speech")

    def test_bad_repair_does_not_replace_installed_pack(self):
        self.prepare_asset_update()
        (self.root / "payload/coop/voices/speech.pak").unlink()
        with zipfile.ZipFile(self.root / f"GTA-SA-Coop-Pack-{builder.BASE_VERSION}.zip", "w") as archive:
            archive.writestr("payload/coop/voices/speech.pak", b"wrong")
        self.run_script(r"""
            $ErrorActionPreference = 'Stop'
            . "$PSScriptRoot\Updater.ps1"
            $release = Invoke-PackUpdate $PSScriptRoot '1.0.0' $null @{} ''
            try {
                Invoke-PackUpdate $PSScriptRoot '1.0.0' $release @{} ''
                throw 'Expected failure'
            } catch { if ($_.Exception.Message -notlike 'Invalid payload file:*') { throw } }
        """)
        self.assertEqual((self.root / "payload/obsolete").read_text(), "original")
        self.assertFalse((self.root / "restart").exists())
        self.assertFalse(list(self.root.glob(".update*")))

    def test_failed_restart_restores_previous_pack(self):
        (self.root / "fail").touch()
        self.run_script("""
            $ErrorActionPreference = 'Stop'
            . "$PSScriptRoot\\Updater.ps1"
            $release = Invoke-PackUpdate $PSScriptRoot '1.0.0' $null @{} ''
            try {
                Invoke-PackUpdate $PSScriptRoot '1.0.0' $release @{} ''
                throw 'Expected failure'
            } catch { if ($_.Exception.Message -ne 'restart failure') { throw } }
        """)
        self.assertEqual((self.root / "payload/obsolete").read_text(), "original")
        self.assertFalse((self.root / "payload/new").exists())
        self.assertEqual((self.root / "Launcher.ps1").read_bytes(), (LAUNCHER / "Launcher.ps1").read_bytes())
        self.assertFalse(list(self.root.glob(".update*")))
