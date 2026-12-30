#requires -Version 5.1
<#
.SYNOPSIS
    Clean game-instance engine for GTA SA Co-op Pack Launcher.

.DESCRIPTION
    Prepares and manages an isolated, clean GTA San Andreas game instance that:
      - Links base game asset folders (anim, audio, data, models, movies, text) via
        NTFS Directory Junctions (0 extra disk space, no admin required, works across drives).
      - Hardlinks (or copies if cross-drive/protected) only the vanilla root binaries
        (gta_sa.exe, eax.dll, ogg.dll, vorbis.dll) and extracts the stock vorbisFile.dll
        as vorbisHooked.dll (even if the base folder already has Silent's ASI Loader).
      - Installs ONLY the selected modpack files into the instance, leaving the original
        GTA folder 100% untouched and isolating away any leftover/unclean mods.
      - Optionally overlays private/unpublishable third-party mods from local-mods/
        (junctioning modloader/<Subfolder> for 0 extra disk space, hardlinking/copying files).
      - Uses a build fingerprint to skip unnecessary rebuilds for near-instant relaunches.
      - Safely unlinks all junctions before wiping/resetting so base game and local-mods
        files can never be modified or deleted.
#>
[CmdletBinding()]
param(
    [string]$BaseGame,
    [string]$PackDir,
    [string]$InstanceDir,
    [string]$LocalModsDir,
    [switch]$DisableLocalMods,
    [string[]]$Mods,
    [string[]]$EnableMods,
    [string[]]$DisableMods,
    [switch]$AllMods,
    [switch]$ForceRebuild,
    [switch]$Launch,
    [switch]$Reset,
    [switch]$NonInteractive
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$BASE_DIRS = @('anim', 'audio', 'data', 'models', 'movies', 'text')
$REQUIRED_BASE_DIRS = @('models')
$BASE_ROOT_FILES = @('gta_sa.exe', 'eax.dll', 'ogg.dll', 'vorbis.dll', 'stream.ini')
# What the game and its server write inside the instance and nothing in the pack makes again: the partners' money,
# clothes and skills on the host's server (server-data\profiles), the player's own skins, the network identities. A
# rebuild for a new version or another choice of mods carries them over; Reset still removes them.
$USER_DATA_DIRS = @('coop/server-data', 'coop/skins', 'coop/zerotier')
$FORBIDDEN_LOCAL_TOP = @('anim', 'audio', 'data', 'models', 'movies', 'text', 'gta_sa.exe', 'vorbishooked.dll', 'instance.json')

function Get-Sha256([string]$Path) {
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

function Get-StringSha256([string]$Text) {
    $sha = [Security.Cryptography.SHA256]::Create()
    try {
        $bytes = [Text.Encoding]::UTF8.GetBytes($Text)
        return [BitConverter]::ToString($sha.ComputeHash($bytes)).Replace('-', '').ToLowerInvariant()
    } finally {
        $sha.Dispose()
    }
}

function Move-UserData([string]$From, [string]$To) {
    <# Moves the user data folders of the previous instance into the new one. Returns the ones it could not move. #>
    $failed = [Collections.Generic.List[string]]::new()
    foreach ($rel in $USER_DATA_DIRS) {
        $src = Get-SafeChildPath $From $rel
        if (!(Test-Path -LiteralPath $src -PathType Container)) { continue }
        $dst = Get-SafeChildPath $To $rel
        try {
            if (!(Test-Path -LiteralPath $dst)) {
                $parent = Split-Path -Parent $dst
                if (!(Test-Path -LiteralPath $parent)) { $null = New-Item -ItemType Directory -Force -Path $parent }
                [IO.Directory]::Move($src, $dst)
            } else {
                # the new build has the folder already: what it lacks comes from the old one, nothing is overwritten
                foreach ($child in [IO.Directory]::GetFileSystemEntries($src)) {
                    $target = Join-Path $dst (Split-Path -Leaf $child)
                    if (Test-Path -LiteralPath $target) { continue }
                    if ([IO.Directory]::Exists($child)) { [IO.Directory]::Move($child, $target) } else { [IO.File]::Move($child, $target) }
                }
            }
        } catch {
            $failed.Add($rel)
        }
    }
    return ,$failed
}

function Get-SafeChildPath([string]$Root, [string]$Relative) {
    if (!$Relative -or $Relative -match '[:\\]' -or $Relative.StartsWith('/')) {
        throw "Invalid relative path: $Relative"
    }
    foreach ($part in $Relative.Split('/')) {
        if (!$part -or $part -in @('.', '..') -or $part.EndsWith('.') -or $part.EndsWith(' ')) {
            throw "Invalid relative path: $Relative"
        }
    }
    $full = [IO.Path]::GetFullPath((Join-Path $Root $Relative))
    $prefix = [IO.Path]::GetFullPath($Root).TrimEnd('\') + '\'
    if (!$full.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase)) {
        throw "Path escapes root: $Relative"
    }
    return $full
}

function Split-IdList([string[]]$Values) {
    $result = [Collections.Generic.List[string]]::new()
    if (!$Values) { return @() }
    foreach ($item in $Values) {
        if (!$item) { continue }
        foreach ($part in $item.Split(',')) {
            $trimmed = $part.Trim()
            if ($trimmed) { $result.Add($trimmed) }
        }
    }
    return @($result.ToArray())
}

function Assert-GameClosed {
    $running = @(Get-Process -Name gta_sa,coop-server -ErrorAction SilentlyContinue)
    if ($running.Count -gt 0) {
        $desc = ($running | ForEach-Object { "$($_.ProcessName) (PID $($_.Id))" }) -join ', '
        throw "Close GTA San Andreas and coop-server before modifying the game instance. Running: $desc"
    }
}

function Focus-RunningGameWindow {
    $procs = @(Get-Process -Name gta_sa -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne [IntPtr]::Zero })
    if ($procs.Count -eq 0) { return }
    try {
        Add-Type -Namespace 'CoopLauncherWin32' -Name 'Native' -MemberDefinition @'
            [System.Runtime.InteropServices.DllImport("user32.dll")]
            public static extern bool ShowWindowAsync(System.IntPtr hWnd, int nCmdShow);
            [System.Runtime.InteropServices.DllImport("user32.dll")]
            public static extern bool SetForegroundWindow(System.IntPtr hWnd);
'@ -ErrorAction SilentlyContinue
        $hwnd = $procs[0].MainWindowHandle
        [void][CoopLauncherWin32.Native]::ShowWindowAsync($hwnd, 9)
        [void][CoopLauncherWin32.Native]::SetForegroundWindow($hwnd)
    } catch {}
}

function Assert-NotAlreadyRunningForLaunch {
    $running = @(Get-Process -Name gta_sa -ErrorAction SilentlyContinue)
    if ($running.Count -gt 0) {
        Focus-RunningGameWindow
        $pids = ($running | ForEach-Object { $_.Id }) -join ', '
        throw "GTA San Andreas is already running (PID $pids). Close it first or switch to the existing window (Mod Loader crashes if two GTA processes run at once)."
    }
}

function Test-PathsOverlap([string]$PathA, [string]$PathB) {
    $a = [IO.Path]::GetFullPath($PathA).TrimEnd('\') + '\'
    $b = [IO.Path]::GetFullPath($PathB).TrimEnd('\') + '\'
    return $a.StartsWith($b, [StringComparison]::OrdinalIgnoreCase) -or
           $b.StartsWith($a, [StringComparison]::OrdinalIgnoreCase)
}

function Remove-DirectorySafely([string]$DirPath) {
    <#
    Removes an instance directory safely on Windows PowerShell 5.1:
    FIRST unlinks every directory reparse point (junction/symlink) at any depth using
    [IO.Directory]::Delete($p, $false) so targets in BaseGame or local-mods are NEVER touched.
    #>
    if (!(Test-Path -LiteralPath $DirPath)) { return }

    $stack = [Collections.Generic.Stack[string]]::new()
    $stack.Push([IO.Path]::GetFullPath($DirPath))
    $dirsToDelete = [Collections.Generic.List[string]]::new()

    while ($stack.Count -gt 0) {
        $current = $stack.Pop()
        $item = Get-Item -LiteralPath $current -Force
        if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) {
            [IO.Directory]::Delete($current, $false)
            continue
        }
        $dirsToDelete.Add($current)
        foreach ($child in [IO.Directory]::GetFileSystemEntries($current)) {
            $childItem = Get-Item -LiteralPath $child -Force
            if ($childItem.Attributes -band [IO.FileAttributes]::Directory) {
                if ($childItem.Attributes -band [IO.FileAttributes]::ReparsePoint) {
                    [IO.Directory]::Delete($child, $false)
                } else {
                    $stack.Push($child)
                }
            } else {
                [IO.File]::SetAttributes($child, [IO.FileAttributes]::Normal)
                [IO.File]::Delete($child)
            }
        }
    }

    for ($i = $dirsToDelete.Count - 1; $i -ge 0; $i--) {
        $d = $dirsToDelete[$i]
        if (Test-Path -LiteralPath $d) {
            [IO.Directory]::Delete($d, $false)
        }
    }
}

function Link-OrCopyFile([string]$Source, [string]$Destination) {
    $parent = Split-Path -Parent $Destination
    if (!(Test-Path -LiteralPath $parent)) {
        $null = New-Item -ItemType Directory -Force -Path $parent
    }
    if (Test-Path -LiteralPath $Destination -PathType Leaf) {
        Remove-Item -LiteralPath $Destination -Force
    }
    try {
        $null = New-Item -ItemType HardLink -Path $Destination -Target $Source -ErrorAction Stop
        return 'hardlink'
    } catch {
        Copy-Item -LiteralPath $Source -Destination $Destination -Force
        return 'copy'
    }
}

function Resolve-PackDirectory([string]$ExplicitPackDir) {
    if ($ExplicitPackDir) {
        $resolved = (Resolve-Path -LiteralPath $ExplicitPackDir).ProviderPath.TrimEnd('\')
        if (!(Test-Path -LiteralPath (Join-Path $resolved 'manifest.json') -PathType Leaf)) {
            throw "manifest.json not found in PackDir: $resolved"
        }
        return $resolved
    }
    if (Test-Path -LiteralPath (Join-Path $PSScriptRoot 'manifest.json') -PathType Leaf) {
        return $PSScriptRoot
    }
    $cwd = (Get-Location).ProviderPath.TrimEnd('\')
    if ($cwd -and (Test-Path -LiteralPath (Join-Path $cwd 'manifest.json') -PathType Leaf)) {
        return $cwd
    }
    $repoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
    $distDir = Join-Path $repoRoot 'dist'
    if (Test-Path -LiteralPath $distDir -PathType Container) {
        $candidates = @(Get-ChildItem -LiteralPath $distDir -Directory -Filter 'GTA-SA-Coop-Pack-*' |
            Where-Object { Test-Path -LiteralPath (Join-Path $_.FullName 'manifest.json') -PathType Leaf } |
            Sort-Object Name -Descending)
        if ($candidates.Count -gt 0) {
            return $candidates[0].FullName
        }
    }
    throw 'Could not locate an unpacked modpack directory containing manifest.json. Pass -PackDir.'
}

function Get-ManifestComponents($Manifest) {
    if ($null -eq $Manifest.PSObject.Properties['components'] -or !$Manifest.components) {
        return @(
            [pscustomobject]@{
                id = 'core'; name = $Manifest.name; required = $true; defaultEnabled = $true; dependsOn = @()
            }
        )
    }
    $list = [Collections.Generic.List[object]]::new()
    foreach ($c in @($Manifest.components)) {
        $deps = if ($null -ne $c.PSObject.Properties['dependsOn'] -and $c.dependsOn) { @($c.dependsOn) } else { @() }
        $list.Add([pscustomobject]@{
            id = [string]$c.id
            name = [string]$c.name
            required = [bool]$c.required
            defaultEnabled = [bool]$c.defaultEnabled
            dependsOn = $deps
        })
    }
    return @($list.ToArray())
}

function Resolve-Selection {
    param(
        [object[]]$Components,
        [string[]]$ExplicitMods,
        [string[]]$ExplicitEnable,
        [string[]]$ExplicitDisable,
        [switch]$SelectAll
    )
    $byId = @{}
    foreach ($c in $Components) { $byId[$c.id] = $c }
    foreach ($id in @($ExplicitMods) + @($ExplicitEnable) + @($ExplicitDisable)) {
        if (!$id) { continue }
        if (!$byId.ContainsKey($id)) {
            throw "Unknown mod '$id'. Available: $(($Components | ForEach-Object { $_.id }) -join ', ')"
        }
    }

    $selected = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    if ($SelectAll) {
        foreach ($c in $Components) { [void]$selected.Add($c.id) }
    } elseif ($ExplicitMods -and @($ExplicitMods).Count -gt 0) {
        foreach ($id in $ExplicitMods) { [void]$selected.Add($id) }
    } else {
        foreach ($c in $Components) {
            if ($c.defaultEnabled -or $c.required) { [void]$selected.Add($c.id) }
        }
    }
    foreach ($c in $Components) { if ($c.required) { [void]$selected.Add($c.id) } }
    foreach ($id in @($ExplicitEnable)) { if ($id) { [void]$selected.Add($id) } }

    $disabled = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    foreach ($id in @($ExplicitDisable)) {
        if (!$id) { continue }
        if ($byId[$id].required) { throw "Cannot disable required component: $id" }
        [void]$disabled.Add($id)
        [void]$selected.Remove($id)
    }

    $changed = $true
    while ($changed) {
        $changed = $false
        foreach ($id in @($selected)) {
            $missing = @($byId[$id].dependsOn | Where-Object { !$selected.Contains($_) })
            if ($missing.Count -gt 0 -and $disabled.Count -gt 0) {
                if ($byId[$id].required) { throw "Cannot disable $($missing -join ', ') because '$id' depends on it." }
                [void]$selected.Remove($id)
                $changed = $true
            }
        }
    }
    $changed = $true
    while ($changed) {
        $changed = $false
        foreach ($id in @($selected)) {
            foreach ($dep in $byId[$id].dependsOn) {
                if ($disabled.Contains($dep)) { throw "Cannot disable '$dep' because '$id' depends on it." }
                if (!$selected.Contains($dep)) {
                    [void]$selected.Add($dep)
                    $changed = $true
                }
            }
        }
    }

    return @($Components | Where-Object { $selected.Contains($_.id) } | ForEach-Object { $_.id })
}

function Get-LocalModsFingerprint([string]$Dir) {
    if (!$Dir -or !(Test-Path -LiteralPath $Dir -PathType Container)) {
        return 'none'
    }
    $root = [IO.Path]::GetFullPath($Dir).TrimEnd('\')
    $lines = [Collections.Generic.List[string]]::new()
    $files = @(Get-ChildItem -LiteralPath $root -Recurse -File -Force | Sort-Object FullName)
    foreach ($f in $files) {
        $rel = $f.FullName.Substring($root.Length + 1).Replace('\', '/')
        $lines.Add("$rel|$($f.Length)|$($f.LastWriteTimeUtc.Ticks)")
    }
    if ($lines.Count -eq 0) { return 'empty' }
    return Get-StringSha256 ($lines -join "`n")
}

function Apply-LocalModsOverlay([string]$LocalDir, [string]$TargetInstance) {
    $appliedFiles = 0
    $appliedJunctions = [Collections.Generic.List[string]]::new()
    if (!$LocalDir -or !(Test-Path -LiteralPath $LocalDir -PathType Container)) {
        return [pscustomobject]@{ Files = 0; Junctions = @() }
    }

    $root = [IO.Path]::GetFullPath($LocalDir).TrimEnd('\')
    foreach ($top in @(Get-ChildItem -LiteralPath $root -Force)) {
        if ($top.Name.ToLowerInvariant() -in $FORBIDDEN_LOCAL_TOP) {
            throw "local-mods cannot override base game/instance entry: $($top.Name)"
        }
    }

    # Junction non-colliding modloader/<ModFolder> directories (0 extra bytes).
    $junctionedPrefixes = [Collections.Generic.List[string]]::new()
    $localModloader = Join-Path $root 'modloader'
    if (Test-Path -LiteralPath $localModloader -PathType Container) {
        $instanceModloader = Join-Path $TargetInstance 'modloader'
        $null = New-Item -ItemType Directory -Force -Path $instanceModloader
        foreach ($sub in @(Get-ChildItem -LiteralPath $localModloader -Directory -Force)) {
            $dstSub = Join-Path $instanceModloader $sub.Name
            if (!(Test-Path -LiteralPath $dstSub)) {
                $null = New-Item -ItemType Junction -Path $dstSub -Target $sub.FullName
                $appliedJunctions.Add("modloader/$($sub.Name)")
                $junctionedPrefixes.Add("modloader/$($sub.Name)/")
            }
        }
    }

    # Hardlink (or copy fallback) all remaining files in local-mods/.
    foreach ($f in @(Get-ChildItem -LiteralPath $root -Recurse -File -Force | Sort-Object FullName)) {
        $rel = $f.FullName.Substring($root.Length + 1).Replace('\', '/')
        $skip = $false
        foreach ($pref in $junctionedPrefixes) {
            if ($rel.StartsWith($pref, [StringComparison]::OrdinalIgnoreCase)) {
                $skip = $true
                break
            }
        }
        if ($skip) { continue }
        $dst = Get-SafeChildPath $TargetInstance $rel
        $null = Link-OrCopyFile $f.FullName $dst
        $appliedFiles++
    }

    return [pscustomobject]@{
        Files = $appliedFiles
        Junctions = @($appliedJunctions.ToArray())
    }
}

try {
    if (!$InstanceDir) {
        $localInstance = Join-Path $PSScriptRoot 'instance'
        if ($PackDir) {
            $InstanceDir = Join-Path $PackDir 'instance'
        } elseif (Test-Path -LiteralPath $localInstance -PathType Container) {
            $InstanceDir = $localInstance
        } else {
            $launcherCfgPath = Join-Path $PSScriptRoot 'launcher-config.json'
            if (Test-Path -LiteralPath $launcherCfgPath -PathType Leaf) {
                try {
                    $lcfg = Get-Content -LiteralPath $launcherCfgPath -Raw | ConvertFrom-Json
                    if ($lcfg -and $null -ne $lcfg.PSObject.Properties['packDir'] -and $lcfg.packDir) {
                        $InstanceDir = Join-Path ([string]$lcfg.packDir) 'instance'
                    }
                } catch {}
            }
            if (!$InstanceDir) { $InstanceDir = $localInstance }
        }
    }
    $InstanceDir = [IO.Path]::GetFullPath($InstanceDir).TrimEnd('\')
    $metaPath = Join-Path $InstanceDir 'instance.json'
    $legacyMetaPath = Join-Path $InstanceDir 'sandbox.json'
    $isManagedInstance = (Test-Path -LiteralPath $metaPath -PathType Leaf) -or (Test-Path -LiteralPath $legacyMetaPath -PathType Leaf)

    if ($Reset) {
        Assert-GameClosed
        if (!(Test-Path -LiteralPath $InstanceDir)) {
            Write-Host "Game instance does not exist: $InstanceDir"
            exit 0
        }
        if (!$isManagedInstance) {
            throw "Refusing to reset '$InstanceDir' because instance.json was not found."
        }
        Remove-DirectorySafely $InstanceDir
        Write-Host "Reset game instance safely (original GTA folder and local-mods untouched): $InstanceDir"
        exit 0
    }

    $PackDir = Resolve-PackDirectory $PackDir
    $manifestPath = Join-Path $PackDir 'manifest.json'
    $payloadDir = Join-Path $PackDir 'payload'
    $manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
    if ($manifest.schemaVersion -notin @(1, 2)) { throw 'Unsupported manifest schemaVersion.' }
    $manifestHash = Get-Sha256 $manifestPath
    if ($manifest.PSObject.Properties['assetComponents']) {
        . (Join-Path $PSScriptRoot 'Updater.ps1')
        $hasAssets = Select-InstalledContent $PackDir $manifest
        $manifestHash += "|assets=$hasAssets"
    }

    $existingMeta = $null
    if (Test-Path -LiteralPath $metaPath -PathType Leaf) {
        $existingMeta = Get-Content -LiteralPath $metaPath -Raw | ConvertFrom-Json
    } elseif (Test-Path -LiteralPath $legacyMetaPath -PathType Leaf) {
        $existingMeta = Get-Content -LiteralPath $legacyMetaPath -Raw | ConvertFrom-Json
    }

    if (!$BaseGame -and $existingMeta -and $existingMeta.baseGame -and (Test-Path -LiteralPath $existingMeta.baseGame -PathType Container)) {
        $BaseGame = [string]$existingMeta.baseGame
    }

    if (!$BaseGame) {
        if ($NonInteractive) { throw 'Specify -BaseGame when running with -NonInteractive.' }
        Add-Type -AssemblyName System.Windows.Forms
        $dialog = New-Object System.Windows.Forms.FolderBrowserDialog
        $dialog.Description = 'Select your GTA San Andreas folder (read-only source; never modified)'
        $dialog.ShowNewFolderButton = $false
        if ($dialog.ShowDialog() -ne [System.Windows.Forms.DialogResult]::OK) { exit 0 }
        $BaseGame = $dialog.SelectedPath
    }
    $BaseGame = (Resolve-Path -LiteralPath $BaseGame).ProviderPath.TrimEnd('\')

    if (Test-PathsOverlap $BaseGame $InstanceDir) {
        throw "InstanceDir ('$InstanceDir') cannot be the same as or nested inside BaseGame ('$BaseGame')."
    }

    $effectiveLocalMods = $null
    if (!$DisableLocalMods) {
        $candidateLocal = if ($LocalModsDir) {
            [IO.Path]::GetFullPath($LocalModsDir).TrimEnd('\')
        } else {
            Join-Path (Split-Path -Parent $InstanceDir) 'local-mods'
        }
        if (Test-PathsOverlap $candidateLocal $InstanceDir) {
            throw "LocalModsDir ('$candidateLocal') cannot overlap InstanceDir ('$InstanceDir')."
        }
        if (Test-PathsOverlap $candidateLocal $BaseGame) {
            throw "LocalModsDir ('$candidateLocal') cannot overlap BaseGame ('$BaseGame')."
        }
        if (Test-Path -LiteralPath $candidateLocal -PathType Container) {
            $effectiveLocalMods = $candidateLocal
        }
    }

    # Validate base game binaries (read-only: base folder is NEVER modified).
    $baseExe = Join-Path $BaseGame 'gta_sa.exe'
    if (!(Test-Path -LiteralPath $baseExe -PathType Leaf)) {
        throw "gta_sa.exe not found in BaseGame: $BaseGame"
    }
    if ((Get-Sha256 $baseExe) -ne $manifest.executableSha256) {
        throw 'Unsupported GTA executable. Requires audited GTA SA 1.0 US (SHA-256 mismatch).'
    }
    foreach ($reqDir in $REQUIRED_BASE_DIRS) {
        if (!(Test-Path -LiteralPath (Join-Path $BaseGame $reqDir) -PathType Container)) {
            throw "Base game folder is missing required directory: $reqDir"
        }
    }

    # Find stock original vorbis audio DLL in either vorbisFile.dll OR vorbisHooked.dll.
    $stockVorbisSource = $null
    foreach ($candidate in @('vorbisFile.dll', 'vorbisHooked.dll')) {
        $p = Join-Path $BaseGame $candidate
        if ((Test-Path -LiteralPath $p -PathType Leaf) -and (Get-Sha256 $p) -eq $manifest.originalVorbisSha256) {
            $stockVorbisSource = $p
            break
        }
    }
    if (!$stockVorbisSource) {
        throw 'Could not find stock GTA SA vorbisFile.dll (checked vorbisFile.dll and vorbisHooked.dll).'
    }

    $components = @(Get-ManifestComponents $manifest)
    $selectedComponents = @(Resolve-Selection `
        -Components $components `
        -ExplicitMods @(Split-IdList $Mods) `
        -ExplicitEnable @(Split-IdList $EnableMods) `
        -ExplicitDisable @(Split-IdList $DisableMods) `
        -SelectAll:$AllMods)

    # Compute fast-launch fingerprint to skip rebuild when nothing changed.
    $localFingerprint = Get-LocalModsFingerprint $effectiveLocalMods
    $fingerprintInput = @(
        "base=$BaseGame"
        "pack=$PackDir"
        "manifest=$manifestHash"
        "mods=$($selectedComponents -join ',')"
        "localDir=$effectiveLocalMods"
        "localFp=$localFingerprint"
    ) -join "`n"
    $fingerprint = Get-StringSha256 $fingerprintInput

    $cacheHit = $false
    if (!$ForceRebuild -and $existingMeta -and ($null -ne $existingMeta.PSObject.Properties['fingerprint']) -and
        $existingMeta.fingerprint -eq $fingerprint) {
        $cacheHit = (Test-Path -LiteralPath (Join-Path $InstanceDir 'gta_sa.exe') -PathType Leaf) -and
                    (Test-Path -LiteralPath (Join-Path $InstanceDir 'vorbisFile.dll') -PathType Leaf) -and
                    (Test-Path -LiteralPath (Join-Path $InstanceDir 'vorbisHooked.dll') -PathType Leaf) -and
                    (Test-Path -LiteralPath (Join-Path $InstanceDir 'models') -PathType Container)
    }

    if ($cacheHit) {
        if ($Launch) {
            Assert-NotAlreadyRunningForLaunch
            Write-Host "Game instance up to date (fast launch): $InstanceDir"
            Start-Process -FilePath (Join-Path $InstanceDir 'gta_sa.exe') -WorkingDirectory $InstanceDir -WindowStyle Normal
        } else {
            Write-Host "Game instance up to date (fast launch): $InstanceDir"
        }
        exit 0
    }

    Assert-GameClosed

    $selectedSet = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    foreach ($cid in $selectedComponents) { [void]$selectedSet.Add($cid) }

    $selectedEntries = [Collections.Generic.List[object]]::new()
    $preservePaths = [Collections.Generic.List[string]]::new()
    foreach ($entry in @($manifest.files)) {
        $compId = if ($null -ne $entry.PSObject.Properties['component'] -and $entry.component) { [string]$entry.component } else { 'core' }
        if (!$selectedSet.Contains($compId)) { continue }
        $src = Get-SafeChildPath $payloadDir $entry.path
        if (!(Test-Path -LiteralPath $src -PathType Leaf) -or
            (Get-Item -LiteralPath $src).Length -ne $entry.size -or
            (Get-Sha256 $src) -ne $entry.sha256) {
            throw "Pack payload is incomplete or damaged: $($entry.path)"
        }
        $selectedEntries.Add($entry)
        $isPreserve = if ($null -ne $entry.PSObject.Properties['preserveExisting']) { [bool]$entry.preserveExisting } else { $entry.path -in @('coop/coop.ini', 'modloader/modloader.ini') }
        if ($isPreserve) { $preservePaths.Add([string]$entry.path) }
    }

    # Preserve existing user INIs from the current instance before rebuilding clean.
    $savedConfigs = @{}
    if (Test-Path -LiteralPath $InstanceDir -PathType Container) {
        if (!$isManagedInstance -and @(Get-ChildItem -LiteralPath $InstanceDir -Force).Count) {
            throw "InstanceDir '$InstanceDir' is non-empty and not managed by instance.json. Rename it to a backup folder and retry."
        }
        foreach ($rel in $preservePaths) {
            $existing = Get-SafeChildPath $InstanceDir $rel
            if (Test-Path -LiteralPath $existing -PathType Leaf) {
                $savedConfigs[$rel] = [IO.File]::ReadAllBytes($existing)
            }
        }
    }

    # Publish only complete builds. An interrupted copy must not leave an unmanaged
    # instance behind or destroy the previous instance's edited configs.
    $stage = "$InstanceDir.build-$([IO.Path]::GetRandomFileName())"
    $previous = "$stage.old"
    $null = New-Item -ItemType Directory -Path $stage -Force
    try {

    # 1. Create NTFS Directory Junctions for base game asset folders (0 extra disk space).
    $linkedDirs = [Collections.Generic.List[string]]::new()
    foreach ($dirName in $BASE_DIRS) {
        $srcDir = Join-Path $BaseGame $dirName
        if (Test-Path -LiteralPath $srcDir -PathType Container) {
            $dstDir = Join-Path $stage $dirName
            $null = New-Item -ItemType Junction -Path $dstDir -Target $srcDir
            $linkedDirs.Add($dirName)
        }
    }

    # 2. Hardlink (or copy fallback) vanilla root binaries + stock vorbisHooked.dll.
    $linkModes = @{}
    foreach ($fileName in $BASE_ROOT_FILES) {
        $srcFile = Join-Path $BaseGame $fileName
        if (Test-Path -LiteralPath $srcFile -PathType Leaf) {
            $linkModes[$fileName] = Link-OrCopyFile $srcFile (Join-Path $stage $fileName)
        }
    }
    $linkModes['vorbisHooked.dll'] = Link-OrCopyFile $stockVorbisSource (Join-Path $stage 'vorbisHooked.dll')

    # 3. Copy ONLY the selected modpack payload files into the clean instance.
    foreach ($entry in $selectedEntries) {
        $src = Get-SafeChildPath $payloadDir $entry.path
        $dst = Get-SafeChildPath $stage $entry.path
        $parent = Split-Path -Parent $dst
        if (!(Test-Path -LiteralPath $parent)) {
            $null = New-Item -ItemType Directory -Force -Path $parent
        }
        if ($savedConfigs.ContainsKey($entry.path)) {
            [IO.File]::WriteAllBytes($dst, $savedConfigs[$entry.path])
        } else {
            Copy-Item -LiteralPath $src -Destination $dst -Force
        }
    }

    # 4. Layer optional local-mods/ overlay on top.
    $localOverlay = Apply-LocalModsOverlay $effectiveLocalMods $stage

    # 5. Write instance metadata.
    $meta = [pscustomobject]@{
        schemaVersion = 2
        fingerprint = $fingerprint
        baseGame = $BaseGame
        packDir = $PackDir
        packName = $manifest.name
        packVersion = $manifest.version
        buildId = $manifest.buildId
        selectedComponents = $selectedComponents
        junctions = @($linkedDirs.ToArray())
        rootFileLinkModes = $linkModes
        preservedConfigs = @($savedConfigs.Keys)
        localModsDir = $effectiveLocalMods
        localModsFiles = $localOverlay.Files
        localModsJunctions = @($localOverlay.Junctions)
    }
    $meta | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $stage 'instance.json') -Encoding UTF8

    Assert-GameClosed
    if ($isManagedInstance) {
        [IO.Directory]::Move($InstanceDir, $previous)
    } elseif ([IO.Directory]::Exists($InstanceDir)) {
        [IO.Directory]::Delete($InstanceDir, $false)  # only if still empty
    }
    try {
        [IO.Directory]::Move($stage, $InstanceDir)
    } catch {
        if ($isManagedInstance) { [IO.Directory]::Move($previous, $InstanceDir) }
        throw
    }
    if ($isManagedInstance) {
        $notMoved = Move-UserData $previous $InstanceDir
        if ($notMoved.Count) {
            # never deleted with the old build: the partners' profiles would be gone for good
            Write-Warning "Could not carry over $($notMoved -join ', '). The previous instance is kept at: $previous"
        } else {
            Remove-DirectorySafely $previous
        }
    }
    } finally {
        if ([IO.Directory]::Exists($stage)) { Remove-DirectorySafely $stage }
    }

    Write-Host "Game instance ready: $InstanceDir"
    Write-Host "  Base game (read-only): $BaseGame"
    Write-Host "  Pack: $($manifest.name) $($manifest.version) [$($manifest.buildId)]"
    Write-Host "  Linked base folders (0 bytes): $($linkedDirs -join ', ')"
    Write-Host "  Enabled mods ($($selectedComponents.Count)): $($selectedComponents -join ', ')"
    if ($effectiveLocalMods) {
        Write-Host "  Local overlay: $effectiveLocalMods ($($localOverlay.Files) file(s), $(@($localOverlay.Junctions).Count) modloader junction(s))"
    }
    if ($savedConfigs.Count -gt 0) {
        Write-Host "  Preserved user configs: $(($savedConfigs.Keys | Sort-Object) -join ', ')"
    }

    if ($Launch) {
        Assert-NotAlreadyRunningForLaunch
        Start-Process -FilePath (Join-Path $InstanceDir 'gta_sa.exe') -WorkingDirectory $InstanceDir -WindowStyle Normal
    }
} catch {
    [Console]::Error.WriteLine("ERROR: $($_.Exception.Message)")
    exit 1
}
