#requires -Version 5.1
<#
.SYNOPSIS
    GUI Launcher for GTA SA Co-op Pack.

.DESCRIPTION
    Lets the user pick their modpack folder and base GTA San Andreas folder (read-only),
    toggle pack mods with automatic dependency handling, manage private third-party mods
    in local-mods/, and launch GTA SA inside an isolated, zero-copy game instance.
#>
[CmdletBinding()]
param(
    [string]$BaseGame,
    [string]$PackDir,
    [string]$InstanceDir,
    [string]$LocalModsDir
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
[System.Windows.Forms.Application]::EnableVisualStyles()

$instanceScript = Join-Path $PSScriptRoot 'Instance.ps1'

function Focus-RunningGameWindow {
    $procs = @(Get-Process -Name gta_sa -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne [IntPtr]::Zero })
    if ($procs.Count -eq 0) { return }
    try {
        Add-Type -Namespace 'CoopLauncherGuiWin32' -Name 'Native' -MemberDefinition @'
            [System.Runtime.InteropServices.DllImport("user32.dll")]
            public static extern bool ShowWindowAsync(System.IntPtr hWnd, int nCmdShow);
            [System.Runtime.InteropServices.DllImport("user32.dll")]
            public static extern bool SetForegroundWindow(System.IntPtr hWnd);
'@ -ErrorAction SilentlyContinue
        $hwnd = $procs[0].MainWindowHandle
        [void][CoopLauncherGuiWin32.Native]::ShowWindowAsync($hwnd, 9)
        [void][CoopLauncherGuiWin32.Native]::SetForegroundWindow($hwnd)
    } catch {}
}

function Show-ErrorBox([string]$Message, [string]$Title = 'GTA SA Co-op Launcher') {
    [void][System.Windows.Forms.MessageBox]::Show(
        $Message,
        $Title,
        [System.Windows.Forms.MessageBoxButtons]::OK,
        [System.Windows.Forms.MessageBoxIcon]::Error
    )
}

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

function Resolve-InitialPackDirectory([string]$ExplicitPackDir, [string]$RememberedPackDir) {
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
    if ($RememberedPackDir -and (Test-Path -LiteralPath (Join-Path $RememberedPackDir 'manifest.json') -PathType Leaf)) {
        return (Resolve-Path -LiteralPath $RememberedPackDir).ProviderPath.TrimEnd('\')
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
    return ''
}

function Get-ManifestComponents($Manifest) {
    if ($null -eq $Manifest.PSObject.Properties['components'] -or !$Manifest.components) {
        return @(
            [pscustomobject]@{
                id = 'core'; name = $Manifest.name; description = 'Core modpack files.'
                category = 'core'; required = $true; defaultEnabled = $true; dependsOn = @()
            }
        )
    }
    $list = [Collections.Generic.List[object]]::new()
    foreach ($c in @($Manifest.components)) {
        $deps = if ($null -ne $c.PSObject.Properties['dependsOn'] -and $c.dependsOn) { @($c.dependsOn) } else { @() }
        $desc = if ($null -ne $c.PSObject.Properties['description'] -and $c.description) { [string]$c.description } else { '' }
        $cat  = if ($null -ne $c.PSObject.Properties['category'] -and $c.category) { [string]$c.category } else { 'mods' }
        $list.Add([pscustomobject]@{
            id = [string]$c.id
            name = [string]$c.name
            description = $desc
            category = $cat
            required = [bool]$c.required
            defaultEnabled = [bool]$c.defaultEnabled
            dependsOn = $deps
        })
    }
    return @($list.ToArray())
}

function Test-BaseGameFolder([string]$Folder, $Manifest) {
    if (!$Manifest) {
        return [pscustomobject]@{ Valid = $false; Message = 'Select a valid modpack folder first.' }
    }
    if (!$Folder -or !(Test-Path -LiteralPath $Folder -PathType Container)) {
        return [pscustomobject]@{ Valid = $false; Message = 'Select your GTA San Andreas 1.0 US folder (read-only; never modified).' }
    }
    $exe = Join-Path $Folder 'gta_sa.exe'
    if (!(Test-Path -LiteralPath $exe -PathType Leaf)) {
        return [pscustomobject]@{ Valid = $false; Message = 'gta_sa.exe not found in this folder.' }
    }
    if ((Get-Sha256 $exe) -ne $Manifest.executableSha256) {
        return [pscustomobject]@{ Valid = $false; Message = 'Unsupported gta_sa.exe (requires audited GTA SA 1.0 US).' }
    }
    if (!(Test-Path -LiteralPath (Join-Path $Folder 'models') -PathType Container)) {
        return [pscustomobject]@{ Valid = $false; Message = 'Missing models/ directory.' }
    }
    $vorbisFound = $null
    foreach ($cand in @('vorbisFile.dll', 'vorbisHooked.dll')) {
        $p = Join-Path $Folder $cand
        if ((Test-Path -LiteralPath $p -PathType Leaf) -and (Get-Sha256 $p) -eq $Manifest.originalVorbisSha256) {
            $vorbisFound = $cand
            break
        }
    }
    if (!$vorbisFound) {
        return [pscustomobject]@{ Valid = $false; Message = 'Stock GTA SA vorbisFile.dll not found (checked vorbisFile.dll and vorbisHooked.dll).' }
    }
    $note = if ($vorbisFound -eq 'vorbisHooked.dll') { ' (stock audio recovered from vorbisHooked.dll)' } else { '' }
    return [pscustomobject]@{ Valid = $true; Message = "Ready: GTA SA 1.0 US verified - original folder stays untouched$note." }
}

function Get-LocalModsSummary([string]$Dir) {
    if (!$Dir -or !(Test-Path -LiteralPath $Dir -PathType Container)) {
        return 'Folder not created yet - click "Open local-mods" to add private/3rd-party mods.'
    }
    $files = @(Get-ChildItem -LiteralPath $Dir -Recurse -File -Force)
    $modloaderDir = Join-Path $Dir 'modloader'
    $mlFolders = if (Test-Path -LiteralPath $modloaderDir -PathType Container) {
        @(Get-ChildItem -LiteralPath $modloaderDir -Directory -Force).Count
    } else { 0 }
    $asiCount = @($files | Where-Object { $_.Extension -ieq '.asi' }).Count
    if ($files.Count -eq 0 -and $mlFolders -eq 0) {
        return 'Empty - drop scripts/*.asi or modloader/<ModName>/ folders here.'
    }
    return "Detected: $($files.Count) file(s) ($asiCount .asi plugin(s), $mlFolders modloader folder(s))."
}

function Invoke-InstanceEngine([string[]]$ArgList) {
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = 'powershell.exe'
    $escaped = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $instanceScript, '-NonInteractive') + $ArgList
    $psi.Arguments = ($escaped | ForEach-Object {
        if ($_ -match '[\s"]') { '"' + ($_ -replace '"', '\"') + '"' } else { $_ }
    }) -join ' '
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true

    $proc = [System.Diagnostics.Process]::Start($psi)
    $stdout = $proc.StandardOutput.ReadToEnd()
    $stderr = $proc.StandardError.ReadToEnd()
    $proc.WaitForExit()
    return [pscustomobject]@{
        ExitCode = $proc.ExitCode
        StdOut = $stdout.Trim()
        StdErr = $stderr.Trim()
    }
}

try {
    if (!(Test-Path -LiteralPath $instanceScript -PathType Leaf)) {
        throw "Instance.ps1 not found next to Launcher.ps1 ($instanceScript)."
    }

    $launcherConfigPath = Join-Path $PSScriptRoot 'launcher-config.json'
    $savedCfg = $null
    if (Test-Path -LiteralPath $launcherConfigPath -PathType Leaf) {
        try { $savedCfg = Get-Content -LiteralPath $launcherConfigPath -Raw | ConvertFrom-Json } catch { $savedCfg = $null }
    }

    $rememberedPack = if ($savedCfg -and $null -ne $savedCfg.PSObject.Properties['packDir']) { [string]$savedCfg.packDir } else { '' }
    $script:activePackDir = Resolve-InitialPackDirectory $PackDir $rememberedPack
    $script:explicitInstanceDir = [bool]$InstanceDir
    $script:explicitLocalModsDir = [bool]$LocalModsDir

    $script:activeInstanceDir = if ($InstanceDir) {
        [IO.Path]::GetFullPath($InstanceDir).TrimEnd('\')
    } elseif ($script:activePackDir) {
        Join-Path $script:activePackDir 'instance'
    } else {
        Join-Path $PSScriptRoot 'instance'
    }

    $script:activeLocalModsDir = if ($LocalModsDir) {
        [IO.Path]::GetFullPath($LocalModsDir).TrimEnd('\')
    } else {
        Join-Path (Split-Path -Parent $script:activeInstanceDir) 'local-mods'
    }

    if (!$BaseGame) {
        if ($savedCfg -and $null -ne $savedCfg.PSObject.Properties['baseGame'] -and $savedCfg.baseGame) {
            $BaseGame = [string]$savedCfg.baseGame
        } elseif ($script:activeInstanceDir -and (Test-Path -LiteralPath (Join-Path $script:activeInstanceDir 'instance.json') -PathType Leaf)) {
            try {
                $existingMeta = Get-Content -LiteralPath (Join-Path $script:activeInstanceDir 'instance.json') -Raw | ConvertFrom-Json
                if ($existingMeta.baseGame) { $BaseGame = [string]$existingMeta.baseGame }
            } catch {}
        }
    }

    $initialUseLocal = if ($savedCfg -and $null -ne $savedCfg.PSObject.Properties['useLocalMods']) { [bool]$savedCfg.useLocalMods } else { $true }
    $initialCloseOnLaunch = if ($savedCfg -and $null -ne $savedCfg.PSObject.Properties['closeOnLaunch']) { [bool]$savedCfg.closeOnLaunch } else { $true }
    $script:savedSelectedIds = if ($savedCfg -and $null -ne $savedCfg.PSObject.Properties['selectedComponents'] -and $savedCfg.selectedComponents) {
        @($savedCfg.selectedComponents)
    } else { @() }

    # --- Build WinForms UI ---
    $uiFont = New-Object System.Drawing.Font('Segoe UI', 9)
    $boldFont = New-Object System.Drawing.Font('Segoe UI', 9, [System.Drawing.FontStyle]::Bold)
    $titleFont = New-Object System.Drawing.Font('Segoe UI', 13, [System.Drawing.FontStyle]::Bold)
    $subFont = New-Object System.Drawing.Font('Segoe UI', 8.5)

    $form = New-Object System.Windows.Forms.Form
    $form.Text = 'GTA SA Co-op Pack - Launcher'
    $form.Size = New-Object System.Drawing.Size(650, 750)
    $form.StartPosition = 'CenterScreen'
    $form.FormBorderStyle = 'FixedDialog'
    $form.MaximizeBox = $false
    $form.Font = $uiFont
    $form.BackColor = [System.Drawing.Color]::FromArgb(246, 247, 249)

    # Header Banner
    $banner = New-Object System.Windows.Forms.Panel
    $banner.Location = New-Object System.Drawing.Point(0, 0)
    $banner.Size = New-Object System.Drawing.Size(650, 58)
    $banner.BackColor = [System.Drawing.Color]::FromArgb(28, 35, 45)
    $form.Controls.Add($banner)

    $lblTitle = New-Object System.Windows.Forms.Label
    $lblTitle.Location = New-Object System.Drawing.Point(16, 8)
    $lblTitle.Size = New-Object System.Drawing.Size(342, 24)
    $lblTitle.Font = $titleFont
    $lblTitle.ForeColor = [System.Drawing.Color]::White
    $banner.Controls.Add($lblTitle)

    $lblSub = New-Object System.Windows.Forms.Label
    $lblSub.Location = New-Object System.Drawing.Point(18, 34)
    $lblSub.Size = New-Object System.Drawing.Size(342, 18)
    $lblSub.Font = $subFont
    $lblSub.ForeColor = [System.Drawing.Color]::FromArgb(185, 198, 212)
    $banner.Controls.Add($lblSub)

    $btnUpdate = [Windows.Forms.Button]::new()
    $btnUpdate.SetBounds(366, 3, 156, 27)
    $btnUpdate.Text = 'Check for updates'
    $btnUpdate.UseVisualStyleBackColor = $true
    $banner.Controls.Add($btnUpdate)
    $btnNotes = [Windows.Forms.Button]::new()
    $btnNotes.SetBounds(524, 3, 96, 27)
    $btnNotes.Text = 'Changelog'
    $btnNotes.UseVisualStyleBackColor = $true
    $banner.Controls.Add($btnNotes)
    $chkUpdates = [Windows.Forms.CheckBox]::new()
    $chkUpdates.SetBounds(370, 31, 130, 22)
    $chkUpdates.Text = 'Check on startup'
    $chkUpdates.ForeColor = [Drawing.Color]::White
    $chkUpdates.Checked = !$savedCfg -or !$savedCfg.PSObject.Properties['checkUpdates'] -or $savedCfg.checkUpdates
    $banner.Controls.Add($chkUpdates)
    $chkInstall = [Windows.Forms.CheckBox]::new()
    $chkInstall.SetBounds(508, 31, 112, 22)
    $chkInstall.Text = 'Auto-install'
    $chkInstall.ForeColor = [Drawing.Color]::White
    $chkInstall.Checked = $savedCfg -and $savedCfg.PSObject.Properties['autoInstall'] -and $savedCfg.autoInstall
    $banner.Controls.Add($chkInstall)
    $updateBar = [Windows.Forms.ProgressBar]::new()
    $updateBar.SetBounds(365, 692, 254, 15)
    $updateBar.Visible = $false
    $form.Controls.Add($updateBar)

    # 1. Modpack Folder Group
    $grpPack = New-Object System.Windows.Forms.GroupBox
    $grpPack.Location = New-Object System.Drawing.Point(14, 66)
    $grpPack.Size = New-Object System.Drawing.Size(606, 56)
    $grpPack.Text = 'Modpack Folder (contains manifest.json & payload/)'
    $form.Controls.Add($grpPack)

    $txtPack = New-Object System.Windows.Forms.TextBox
    $txtPack.Location = New-Object System.Drawing.Point(12, 22)
    $txtPack.Size = New-Object System.Drawing.Size(496, 23)
    $txtPack.ReadOnly = $true
    $txtPack.BackColor = [System.Drawing.Color]::White
    $txtPack.Text = $script:activePackDir
    $grpPack.Controls.Add($txtPack)

    $btnBrowsePack = New-Object System.Windows.Forms.Button
    $btnBrowsePack.Location = New-Object System.Drawing.Point(514, 21)
    $btnBrowsePack.Size = New-Object System.Drawing.Size(80, 25)
    $btnBrowsePack.Text = 'Browse...'
    $grpPack.Controls.Add($btnBrowsePack)

    # 2. Base Game Group
    $grpBase = New-Object System.Windows.Forms.GroupBox
    $grpBase.Location = New-Object System.Drawing.Point(14, 128)
    $grpBase.Size = New-Object System.Drawing.Size(606, 76)
    $grpBase.Text = 'Base GTA San Andreas 1.0 US Folder (Read-Only Source)'
    $form.Controls.Add($grpBase)

    $txtBase = New-Object System.Windows.Forms.TextBox
    $txtBase.Location = New-Object System.Drawing.Point(12, 22)
    $txtBase.Size = New-Object System.Drawing.Size(369, 23)
    $txtBase.ReadOnly = $true
    $txtBase.BackColor = [System.Drawing.Color]::White
    $txtBase.Text = $BaseGame
    $grpBase.Controls.Add($txtBase)

    $btnBrowseBase = New-Object System.Windows.Forms.Button
    $btnBrowseBase.Location = New-Object System.Drawing.Point(514, 21)
    $btnBrowseBase.Size = New-Object System.Drawing.Size(80, 25)
    $btnBrowseBase.Text = 'Browse...'
    $grpBase.Controls.Add($btnBrowseBase)

    $btnIso = New-Object System.Windows.Forms.Button
    $btnIso.Location = New-Object System.Drawing.Point(387, 21)
    $btnIso.Size = New-Object System.Drawing.Size(121, 25)
    $btnIso.Text = 'Install from ISO...'
    $grpBase.Controls.Add($btnIso)

    $lblBaseStatus = New-Object System.Windows.Forms.Label
    $lblBaseStatus.Location = New-Object System.Drawing.Point(12, 48)
    $lblBaseStatus.Size = New-Object System.Drawing.Size(582, 20)
    $lblBaseStatus.Font = $subFont
    $grpBase.Controls.Add($lblBaseStatus)

    # 3. Pack Mods Group
    $grpMods = New-Object System.Windows.Forms.GroupBox
    $grpMods.Location = New-Object System.Drawing.Point(14, 210)
    $grpMods.Size = New-Object System.Drawing.Size(606, 336)
    $grpMods.Text = 'Pack Mods (Dependencies Managed Automatically)'
    $form.Controls.Add($grpMods)

    $lblAssets = [Windows.Forms.Label]::new()
    $lblAssets.SetBounds(12, 24, 238, 22)
    $grpMods.Controls.Add($lblAssets)
    $btnAssetZip = [Windows.Forms.Button]::new()
    $btnAssetZip.SetBounds(252, 19, 84, 26)
    $btnAssetZip.Text = 'Use ZIP...'
    $btnAssetFolder = [Windows.Forms.Button]::new()
    $btnAssetFolder.SetBounds(340, 19, 100, 26)
    $btnAssetFolder.Text = 'Use folder...'
    $btnAssetDownload = [Windows.Forms.Button]::new()
    $btnAssetDownload.SetBounds(444, 19, 150, 26)
    $btnAssetDownload.Text = 'Download (542 MiB)'
    $assetButtons = @($btnAssetZip, $btnAssetFolder, $btnAssetDownload)
    foreach ($button in $assetButtons) { $grpMods.Controls.Add($button) }

    $list = New-Object System.Windows.Forms.CheckedListBox
    $list.Location = New-Object System.Drawing.Point(12, 50)
    $list.Size = New-Object System.Drawing.Size(582, 190)
    $list.CheckOnClick = $true
    $list.IntegralHeight = $false
    $grpMods.Controls.Add($list)

    $lblDesc = New-Object System.Windows.Forms.Label
    $lblDesc.Location = New-Object System.Drawing.Point(12, 246)
    $lblDesc.Size = New-Object System.Drawing.Size(582, 46)
    $lblDesc.BorderStyle = 'FixedSingle'
    $lblDesc.BackColor = [System.Drawing.Color]::White
    $lblDesc.Padding = New-Object System.Windows.Forms.Padding(5)
    $lblDesc.Font = $subFont
    $lblDesc.Text = 'Click a mod to see its description and dependencies.'
    $grpMods.Controls.Add($lblDesc)

    $btnDefaults = New-Object System.Windows.Forms.Button
    $btnDefaults.Location = New-Object System.Drawing.Point(12, 298)
    $btnDefaults.Size = New-Object System.Drawing.Size(84, 26)
    $btnDefaults.Text = 'Defaults'
    $grpMods.Controls.Add($btnDefaults)

    $btnAll = New-Object System.Windows.Forms.Button
    $btnAll.Location = New-Object System.Drawing.Point(102, 298)
    $btnAll.Size = New-Object System.Drawing.Size(84, 26)
    $btnAll.Text = 'Select All'
    $grpMods.Controls.Add($btnAll)

    $btnCoreOnly = New-Object System.Windows.Forms.Button
    $btnCoreOnly.Location = New-Object System.Drawing.Point(192, 298)
    $btnCoreOnly.Size = New-Object System.Drawing.Size(88, 26)
    $btnCoreOnly.Text = 'Core Only'
    $grpMods.Controls.Add($btnCoreOnly)

    $lblModNote = New-Object System.Windows.Forms.Label
    $lblModNote.Location = New-Object System.Drawing.Point(290, 302)
    $lblModNote.Size = New-Object System.Drawing.Size(304, 20)
    $lblModNote.Font = $subFont
    $lblModNote.ForeColor = [System.Drawing.Color]::DarkSlateGray
    $lblModNote.TextAlign = 'MiddleRight'
    $grpMods.Controls.Add($lblModNote)

    # 4. Private / Local Mods Group
    $grpLocal = New-Object System.Windows.Forms.GroupBox
    $grpLocal.Location = New-Object System.Drawing.Point(14, 552)
    $grpLocal.Size = New-Object System.Drawing.Size(606, 74)
    $grpLocal.Text = 'Private / Third-Party Mods (local-mods/)'
    $form.Controls.Add($grpLocal)

    $chkLocal = New-Object System.Windows.Forms.CheckBox
    $chkLocal.Location = New-Object System.Drawing.Point(12, 20)
    $chkLocal.Size = New-Object System.Drawing.Size(370, 22)
    $chkLocal.Text = 'Include local-mods/ on top of the pack (never published)'
    $chkLocal.Checked = $initialUseLocal
    $grpLocal.Controls.Add($chkLocal)

    $btnOpenLocal = New-Object System.Windows.Forms.Button
    $btnOpenLocal.Location = New-Object System.Drawing.Point(402, 18)
    $btnOpenLocal.Size = New-Object System.Drawing.Size(116, 26)
    $btnOpenLocal.Text = 'Open local-mods'
    $grpLocal.Controls.Add($btnOpenLocal)

    $btnRefreshLocal = New-Object System.Windows.Forms.Button
    $btnRefreshLocal.Location = New-Object System.Drawing.Point(524, 18)
    $btnRefreshLocal.Size = New-Object System.Drawing.Size(70, 26)
    $btnRefreshLocal.Text = 'Refresh'
    $grpLocal.Controls.Add($btnRefreshLocal)

    $lblLocalSummary = New-Object System.Windows.Forms.Label
    $lblLocalSummary.Location = New-Object System.Drawing.Point(14, 46)
    $lblLocalSummary.Size = New-Object System.Drawing.Size(580, 20)
    $lblLocalSummary.Font = $subFont
    $lblLocalSummary.ForeColor = [System.Drawing.Color]::DimGray
    $grpLocal.Controls.Add($lblLocalSummary)

    # 5. Bottom Controls & Status Bar
    $chkCloseOnLaunch = New-Object System.Windows.Forms.CheckBox
    $chkCloseOnLaunch.Location = New-Object System.Drawing.Point(16, 632)
    $chkCloseOnLaunch.Size = New-Object System.Drawing.Size(220, 20)
    $chkCloseOnLaunch.Font = $subFont
    $chkCloseOnLaunch.Text = 'Close launcher after starting game'
    $chkCloseOnLaunch.Checked = $initialCloseOnLaunch
    $form.Controls.Add($chkCloseOnLaunch)

    $btnOpenInstance = New-Object System.Windows.Forms.Button
    $btnOpenInstance.Location = New-Object System.Drawing.Point(14, 656)
    $btnOpenInstance.Size = New-Object System.Drawing.Size(104, 30)
    $btnOpenInstance.Text = 'Open Instance'
    $form.Controls.Add($btnOpenInstance)

    $btnRebuild = New-Object System.Windows.Forms.Button
    $btnRebuild.Location = New-Object System.Drawing.Point(124, 656)
    $btnRebuild.Size = New-Object System.Drawing.Size(92, 30)
    $btnRebuild.Text = 'Rebuild'
    $form.Controls.Add($btnRebuild)

    $btnReset = New-Object System.Windows.Forms.Button
    $btnReset.Location = New-Object System.Drawing.Point(222, 656)
    $btnReset.Size = New-Object System.Drawing.Size(116, 30)
    $btnReset.Text = 'Reset Instance'
    $form.Controls.Add($btnReset)

    $btnPlay = New-Object System.Windows.Forms.Button
    $btnPlay.Location = New-Object System.Drawing.Point(416, 654)
    $btnPlay.Size = New-Object System.Drawing.Size(122, 34)
    $btnPlay.Font = $boldFont
    $btnPlay.BackColor = [System.Drawing.Color]::FromArgb(34, 139, 82)
    $btnPlay.ForeColor = [System.Drawing.Color]::White
    $btnPlay.FlatStyle = 'Flat'
    $btnPlay.FlatAppearance.BorderSize = 0
    $btnPlay.Text = 'Play GTA SA'
    $form.AcceptButton = $btnPlay
    $form.Controls.Add($btnPlay)

    $btnClose = New-Object System.Windows.Forms.Button
    $btnClose.Location = New-Object System.Drawing.Point(544, 656)
    $btnClose.Size = New-Object System.Drawing.Size(76, 30)
    $btnClose.Text = 'Close'
    $form.CancelButton = $btnClose
    $form.Controls.Add($btnClose)

    $lblStatus = New-Object System.Windows.Forms.Label
    $lblStatus.Location = New-Object System.Drawing.Point(14, 692)
    $lblStatus.Size = New-Object System.Drawing.Size(606, 20)
    $lblStatus.Font = $subFont
    $lblStatus.ForeColor = [System.Drawing.Color]::FromArgb(70, 80, 95)
    $form.Controls.Add($lblStatus)

    # --- Mutable Pack State & Event Handlers ---
    $script:manifest = $null
    $script:components = @()
    $script:byId = @{}
    $script:indexById = @{}
    $script:suppressCheck = $false
    $script:baseGameValid = $false

    $getCheckedIds = {
        $chosen = [Collections.Generic.List[string]]::new()
        for ($i = 0; $i -lt $script:components.Count; $i++) {
            if ($list.GetItemChecked($i)) { $chosen.Add($script:components[$i].id) }
        }
        return @($chosen.ToArray())
    }

    $savePreferences = {
        try {
            $cfgObj = [pscustomobject]@{
                schemaVersion = 2
                packDir = $script:activePackDir
                baseGame = $txtBase.Text
                selectedComponents = @(& $getCheckedIds)
                useLocalMods = [bool]$chkLocal.Checked
                closeOnLaunch = [bool]$chkCloseOnLaunch.Checked
                checkUpdates = $chkUpdates.Checked
                autoInstall = $chkInstall.Checked
            }
            $cfgObj | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $launcherConfigPath -Encoding UTF8
        } catch {}
    }

    $refreshInstanceButtons = {
        $exists = $script:activeInstanceDir -and (
            (Test-Path -LiteralPath (Join-Path $script:activeInstanceDir 'instance.json') -PathType Leaf) -or
            (Test-Path -LiteralPath (Join-Path $script:activeInstanceDir 'sandbox.json') -PathType Leaf)
        )
        $btnOpenInstance.Enabled = $exists
        $btnReset.Enabled = $exists
        $canPlay = ($null -ne $script:manifest) -and $script:baseGameValid
        $btnPlay.Enabled = $canPlay
        $btnRebuild.Enabled = $canPlay
    }

    $validateBase = {
        $res = Test-BaseGameFolder $txtBase.Text $script:manifest
        $script:baseGameValid = [bool]$res.Valid
        $lblBaseStatus.Text = $res.Message
        $lblBaseStatus.ForeColor = if ($res.Valid) {
            [System.Drawing.Color]::FromArgb(24, 118, 66)
        } else {
            [System.Drawing.Color]::FromArgb(180, 50, 40)
        }
        & $refreshInstanceButtons
    }

    $refreshLocal = {
        $lblLocalSummary.Text = Get-LocalModsSummary $script:activeLocalModsDir
    }

    $updateDescription = {
        $idx = $list.SelectedIndex
        if ($idx -ge 0 -and $idx -lt $script:components.Count) {
            $c = $script:components[$idx]
            $depText = if ($c.dependsOn) { "Requires: $(@($c.dependsOn) -join ', ')" } else { 'No extra dependencies.' }
            $lblDesc.Text = "$($c.description)`r`n$depText"
        }
    }

    $loadPack = {
        param([string]$Dir, [string[]]$PreferredIds)
        $script:manifest = $null
        $script:canAddAssets = $false
        $lblAssets.Text = ''
        foreach ($button in $assetButtons) { $button.Visible = $false }
        $script:components = @()
        $script:byId = @{}
        $script:indexById = @{}
        $list.Items.Clear()

        if (!$Dir -or !(Test-Path -LiteralPath (Join-Path $Dir 'manifest.json') -PathType Leaf)) {
            $txtPack.Text = $Dir
            $form.Text = 'GTA SA Co-op Pack - Launcher'
            $lblTitle.Text = 'Select a Modpack Folder'
            $lblSub.Text = 'Browse to an unpacked GTA-SA-Coop-Pack folder containing manifest.json'
            $lblDesc.Text = 'No modpack loaded.'
            $lblStatus.Text = 'Waiting for a valid modpack folder...'
            & $validateBase
            return
        }

        $resolvedDir = (Resolve-Path -LiteralPath $Dir).ProviderPath.TrimEnd('\')
        $script:activePackDir = $resolvedDir
        $txtPack.Text = $resolvedDir

        if (!$script:explicitInstanceDir) {
            $script:activeInstanceDir = Join-Path $resolvedDir 'instance'
        }
        if (!$script:explicitLocalModsDir) {
            $script:activeLocalModsDir = Join-Path (Split-Path -Parent $script:activeInstanceDir) 'local-mods'
        }

        $manifestPath = Join-Path $resolvedDir 'manifest.json'
        $script:manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
        if ($script:manifest.PSObject.Properties['assetComponents']) {
            . $updateScript
            $hasAssets = Select-InstalledContent $resolvedDir $script:manifest
            $script:canAddAssets = !$hasAssets -and $resolvedDir -ieq $PSScriptRoot
            $lblAssets.Text = if ($hasAssets) { 'Optional asset pack installed' }
                elseif ($script:canAddAssets) { 'Optional assets: skins, voices, mods' }
                else { 'Use this pack''s launcher to add assets' }
            foreach ($button in $assetButtons) { $button.Visible = $script:canAddAssets }
        }
        $script:components = @(Get-ManifestComponents $script:manifest)
        for ($i = 0; $i -lt $script:components.Count; $i++) {
            $script:byId[$script:components[$i].id] = $script:components[$i]
            $script:indexById[$script:components[$i].id] = $i
        }

        $form.Text = "$($script:manifest.name) v$($script:manifest.version) - Launcher"
        $lblTitle.Text = "$($script:manifest.name)  v$($script:manifest.version)"
        $lblSub.Text = "Clean game instance  |  Build $($script:manifest.buildId)  |  $($script:components.Count) mod(s) in pack"

        $preferredSet = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
        if ($PreferredIds) {
            foreach ($id in @($PreferredIds)) {
                if ($id) { [void]$preferredSet.Add([string]$id) }
            }
        }
        $hasPreferred = ($preferredSet.Count -gt 0)

        $instanceMetaPath = Join-Path $script:activeInstanceDir 'instance.json'
        if (!$hasPreferred -and (Test-Path -LiteralPath $instanceMetaPath -PathType Leaf)) {
            try {
                $im = Get-Content -LiteralPath $instanceMetaPath -Raw | ConvertFrom-Json
                if ($im.selectedComponents) {
                    foreach ($id in @($im.selectedComponents)) { [void]$preferredSet.Add($id) }
                    $hasPreferred = ($preferredSet.Count -gt 0)
                }
            } catch {}
        }
        # A mod selected earlier may since have gained a dependency, for example after a split.
        do {
            $before = $preferredSet.Count
            foreach ($c in $script:components) {
                if ($preferredSet.Contains($c.id)) { foreach ($d in $c.dependsOn) { [void]$preferredSet.Add($d) } }
            }
        } while ($preferredSet.Count -gt $before)

        $script:suppressCheck = $true
        try {
            foreach ($c in $script:components) {
                $label = if ($c.required) { "$($c.name)  [Required]" } else { "$($c.name)  ($($c.id))" }
                $isChecked = if ($c.required) {
                    $true
                } elseif ($hasPreferred) {
                    $preferredSet.Contains($c.id)
                } else {
                    $c.defaultEnabled
                }
                [void]$list.Items.Add($label, $isChecked)
            }
        } finally {
            $script:suppressCheck = $false
        }

        if ($list.Items.Count -gt 0) {
            $list.SelectedIndex = 0
            & $updateDescription
        }
        $lblStatus.Text = "Instance folder: $($script:activeInstanceDir)"
        & $validateBase
        & $refreshLocal
    }

    $list.Add_SelectedIndexChanged($updateDescription)

    $list.Add_ItemCheck({
        param($sender, $e)
        if ($script:suppressCheck) { return }
        $comp = $script:components[$e.Index]
        if ($comp.required -and $e.NewValue -eq [System.Windows.Forms.CheckState]::Unchecked) {
            $e.NewValue = [System.Windows.Forms.CheckState]::Checked
            $lblModNote.Text = "$($comp.name) is required."
            return
        }
        $script:suppressCheck = $true
        try {
            if ($e.NewValue -eq [System.Windows.Forms.CheckState]::Checked) {
                $added = [Collections.Generic.List[string]]::new()
                $queue = [Collections.Generic.Queue[string]]::new()
                foreach ($d in $comp.dependsOn) { $queue.Enqueue($d) }
                while ($queue.Count -gt 0) {
                    $depId = $queue.Dequeue()
                    $depIdx = $script:indexById[$depId]
                    if (!$list.GetItemChecked($depIdx)) {
                        $list.SetItemChecked($depIdx, $true)
                        $added.Add($depId)
                    }
                    foreach ($nextDep in $script:byId[$depId].dependsOn) { $queue.Enqueue($nextDep) }
                }
                $lblModNote.Text = if ($added.Count -gt 0) { "Auto-enabled: $(($added | Select-Object -Unique) -join ', ')" } else { '' }
            } else {
                $removed = [Collections.Generic.List[string]]::new()
                $removedIds = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
                [void]$removedIds.Add($comp.id)
                $changed = $true
                while ($changed) {
                    $changed = $false
                    for ($j = 0; $j -lt $script:components.Count; $j++) {
                        $cand = $script:components[$j]
                        if ($j -eq $e.Index -or !$list.GetItemChecked($j)) { continue }
                        $broken = @($cand.dependsOn | Where-Object { $removedIds.Contains($_) })
                        if ($broken.Count -gt 0) {
                            $list.SetItemChecked($j, $false)
                            [void]$removedIds.Add($cand.id)
                            $removed.Add($cand.id)
                            $changed = $true
                        }
                    }
                }
                $lblModNote.Text = if ($removed.Count -gt 0) { "Auto-disabled: $($removed -join ', ')" } else { '' }
            }
        } finally {
            $script:suppressCheck = $false
        }
    })

    $btnDefaults.Add_Click({
        $script:suppressCheck = $true
        try {
            for ($i = 0; $i -lt $script:components.Count; $i++) {
                $list.SetItemChecked($i, ($script:components[$i].required -or $script:components[$i].defaultEnabled))
            }
            $lblModNote.Text = 'Restored defaults.'
        } finally { $script:suppressCheck = $false }
    })

    $btnAll.Add_Click({
        $script:suppressCheck = $true
        try {
            for ($i = 0; $i -lt $script:components.Count; $i++) { $list.SetItemChecked($i, $true) }
            $lblModNote.Text = 'All mods selected.'
        } finally { $script:suppressCheck = $false }
    })

    $btnCoreOnly.Add_Click({
        $script:suppressCheck = $true
        try {
            for ($i = 0; $i -lt $script:components.Count; $i++) { $list.SetItemChecked($i, [bool]$script:components[$i].required) }
            $lblModNote.Text = 'Core only selected.'
        } finally { $script:suppressCheck = $false }
    })

    $btnBrowsePack.Add_Click({
        $dlg = New-Object System.Windows.Forms.FolderBrowserDialog
        $dlg.Description = 'Select an unpacked GTA SA Co-op Pack folder (containing manifest.json)'
        $dlg.ShowNewFolderButton = $false
        if ($script:activePackDir -and (Test-Path -LiteralPath $script:activePackDir -PathType Container)) {
            $dlg.SelectedPath = $script:activePackDir
        }
        if ($dlg.ShowDialog() -eq [System.Windows.Forms.DialogResult]::OK) {
            if (!(Test-Path -LiteralPath (Join-Path $dlg.SelectedPath 'manifest.json') -PathType Leaf)) {
                Show-ErrorBox "manifest.json was not found in:`r`n$($dlg.SelectedPath)`r`n`r`nSelect an extracted GTA-SA-Coop-Pack folder."
                return
            }
            & $loadPack $dlg.SelectedPath @()
            & $savePreferences
        }
    })

    $btnBrowseBase.Add_Click({
        $dlg = New-Object System.Windows.Forms.FolderBrowserDialog
        $dlg.Description = 'Select your GTA San Andreas 1.0 US folder (read-only; never modified)'
        $dlg.ShowNewFolderButton = $false
        if ($txtBase.Text -and (Test-Path -LiteralPath $txtBase.Text -PathType Container)) {
            $dlg.SelectedPath = $txtBase.Text
        }
        if ($dlg.ShowDialog() -eq [System.Windows.Forms.DialogResult]::OK) {
            $txtBase.Text = $dlg.SelectedPath
            & $validateBase
            & $savePreferences
        }
    })

    $btnOpenLocal.Add_Click({
        $null = New-Item -ItemType Directory -Force -Path (Join-Path $script:activeLocalModsDir 'scripts')
        $null = New-Item -ItemType Directory -Force -Path (Join-Path $script:activeLocalModsDir 'modloader')
        Start-Process explorer.exe -ArgumentList "`"$($script:activeLocalModsDir)`""
        & $refreshLocal
    })

    $btnRefreshLocal.Add_Click({ & $refreshLocal })

    $btnOpenInstance.Add_Click({
        if (Test-Path -LiteralPath $script:activeInstanceDir -PathType Container) {
            Start-Process explorer.exe -ArgumentList "`"$($script:activeInstanceDir)`""
        }
    })

    $runSync = {
        param([bool]$DoLaunch, [bool]$DoForceRebuild)
        if ($DoLaunch) {
            $runningGta = @(Get-Process -Name gta_sa -ErrorAction SilentlyContinue)
            if ($runningGta.Count -gt 0) {
                Focus-RunningGameWindow
                $pids = ($runningGta | ForEach-Object { $_.Id }) -join ', '
                $lblStatus.Text = "GTA San Andreas is already running (PID $pids)."
                Show-ErrorBox "GTA San Andreas is already running (PID $pids).`r`n`r`nSwitch to the open game window or close it before launching again (Mod Loader crashes if two GTA processes run at once)."
                return $false
            }
        }
        & $savePreferences
        $chosenMods = @(& $getCheckedIds)
        $argsList = [Collections.Generic.List[string]]::new()
        $argsList.Add('-BaseGame'); $argsList.Add($txtBase.Text)
        $argsList.Add('-PackDir'); $argsList.Add($script:activePackDir)
        $argsList.Add('-InstanceDir'); $argsList.Add($script:activeInstanceDir)
        $argsList.Add('-Mods'); $argsList.Add(($chosenMods -join ','))
        if ($chkLocal.Checked) {
            $argsList.Add('-LocalModsDir'); $argsList.Add($script:activeLocalModsDir)
        } else {
            $argsList.Add('-DisableLocalMods')
        }
        if ($DoForceRebuild) { $argsList.Add('-ForceRebuild') }

        $form.Cursor = [System.Windows.Forms.Cursors]::WaitCursor
        $btnPlay.Enabled = $false
        $btnRebuild.Enabled = $false
        $btnReset.Enabled = $false
        $lblStatus.Text = if ($DoLaunch) { 'Preparing game instance and launching GTA San Andreas...' } else { 'Rebuilding clean game instance...' }
        $form.Refresh()
        try {
            $result = Invoke-InstanceEngine $argsList.ToArray()
            if ($result.ExitCode -ne 0) {
                $errText = if ($result.StdErr) { $result.StdErr } else { $result.StdOut }
                $lblStatus.Text = 'Action failed.'
                Show-ErrorBox $errText
                return $false
            }
            if ($DoLaunch) {
                # Launch gta_sa.exe directly from the foreground GUI process so Windows grants foreground focus.
                Start-Process -FilePath (Join-Path $script:activeInstanceDir 'gta_sa.exe') -WorkingDirectory $script:activeInstanceDir -WindowStyle Normal
            }
            $firstLine = ($result.StdOut -split "`r?`n" | Select-Object -First 1)
            $lblStatus.Text = if ($DoLaunch) { "Launched! ($firstLine)" } else { $firstLine }
            return $true
        } finally {
            $form.Cursor = [System.Windows.Forms.Cursors]::Default
            & $refreshInstanceButtons
            & $refreshLocal
        }
    }

    $btnIso.Add_Click({
        try {
            if (!$script:manifest) { throw 'Select a co-op pack first.' }
            $installer = Join-Path $PSScriptRoot 'IsoInstaller.ps1'
            if (![IO.File]::Exists($installer) -or ![IO.File]::Exists((Join-Path $PSScriptRoot 'unshield.zip'))) {
                throw 'Extract the latest co-op pack ZIP to get the offline ISO installer.'
            }
            . $installer
            $installed = Show-DiscInstaller $form $script:activePackDir $script:activeInstanceDir
            if ($installed) {
                $txtBase.Text = $installed
                & $validateBase
                & $savePreferences
                if ($script:baseGameValid -and (& $runSync $false $false)) {
                    $lblStatus.Text = 'Installation complete. Click Play GTA SA to start.'
                }
            }
        } catch { Show-ErrorBox $_.Exception.Message }
    })

    $btnPlay.Add_Click({
        $ok = & $runSync $true $false
        if ($ok -and $chkCloseOnLaunch.Checked) {
            $form.Close()
        }
    })

    $btnRebuild.Add_Click({
        $null = & $runSync $false $true
    })

    $btnReset.Add_Click({
        $confirm = [System.Windows.Forms.MessageBox]::Show(
            "Reset the game instance folder '$($script:activeInstanceDir)'?`r`n`r`nYour original GTA San Andreas folder and local-mods/ will NOT be touched.",
            'Reset Game Instance',
            [System.Windows.Forms.MessageBoxButtons]::YesNo,
            [System.Windows.Forms.MessageBoxIcon]::Question
        )
        if ($confirm -ne [System.Windows.Forms.DialogResult]::Yes) { return }
        $form.Cursor = [System.Windows.Forms.Cursors]::WaitCursor
        $lblStatus.Text = 'Unlinking base folders and resetting game instance...'
        $form.Refresh()
        try {
            $result = Invoke-InstanceEngine @('-InstanceDir', $script:activeInstanceDir, '-Reset')
            if ($result.ExitCode -ne 0) {
                $errText = if ($result.StdErr) { $result.StdErr } else { $result.StdOut }
                Show-ErrorBox $errText
            } else {
                $lblStatus.Text = 'Game instance reset safely (original GTA folder untouched).'
            }
        } finally {
            $form.Cursor = [System.Windows.Forms.Cursors]::Default
            & $refreshInstanceButtons
        }
    })

    $btnClose.Add_Click({ $form.Close() })

    $script:updateWorker = $null
    $script:availableRelease = $null
    $script:installing = $false
    $script:restarting = $false
    $script:updateTimer = [Windows.Forms.Timer]::new()
    $updateTimer.Interval = 200
    $updateScript = Join-Path $PSScriptRoot 'Updater.ps1'
    $refreshUpdates = {
        $ownPack = $script:manifest -and $script:activePackDir -ieq $PSScriptRoot
        $btnUpdate.Enabled = $ownPack -and !$script:updateWorker
        foreach ($button in $assetButtons) { $button.Enabled = $script:canAddAssets -and !$script:updateWorker }
        $chkUpdates.Enabled = $ownPack -and !$script:installing
        $chkInstall.Enabled = $chkUpdates.Enabled -and $chkUpdates.Checked
        $btnUpdate.Text = if (!$ownPack) { 'Open pack launcher' }
            elseif ($script:availableRelease) { "Update to v$($script:availableRelease.Version)" }
            else { 'Check for updates' }
    }
    $chkUpdates.Add_CheckedChanged($refreshUpdates)
    $txtPack.Add_TextChanged({
        $script:availableRelease = $null
        [void]$form.BeginInvoke([Action]$refreshUpdates)
    })
    $btnNotes.Add_Click({
        $url = 'https://github.com/C-q9999IxxxxEsc/gta-sa-coop-pack/releases'
        if ($script:availableRelease) { $url += "/tag/pack-v$($script:availableRelease.Version)" }
        Start-Process $url
    })
    $setInstalling = {
        param($busy)
        $script:installing = $busy
        foreach ($control in @($grpPack,$grpBase,$grpMods,$grpLocal,$chkCloseOnLaunch,$btnPlay,$btnReset,$btnRebuild)) {
            $control.Enabled = !$busy
        }
        $btnClose.Text = if ($busy) { 'Cancel' } else { 'Close' }
        $btnClose.Enabled = $true
        $updateBar.Visible = $busy
        $lblStatus.Width = if ($busy) { 345 } else { 606 }
        if (!$busy) { & $refreshInstanceButtons }
        & $refreshUpdates
    }
    $startUpdate = {
        param([bool]$Startup, [switch]$Setup, [string]$Source)
        if (!$btnUpdate.Enabled) { return }
        if ($Setup -and !$script:canAddAssets) { return }
        $script:startupCheck = $Startup
        $script:updateState = [hashtable]::Synchronized(@{
            Percent = 0; Message = 'Starting download...'; Cancel = $false; Committing = $false
            Setup = [bool]$Setup; AssetSource = $Source
        })
        $release = if (!$Setup) { $script:availableRelease }
        $restart = "-NoProfile -STA -WindowStyle Hidden -ExecutionPolicy Bypass -File `"$PSScriptRoot\Launcher.ps1`""
        if ($script:explicitInstanceDir) { $restart += " -InstanceDir `"$script:activeInstanceDir`"" }
        if ($script:explicitLocalModsDir) { $restart += " -LocalModsDir `"$script:activeLocalModsDir`"" }
        if ($Setup -or $release) {
            & $savePreferences
            & $setInstalling $true
        }
        $btnBrowsePack.Enabled = $false
        $btnUpdate.Enabled = $false
        foreach ($button in $assetButtons) { $button.Enabled = $false }
        $btnUpdate.Text = if ($Setup) { 'Adding assets...' } elseif ($script:installing) { 'Updating...' } else { 'Checking...' }
        $script:updateWorker = [PowerShell]::Create()
        [void]$updateWorker.AddScript({
            param($Path, $Root, $Installed, $Release, $State, $Restart)
            $ErrorActionPreference = 'Stop'
            . $Path
            Invoke-PackUpdate $Root $Installed $Release $State $Restart
        }.ToString()).AddArgument($updateScript).AddArgument($PSScriptRoot).AddArgument($script:manifest.version).AddArgument(
            $release).AddArgument($script:updateState).AddArgument($restart)
        $script:updateTask = $updateWorker.BeginInvoke()
        $updateTimer.Start()
    }
    $updateTimer.Add_Tick({
        if ($script:installing) {
            $lblStatus.Text = $script:updateState.Message
            $updateBar.Value = [int]$script:updateState.Percent
            $btnClose.Enabled = !$script:updateState.Committing -and !$script:updateState.Cancel
        }
        if (!$script:updateTask.IsCompleted) { return }
        $updateTimer.Stop()
        $failure = $null
        try { $results = $script:updateWorker.EndInvoke($script:updateTask) }
        catch { $failure = $_.Exception.GetBaseException().Message }
        finally {
            $script:updateWorker.Dispose()
            $script:updateWorker = $null
            $btnBrowsePack.Enabled = $true
        }
        if ($script:installing -and !$failure) {
            if ($script:updateState.Setup) {
                $selected = @(& $getCheckedIds) + @($script:manifest.assetComponents)
                & $loadPack $PSScriptRoot $selected
                & $savePreferences
                & $setInstalling $false
                $lblStatus.Text = 'Assets installed. Click Play GTA SA to refresh your instance.'
                return
            }
            $script:installing = $false
            $script:restarting = $true
            $form.Close()
            return
        }
        if ($failure) {
            $manual = !$script:startupCheck -or $script:installing
            & $setInstalling $false
            $lblStatus.Text = if ($script:updateState.Setup) { 'Assets not installed. You can retry or play without them.' }
                elseif ($script:updateState.Cancel) { 'Update cancelled.' } else { "Update unavailable: $failure" }
            if ($manual -and !$script:updateState.Cancel) { Show-ErrorBox $failure }
            return
        }
        if ($results.Count -and $null -ne $results[0] -and $results[0].PSObject.Properties['Version']) {
            $script:availableRelease = $results[0]
            $lblStatus.Text = "v$($results[0].Version) available. Click Update to install and restart, or keep playing."
        } elseif (!$script:startupCheck) { $lblStatus.Text = 'Your pack is up to date.' }
        & $refreshUpdates
        if ($script:availableRelease -and $script:startupCheck -and $chkInstall.Enabled -and $chkInstall.Checked) {
            & $startUpdate $false
        }
    })
    $btnUpdate.Add_Click({ & $startUpdate $false })
    $btnAssetZip.Add_Click({
        $dlg = [Windows.Forms.OpenFileDialog]::new()
        $dlg.Title = 'Select the GTA SA Co-op Pack v0.5.2 full ZIP'
        $dlg.Filter = 'ZIP archives (*.zip)|*.zip'
        try {
            if ($dlg.ShowDialog() -eq 'OK') { & $startUpdate $false -Setup -Source $dlg.FileName }
        } finally { $dlg.Dispose() }
    })
    $btnAssetFolder.Add_Click({
        $dlg = [Windows.Forms.FolderBrowserDialog]::new()
        $dlg.Description = 'Select an extracted full co-op pack or its payload folder'
        $dlg.ShowNewFolderButton = $false
        try {
            if ($dlg.ShowDialog() -eq 'OK') { & $startUpdate $false -Setup -Source $dlg.SelectedPath }
        } finally { $dlg.Dispose() }
    })
    $btnAssetDownload.Add_Click({ & $startUpdate $false -Setup })
    $form.Add_Shown({
        & $refreshUpdates
        if ($chkUpdates.Checked) { & $startUpdate $true }
    })
    $form.Add_FormClosing({
        param($sender, $eventArgs)
        if ($script:installing) {
            if (!$script:updateState.Committing) { $script:updateState.Cancel = $true }
            $eventArgs.Cancel = $true
            return
        }
        $updateTimer.Stop()
        if ($script:updateWorker) { [void]$script:updateWorker.BeginStop($null, $null) }
        if (!$script:restarting) { & $savePreferences }
    })

    $initialIds = if ($rememberedPack -and $script:activePackDir -and ($rememberedPack.TrimEnd('\') -ieq $script:activePackDir.TrimEnd('\'))) {
        $script:savedSelectedIds
    } else { @() }
    & $loadPack $script:activePackDir $initialIds

    [void]$form.ShowDialog()
} catch {
    Show-ErrorBox $_.Exception.Message
    exit 1
}
