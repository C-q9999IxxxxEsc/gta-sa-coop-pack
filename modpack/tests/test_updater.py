"""Exercise the Windows launcher update flow with an offline release fixture."""
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
import zipfile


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
        manifest.update(version="1.10.0", files=[
            {"path": "new", "size": 3, "sha256": hashlib.sha256(b"new").hexdigest()}
        ])
        with zipfile.ZipFile(self.root / "fixture.zip", "w") as archive:
            archive.writestr("manifest.json", json.dumps(manifest))
            archive.writestr("payload/new", "new")
            for name in ("Instance.ps1", "Updater.ps1", "Launcher.ps1", "Play-Coop.cmd", "Reset-Instance.cmd",
                         "START-HERE.md", "dependencies.json", "dependencies.lock.json"):
                archive.writestr(name, "updated")
        with (self.root / "Updater.ps1").open("a") as script:
            script.write(r"""
function Assert-PackIdle {}
function Receive-PackZip($Release, $Destination, $ProgressState) {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'fixture.zip') -Destination $Destination
}
function Invoke-RestMethod {
    foreach ($v in '1.10.0','1.9.0','2.0.0','3.0.0') {
        $file = "GTA-SA-Coop-Pack-$v.zip"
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
        self.assertFalse((self.root / "payload/obsolete").exists())
        self.assertEqual((self.root / "instance/coop.ini").read_text(), "original")
        self.assertEqual((self.root / "local-mods/custom.asi").read_text(), "original")
        self.assertIn("Launcher.ps1", (self.root / "restart").read_text())
        cfg = json.loads((self.root / "launcher-config.json").read_text(encoding="utf-8-sig"))
        self.assertFalse(cfg["closeOnLaunch"])
        self.assertTrue(cfg["autoInstall"])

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
