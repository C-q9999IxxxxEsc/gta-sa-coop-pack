#requires -Version 5.1
[CmdletBinding()]
param(
    [string]$GamePath,
    [switch]$CheckOnly,
    [switch]$Uninstall
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

function Get-Sha([string]$Path) {
    $sha = [Security.Cryptography.SHA256]::Create()
    try {
        $stream = [IO.File]::OpenRead($Path)
        try {
            return [BitConverter]::ToString($sha.ComputeHash($stream)).Replace('-', '').ToLowerInvariant()
        } finally {
            $stream.Dispose()
        }
    } finally {
        $sha.Dispose()
    }
}

function Get-ChildPath([string]$Root, [string]$Relative) {
    if (!$Relative -or $Relative -match '[:\\]' -or $Relative.StartsWith('/')) {
        throw "Invalid manifest path: $Relative"
    }
    foreach ($part in $Relative.Split('/')) {
        if (!$part -or $part -in @('.', '..') -or $part.EndsWith('.') -or $part.EndsWith(' ')) {
            throw "Invalid manifest path: $Relative"
        }
    }
    $path = [IO.Path]::GetFullPath((Join-Path $Root $Relative))
    $prefix = [IO.Path]::GetFullPath($Root).TrimEnd('\') + '\'
    if (!$path.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase)) {
        throw "Path escapes the installation: $Relative"
    }
    # Do not let a junction/symlink redirect a backup or install outside its root.
    $node = $path
    while ($node -and $node.Length -ge $Root.Length) {
        if (Test-Path -LiteralPath $node) {
            if ((Get-Item -LiteralPath $node -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) {
                throw "Linked installation paths are not supported: $node"
            }
        }
        $node = Split-Path -Parent $node
    }
    return $path
}

function Write-Json([string]$Path, $Value) {
    $temporary = "$Path.tmp"
    $Value | ConvertTo-Json -Depth 12 | Set-Content -LiteralPath $temporary -Encoding UTF8
    Move-Item -LiteralPath $temporary -Destination $Path -Force
}

function Assert-GameClosed {
    if (Get-Process -Name gta_sa,coop-server -ErrorAction SilentlyContinue) {
        throw 'Close GTA San Andreas and the co-op server before changing the installation.'
    }
}

function Request-WriteAccess {
    $probe = Join-Path $script:GamePath ('.modpack-write-test-' + [guid]::NewGuid().ToString('N'))
    try {
        [IO.File]::WriteAllText($probe, '')
        Remove-Item -LiteralPath $probe
    } catch [UnauthorizedAccessException] {
        $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
        $principal = [Security.Principal.WindowsPrincipal]::new($identity)
        if ($principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
            throw 'The selected game directory is not writable even as administrator. Check its permissions.'
        }
        $arguments = '-NoProfile -STA -ExecutionPolicy Bypass -File "{0}" -GamePath "{1}"' -f $PSCommandPath, $script:GamePath
        if ($script:Uninstall) { $arguments += ' -Uninstall' }
        $elevated = Start-Process powershell.exe -Verb RunAs -ArgumentList $arguments -Wait -PassThru
        exit $elevated.ExitCode
    }
}

function Restore-Transaction($Receipt, [string]$Transaction, [bool]$KeepModified) {
    # Check every original backup before touching the installation.
    foreach ($entry in $Receipt.entries) {
        $null = Get-ChildPath $script:GamePath $entry.path
        if ($entry.existed) {
            $backup = Get-ChildPath $Transaction $entry.backup
            if (!(Test-Path -LiteralPath $backup -PathType Leaf) -or (Get-Sha $backup) -ne $entry.originalHash) {
                throw "Backup is missing or damaged: $($entry.path). Recovery directory: $Transaction"
            }
        }
    }
    $entries = @($Receipt.entries)
    [array]::Reverse($entries)
    foreach ($entry in $entries) {
        $target = Get-ChildPath $script:GamePath $entry.path
        if (Test-Path -LiteralPath $target -PathType Leaf) {
            if ($KeepModified -and (Get-Sha $target) -ne $entry.installedHash) {
                $saved = Get-ChildPath $Transaction ("modified/" + $entry.path)
                $null = New-Item -ItemType Directory -Force -Path (Split-Path -Parent $saved)
                Copy-Item -LiteralPath $target -Destination $saved
            }
        }
        if ($entry.existed) {
            Copy-Item -LiteralPath (Get-ChildPath $Transaction $entry.backup) -Destination $target -Force
        } elseif (Test-Path -LiteralPath $target -PathType Leaf) {
            Remove-Item -LiteralPath $target -Force
        }
    }
}

try {
    if ($CheckOnly -and $Uninstall) { throw 'Choose either -CheckOnly or -Uninstall.' }
    if (!$GamePath) {
        Add-Type -AssemblyName System.Windows.Forms
        $dialog = New-Object System.Windows.Forms.FolderBrowserDialog
        $dialog.Description = 'Select your GTA San Andreas folder (containing gta_sa.exe)'
        $dialog.ShowNewFolderButton = $false
        if ($dialog.ShowDialog() -ne [System.Windows.Forms.DialogResult]::OK) { exit 0 }
        $GamePath = $dialog.SelectedPath
    }
    $GamePath = (Resolve-Path -LiteralPath $GamePath).ProviderPath.TrimEnd('\')
    if (!(Test-Path -LiteralPath "$GamePath\gta_sa.exe" -PathType Leaf)) {
        throw 'Select the game directory containing gta_sa.exe.'
    }
    Assert-GameClosed
    $state = Get-ChildPath $GamePath '.gta-sa-coop-pack'
    $activeFile = Get-ChildPath $state 'active.json'
    if (Test-Path -LiteralPath $activeFile) {
        $active = Get-Content -LiteralPath $activeFile -Raw | ConvertFrom-Json
        $transaction = Get-ChildPath $state ("transactions/" + $active.transaction)
        $receiptPath = Get-ChildPath $transaction 'receipt.json'
        $receipt = Get-Content -LiteralPath $receiptPath -Raw | ConvertFrom-Json
        if ($receipt.gamePath -ne $GamePath) { throw 'The installation receipt belongs to a different game path.' }
        if ($Uninstall) {
            Request-WriteAccess
            Restore-Transaction $receipt $transaction $true
            $receipt.status = 'uninstalled'
            Write-Json $receiptPath $receipt
            Remove-Item -LiteralPath $activeFile
            Write-Host "Restored the original installation. Backups and any modified files: $transaction"
            exit 0
        }
        if ($receipt.status -ne 'installed') {
            throw 'An interrupted installation needs recovery. Run Uninstall.cmd with this same game folder.'
        }
        $manifestPath = Join-Path $PSScriptRoot 'manifest.json'
        if ((Get-Sha $manifestPath) -ne $receipt.manifestHash) {
            throw 'A different modpack release is installed. Uninstall it before installing this version.'
        }
        foreach ($entry in $receipt.entries) {
            if ($entry.path -in @('coop/coop.ini', 'modloader/modloader.ini')) { continue }
            $target = Get-ChildPath $GamePath $entry.path
            if (!(Test-Path -LiteralPath $target -PathType Leaf) -or (Get-Sha $target) -ne $entry.installedHash) {
                throw "Installed file changed: $($entry.path). Uninstall and reinstall to repair."
            }
        }
        Write-Host 'This exact modpack build is already installed. No files changed.'
        exit 0
    }
    if ($Uninstall) { throw 'No modpack installation receipt was found in that game folder.' }

    $manifestPath = Join-Path $PSScriptRoot 'manifest.json'
    $manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
    if ($manifest.schemaVersion -ne 1) { throw 'Unsupported package manifest version.' }
    if ((Get-Sha "$GamePath\gta_sa.exe") -ne $manifest.executableSha256) {
        throw 'Unsupported GTA executable. This release requires the audited GTA SA 1.0 US layout and checksum. See START-HERE.md. No game files were changed.'
    }
    if (!(Test-Path -LiteralPath "$GamePath\models\gta3.img" -PathType Leaf)) {
        throw 'Base game files are missing (models/gta3.img). Install GTA first.'
    }

    $payload = Join-Path $PSScriptRoot 'payload'
    $known = @{}
    $pluginPaths = @{}
    foreach ($entry in $manifest.files) {
        $source = Get-ChildPath $payload $entry.path
        $target = Get-ChildPath $GamePath $entry.path
        if ($known.ContainsKey($entry.path)) { throw "Duplicate manifest entry: $($entry.path)" }
        if ($entry.path -match '^(gta_sa\.exe|vorbisHooked\.dll|\.gta-sa-coop-pack)(/|$)|^(models|data|audio|anim|movies|text)/') {
            throw "Package attempts to replace base game/state files: $($entry.path)"
        }
        if (!(Test-Path -LiteralPath $source -PathType Leaf) -or
            (Get-Item -LiteralPath $source).Length -ne $entry.size -or (Get-Sha $source) -ne $entry.sha256) {
            throw "Package is incomplete or damaged: $($entry.path)"
        }
        if ((Test-Path -LiteralPath $target) -and !(Test-Path -LiteralPath $target -PathType Leaf)) {
            throw "A directory occupies an installation file path: $target"
        }
        $known[$entry.path] = $entry
        if ($entry.path.EndsWith('.asi', [StringComparison]::OrdinalIgnoreCase)) {
            $pluginPaths[[IO.Path]::GetFileName($entry.path)] = $entry.path
        }
    }

    # Redirected configuration can override what we put in Program Files.
    if ($env:LOCALAPPDATA -and $GamePath -match '^[A-Za-z]:\\') {
        $virtualRoot = Join-Path (Join-Path $env:LOCALAPPDATA 'VirtualStore') $GamePath.Substring(3)
        if (Test-Path -LiteralPath $virtualRoot) {
            $redirected = @(Get-ChildItem -LiteralPath $virtualRoot -Recurse -File | Where-Object {
                $relative = $_.FullName.Substring($virtualRoot.Length + 1).Replace('\', '/')
                $known.ContainsKey($relative) -or $_.Extension -in @('.asi', '.dll')
            })
            if ($redirected.Count) {
                throw "Existing VirtualStore settings/mods would override this installation: $virtualRoot. Back them up and migrate the game to a writable folder such as C:\Games\GTA San Andreas before installing."
            }
        }
    }
    # Detect known duplicate plugins, including the vendor ASI that must now be a DLL.
    $plugins = @(Get-ChildItem -LiteralPath $GamePath -File -Filter '*.asi')
    foreach ($folder in @('scripts', 'modloader')) {
        $path = Join-Path $GamePath $folder
        if (Test-Path -LiteralPath $path) { $plugins += @(Get-ChildItem -LiteralPath $path -File -Recurse -Filter '*.asi') }
    }
    foreach ($plugin in $plugins) {
        $relative = $plugin.FullName.Substring($GamePath.Length + 1).Replace('\', '/')
        if ($plugin.Name -eq 'ShoppingDatLimitAdjusterSA.asi' -or
            ($pluginPaths.ContainsKey($plugin.Name) -and $relative -ne $pluginPaths[$plugin.Name])) {
            throw "Conflicting duplicate plugin: $relative. Move it outside the game folder, then retry."
        }
    }

    $vorbis = Get-ChildPath $GamePath 'vorbisFile.dll'
    $hooked = Get-ChildPath $GamePath 'vorbisHooked.dll'
    if (!(Test-Path -LiteralPath $vorbis -PathType Leaf)) { throw 'Missing vorbisFile.dll.' }
    $vorbisHash = Get-Sha $vorbis
    $original = $manifest.originalVorbisSha256
    if ($vorbisHash -ne $original -and $vorbisHash -ne $known['vorbisFile.dll'].sha256) {
        throw 'A different ASI loader is already installed as vorbisFile.dll. Use a clean game copy for this pack.'
    }
    if (Test-Path -LiteralPath $hooked) {
        if ((Get-Sha $hooked) -ne $original) { throw 'vorbisHooked.dll is not the expected original audio library.' }
    } elseif ($vorbisHash -ne $original) {
        throw 'The ASI loader is present but its original vorbisHooked.dll is missing.'
    }

    $actions = [Collections.Generic.List[object]]::new()
    if (!(Test-Path -LiteralPath $hooked)) {
        $actions.Add([pscustomobject]@{ path = 'vorbisHooked.dll'; source = $vorbis; hash = $original })
    }
    foreach ($entry in $manifest.files) {
        $target = Get-ChildPath $GamePath $entry.path
        if ($entry.preserveExisting -and (Test-Path -LiteralPath $target)) { continue }
        $actions.Add([pscustomobject]@{ path = $entry.path; source = (Get-ChildPath $payload $entry.path); hash = $entry.sha256 })
    }
    if ($CheckOnly) {
        Write-Host "Preflight passed: $($manifest.name) $($manifest.version), build $($manifest.buildId). $($actions.Count) file operations. No files changed."
        exit 0
    }

    # Ask Windows for elevation only when this selected directory is not writable.
    Request-WriteAccess

    $id = [guid]::NewGuid().ToString('N')
    $transaction = Get-ChildPath $state ("transactions/" + $id)
    $null = New-Item -ItemType Directory -Force -Path (Join-Path $transaction 'backups')
    $receiptPath = Join-Path $transaction 'receipt.json'
    $entries = [Collections.Generic.List[object]]::new()
    foreach ($action in $actions) {
        $target = Get-ChildPath $GamePath $action.path
        $existed = Test-Path -LiteralPath $target -PathType Leaf
        $backup = 'backups/' + $entries.Count.ToString()
        $originalHash = $null
        if ($existed) {
            $originalHash = Get-Sha $target
            $backupPath = Get-ChildPath $transaction $backup
            Copy-Item -LiteralPath $target -Destination $backupPath
            if ((Get-Sha $backupPath) -ne $originalHash) { throw "Backup verification failed: $($action.path)" }
        }
        $entries.Add([pscustomobject]@{
            path = $action.path; existed = $existed; backup = $backup
            originalHash = $originalHash; installedHash = $action.hash
        })
    }
    $receipt = [pscustomobject]@{
        schemaVersion = 1; gamePath = $GamePath; version = $manifest.version
        manifestHash = (Get-Sha $manifestPath); status = 'installing'; entries = @($entries.ToArray())
    }
    Write-Json $receiptPath $receipt
    Write-Json $activeFile @{ transaction = $id }
    try {
        Assert-GameClosed
        foreach ($action in $actions) {
            $target = Get-ChildPath $GamePath $action.path
            $null = New-Item -ItemType Directory -Force -Path (Split-Path -Parent $target)
            Copy-Item -LiteralPath $action.source -Destination $target -Force
            if ((Get-Sha $target) -ne $action.hash) { throw "Installed checksum mismatch: $($action.path)" }
        }
        $receipt.status = 'installed'
        Write-Json $receiptPath $receipt
    } catch {
        $failure = $_
        Restore-Transaction $receipt $transaction $false
        $receipt.status = 'rolled-back'
        Write-Json $receiptPath $receipt
        Remove-Item -LiteralPath $activeFile
        throw "Installation failed and original files were restored: $failure"
    }
    Write-Host "Installed $($manifest.name) $($manifest.version) [$($manifest.buildId)]."
    Write-Host "Launch: $GamePath\Play-Modpack.cmd"
    Write-Host "Rollback receipt: $receiptPath"
} catch {
    [Console]::Error.WriteLine("ERROR: $($_.Exception.Message)")
    exit 1
}
