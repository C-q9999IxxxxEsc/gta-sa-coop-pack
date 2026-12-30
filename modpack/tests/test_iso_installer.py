"""Offline installer checks. No DVD, game files, or network required."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


SCRIPT = Path(__file__).resolve().parents[1] / 'launcher' / 'IsoInstaller.ps1'


@unittest.skipUnless(shutil.which('powershell.exe'), 'Windows PowerShell required')
class IsoInstallerTests(unittest.TestCase):
    def run_script(self, body):
        with tempfile.TemporaryDirectory(prefix='disc test ') as folder:
            shutil.copyfile(SCRIPT, Path(folder) / SCRIPT.name)
            result = subprocess.run([
                'powershell.exe', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-Command',
                "$ErrorActionPreference='Stop'; Set-StrictMode -Version Latest; . ./IsoInstaller.ps1; " + body,
            ], cwd=folder, capture_output=True, text=True, timeout=20)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_extent_bounds_and_cancel(self):
        self.run_script(r'''
            $source = [IO.MemoryStream]::new([byte[]]::new(258 * 2048 + 4))
            $source.Position = 258 * 2048
            $source.WriteByte(47)
            $state = @{ Cancel=$false }
            Copy-DiscExtent $source 1 4 "$pwd/out" ([byte[]]::new(3)) $state
            if ([IO.File]::ReadAllBytes("$pwd/out")[0] -ne 47 -or (Get-Item out).Length -ne 4) { throw 'Wrong sector' }
            try { Copy-DiscExtent $source 1 5 "$pwd/short" ([byte[]]::new(4)) $state; throw 'Accepted short image' }
            catch { if ($_ -notmatch 'Unexpected end') { throw } }
            $state.Cancel = $true
            try { Copy-DiscExtent $source 1 4 "$pwd/cancel" ([byte[]]::new(4)) $state; throw 'Ignored cancellation' }
            catch { if ($_ -notmatch 'Installation cancelled') { throw } }
            if ((Get-Item cancel).Length -ne 0) { throw 'Copied after cancellation' }
        ''')

    def test_bad_image_existing_base_and_untrusted_tool(self):
        self.run_script(r'''
            Set-Content -Path bad.iso -Value 'not a DVD'
            try { Get-DiscLicense "$pwd/bad.iso"; throw 'Accepted bad image' }
            catch { if ($_ -notmatch 'Unsupported DVD') { throw } }
            $null = mkdir existing
            Set-Content existing/keep 'original'
            try { Install-DiscFiles bad.iso missing "$pwd/existing" @{}; throw 'Reused destination' }
            catch { if ($_ -notmatch 'Choose a new folder') { throw } }
            if ((Get-Content existing/keep) -ne 'original') { throw 'Overwrote base' }
            Set-Content unshield.zip 'not the pinned utility'
            try { Install-DiscFiles bad.iso missing "$pwd/new" @{}; throw 'Accepted tool' }
            catch { if ($_ -notmatch 'Invalid unshield package|8 GiB free') { throw } }
            if ((Test-Path new) -or (Get-ChildItem -Force .sa-install-*)) { throw 'Left partial install' }
        ''')
