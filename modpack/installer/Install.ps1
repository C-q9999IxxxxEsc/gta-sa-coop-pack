#requires -Version 5.1
[CmdletBinding()]
param(
    [string]$GamePath,
    [switch]$CheckOnly,
    [switch]$Uninstall,
    [string[]]$Mods,
    [string[]]$EnableMods,
    [string[]]$DisableMods,
    [switch]$AllMods,
    [switch]$NonInteractive,
    [switch]$Interactive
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

function Get-ManifestComponents($Manifest) {
    $hasComponents = $null -ne $Manifest.PSObject.Properties['components'] -and $Manifest.components
    if (!$hasComponents) {
        return @(
            [pscustomobject]@{
                id = 'core'
                name = $Manifest.name
                description = 'Core modpack files.'
                category = 'core'
                required = $true
                defaultEnabled = $true
                dependsOn = @()
            }
        )
    }
    $list = [Collections.Generic.List[object]]::new()
    $seen = @{}
    foreach ($comp in @($Manifest.components)) {
        if (!$comp.id) { throw 'Manifest component is missing id.' }
        if ($seen.ContainsKey($comp.id)) { throw "Duplicate manifest component: $($comp.id)" }
        $seen[$comp.id] = $true
        $deps = @()
        if ($null -ne $comp.PSObject.Properties['dependsOn'] -and $comp.dependsOn) {
            $deps = @($comp.dependsOn)
        }
        $desc = ''
        if ($null -ne $comp.PSObject.Properties['description'] -and $comp.description) {
            $desc = [string]$comp.description
        }
        $cat = 'mods'
        if ($null -ne $comp.PSObject.Properties['category'] -and $comp.category) {
            $cat = [string]$comp.category
        }
        $list.Add([pscustomobject]@{
            id = [string]$comp.id
            name = [string]$comp.name
            description = $desc
            category = $cat
            required = [bool]$comp.required
            defaultEnabled = [bool]$comp.defaultEnabled
            dependsOn = $deps
        })
    }
    foreach ($comp in $list) {
        foreach ($dep in $comp.dependsOn) {
            if (!$seen.ContainsKey($dep)) {
                throw "Component '$($comp.id)' depends on unknown component '$dep'."
            }
        }
    }
    return @($list.ToArray())
}

function Get-EntryComponent($Entry) {
    if ($null -ne $Entry.PSObject.Properties['component'] -and $Entry.component) {
        return [string]$Entry.component
    }
    return 'core'
}

function Get-EntryPreserve($Entry) {
    if ($null -ne $Entry.PSObject.Properties['preserveExisting']) {
        return [bool]$Entry.preserveExisting
    }
    return ($Entry.path -in @('coop/coop.ini', 'modloader/modloader.ini'))
}

function Resolve-ComponentSelection {
    param(
        [object[]]$Components,
        [string[]]$BaseIds,
        [string[]]$ExplicitMods,
        [string[]]$ExplicitEnable,
        [string[]]$ExplicitDisable,
        [switch]$SelectAll
    )

    $Components = @($Components)
    $BaseIds = @($BaseIds)
    $ExplicitMods = @($ExplicitMods)
    $ExplicitEnable = @($ExplicitEnable)
    $ExplicitDisable = @($ExplicitDisable)
    $byId = @{}
    foreach ($c in $Components) { $byId[$c.id] = $c }

    foreach ($id in $ExplicitMods) {
        if (!$byId.ContainsKey($id)) {
            throw "Unknown mod '$id'. Available: $(($Components | ForEach-Object { $_.id }) -join ', ')"
        }
    }
    foreach ($id in $ExplicitEnable) {
        if (!$byId.ContainsKey($id)) {
            throw "Unknown mod '$id'. Available: $(($Components | ForEach-Object { $_.id }) -join ', ')"
        }
    }
    foreach ($id in $ExplicitDisable) {
        if (!$byId.ContainsKey($id)) {
            throw "Unknown mod '$id'. Available: $(($Components | ForEach-Object { $_.id }) -join ', ')"
        }
    }

    $selected = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    if ($SelectAll) {
        foreach ($c in $Components) { [void]$selected.Add($c.id) }
    } elseif (@($ExplicitMods).Count -gt 0) {
        foreach ($id in $ExplicitMods) { [void]$selected.Add($id) }
    } elseif (@($BaseIds).Count -gt 0) {
        foreach ($id in $BaseIds) {
            if ($byId.ContainsKey($id)) { [void]$selected.Add($id) }
        }
    } else {
        foreach ($c in $Components) {
            if ($c.defaultEnabled -or $c.required) { [void]$selected.Add($c.id) }
        }
    }

    foreach ($c in $Components) {
        if ($c.required) { [void]$selected.Add($c.id) }
    }

    foreach ($id in $ExplicitEnable) { [void]$selected.Add($id) }

    $pinned = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    foreach ($id in $ExplicitMods) { [void]$pinned.Add($id) }
    foreach ($id in $ExplicitEnable) { [void]$pinned.Add($id) }

    $disabled = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    foreach ($id in $ExplicitDisable) {
        if ($byId[$id].required) {
            throw "Cannot disable required component: $id"
        }
        if ($pinned.Contains($id)) {
            throw "Component '$id' was both enabled and disabled."
        }
        [void]$disabled.Add($id)
    }

    $autoDisabled = [Collections.Generic.List[string]]::new()
    if ($disabled.Count -gt 0) {
        foreach ($id in $disabled) { [void]$selected.Remove($id) }
        $changed = $true
        while ($changed) {
            $changed = $false
            foreach ($id in @($selected)) {
                $missing = @($byId[$id].dependsOn | Where-Object { !$selected.Contains($_) })
                if ($missing.Count -gt 0) {
                    if ($pinned.Contains($id) -or $byId[$id].required) {
                        throw "Cannot disable $($missing -join ', ') because '$id' depends on it."
                    }
                    [void]$selected.Remove($id)
                    $autoDisabled.Add($id)
                    $changed = $true
                }
            }
        }
    }

    $autoEnabled = [Collections.Generic.List[string]]::new()
    $changed = $true
    while ($changed) {
        $changed = $false
        foreach ($id in @($selected)) {
            foreach ($dep in $byId[$id].dependsOn) {
                if ($disabled.Contains($dep)) {
                    throw "Cannot disable '$dep' because '$id' depends on it."
                }
                if (!$selected.Contains($dep)) {
                    [void]$selected.Add($dep)
                    $autoEnabled.Add($dep)
                    $changed = $true
                }
            }
        }
    }

    $ordered = @($Components | Where-Object { $selected.Contains($_.id) } | ForEach-Object { $_.id })
    return [pscustomobject]@{
        Selected = $ordered
        AutoEnabled = @($autoEnabled | Select-Object -Unique)
        AutoDisabled = @($autoDisabled | Select-Object -Unique)
    }
}

function Show-ModSelectionDialog {
    param(
        [object[]]$Components,
        [string[]]$InitialSelected,
        [string]$PackTitle,
        [bool]$IsUpdate
    )

    Add-Type -AssemblyName System.Windows.Forms
    Add-Type -AssemblyName System.Drawing

    $Components = @($Components)
    $InitialSelected = @($InitialSelected)
    $byId = @{}
    $indexById = @{}
    for ($i = 0; $i -lt @($Components).Count; $i++) {
        $byId[$Components[$i].id] = $Components[$i]
        $indexById[$Components[$i].id] = $i
    }

    $form = New-Object System.Windows.Forms.Form
    $form.Text = if ($IsUpdate) { "$PackTitle - Configure / Update Mods" } else { "$PackTitle - Select Mods" }
    $form.Size = New-Object System.Drawing.Size(560, 470)
    $form.StartPosition = 'CenterScreen'
    $form.FormBorderStyle = 'FixedDialog'
    $form.MaximizeBox = $false
    $form.MinimizeBox = $false

    $header = New-Object System.Windows.Forms.Label
    $header.Location = New-Object System.Drawing.Point(14, 12)
    $header.Size = New-Object System.Drawing.Size(520, 32)
    $header.Text = if ($IsUpdate) {
        'Check the mods you want enabled. Unchecked optional mods will be removed cleanly.'
    } else {
        'Choose which mods to install. Dependencies are automatically managed.'
    }
    $form.Controls.Add($header)

    $list = New-Object System.Windows.Forms.CheckedListBox
    $list.Location = New-Object System.Drawing.Point(14, 48)
    $list.Size = New-Object System.Drawing.Size(518, 225)
    $list.CheckOnClick = $true

    $initialSet = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    foreach ($id in $InitialSelected) { [void]$initialSet.Add($id) }

    foreach ($c in $Components) {
        $label = if ($c.required) { "$($c.name)  [Required]" } else { "$($c.name)  ($($c.id))" }
        $isChecked = $c.required -or $initialSet.Contains($c.id)
        [void]$list.Items.Add($label, $isChecked)
    }
    $form.Controls.Add($list)

    $descBox = New-Object System.Windows.Forms.Label
    $descBox.Location = New-Object System.Drawing.Point(14, 282)
    $descBox.Size = New-Object System.Drawing.Size(518, 52)
    $descBox.BorderStyle = 'FixedSingle'
    $descBox.Padding = New-Object System.Windows.Forms.Padding(6)
    $descBox.Text = 'Click a mod to view its description and dependencies.'
    $form.Controls.Add($descBox)

    $statusLabel = New-Object System.Windows.Forms.Label
    $statusLabel.Location = New-Object System.Drawing.Point(14, 340)
    $statusLabel.Size = New-Object System.Drawing.Size(518, 22)
    $statusLabel.ForeColor = [System.Drawing.Color]::DarkSlateGray
    $statusLabel.Text = ''
    $form.Controls.Add($statusLabel)

    $script:suppressCheck = $false

    $updateDescription = {
        $idx = $list.SelectedIndex
        if ($idx -ge 0 -and $idx -lt $Components.Count) {
            $c = $Components[$idx]
            $depText = if (@($c.dependsOn).Count -gt 0) { "Requires: $(@($c.dependsOn) -join ', ')" } else { 'No extra dependencies.' }
            $descBox.Text = "$($c.description)`r`n$depText"
        }
    }
    $list.Add_SelectedIndexChanged($updateDescription)

    $list.Add_ItemCheck({
        param($sender, $e)
        if ($script:suppressCheck) { return }
        $comp = $Components[$e.Index]
        if ($comp.required -and $e.NewValue -eq [System.Windows.Forms.CheckState]::Unchecked) {
            $e.NewValue = [System.Windows.Forms.CheckState]::Checked
            $statusLabel.Text = "$($comp.name) is required and cannot be disabled."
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
                    $depIdx = $indexById[$depId]
                    if (!$list.GetItemChecked($depIdx)) {
                        $list.SetItemChecked($depIdx, $true)
                        $added.Add($depId)
                    }
                    foreach ($nextDep in $byId[$depId].dependsOn) { $queue.Enqueue($nextDep) }
                }
                if ($added.Count -gt 0) {
                    $statusLabel.Text = "Auto-enabled required dependencies: $(($added | Select-Object -Unique) -join ', ')"
                } else {
                    $statusLabel.Text = ''
                }
            } else {
                $removed = [Collections.Generic.List[string]]::new()
                $removedIds = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
                [void]$removedIds.Add($comp.id)
                $changed = $true
                while ($changed) {
                    $changed = $false
                    for ($j = 0; $j -lt $Components.Count; $j++) {
                        $cand = $Components[$j]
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
                if ($removed.Count -gt 0) {
                    $statusLabel.Text = "Auto-disabled dependent mods: $($removed -join ', ')"
                } else {
                    $statusLabel.Text = ''
                }
            }
        } finally {
            $script:suppressCheck = $false
        }
    })

    $btnDefaults = New-Object System.Windows.Forms.Button
    $btnDefaults.Location = New-Object System.Drawing.Point(14, 376)
    $btnDefaults.Size = New-Object System.Drawing.Size(85, 30)
    $btnDefaults.Text = 'Defaults'
    $btnDefaults.Add_Click({
        $script:suppressCheck = $true
        try {
            for ($i = 0; $i -lt $Components.Count; $i++) {
                $list.SetItemChecked($i, ($Components[$i].required -or $Components[$i].defaultEnabled))
            }
            $statusLabel.Text = 'Restored default mod selection.'
        } finally { $script:suppressCheck = $false }
    })
    $form.Controls.Add($btnDefaults)

    $btnAll = New-Object System.Windows.Forms.Button
    $btnAll.Location = New-Object System.Drawing.Point(106, 376)
    $btnAll.Size = New-Object System.Drawing.Size(85, 30)
    $btnAll.Text = 'Select All'
    $btnAll.Add_Click({
        $script:suppressCheck = $true
        try {
            for ($i = 0; $i -lt $Components.Count; $i++) { $list.SetItemChecked($i, $true) }
            $statusLabel.Text = 'All mods selected.'
        } finally { $script:suppressCheck = $false }
    })
    $form.Controls.Add($btnAll)

    $btnMinimal = New-Object System.Windows.Forms.Button
    $btnMinimal.Location = New-Object System.Drawing.Point(198, 376)
    $btnMinimal.Size = New-Object System.Drawing.Size(96, 30)
    $btnMinimal.Text = 'Core Only'
    $btnMinimal.Add_Click({
        $script:suppressCheck = $true
        try {
            for ($i = 0; $i -lt $Components.Count; $i++) { $list.SetItemChecked($i, [bool]$Components[$i].required) }
            $statusLabel.Text = 'Selected core components only.'
        } finally { $script:suppressCheck = $false }
    })
    $form.Controls.Add($btnMinimal)

    $btnOk = New-Object System.Windows.Forms.Button
    $btnOk.Location = New-Object System.Drawing.Point(346, 376)
    $btnOk.Size = New-Object System.Drawing.Size(90, 30)
    $btnOk.Text = if ($IsUpdate) { 'Apply' } else { 'Install' }
    $btnOk.DialogResult = [System.Windows.Forms.DialogResult]::OK
    $form.AcceptButton = $btnOk
    $form.Controls.Add($btnOk)

    $btnCancel = New-Object System.Windows.Forms.Button
    $btnCancel.Location = New-Object System.Drawing.Point(442, 376)
    $btnCancel.Size = New-Object System.Drawing.Size(90, 30)
    $btnCancel.Text = 'Cancel'
    $btnCancel.DialogResult = [System.Windows.Forms.DialogResult]::Cancel
    $form.CancelButton = $btnCancel
    $form.Controls.Add($btnCancel)

    if ($list.Items.Count -gt 0) {
        $list.SelectedIndex = 0
        & $updateDescription
    }

    if ($form.ShowDialog() -ne [System.Windows.Forms.DialogResult]::OK) {
        return $null
    }
    $chosen = [Collections.Generic.List[string]]::new()
    for ($i = 0; $i -lt $Components.Count; $i++) {
        if ($list.GetItemChecked($i)) { $chosen.Add($Components[$i].id) }
    }
    return @($chosen.ToArray())
}

function Request-WriteAccess([string[]]$ResolvedMods) {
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
        $arguments = '-NoProfile -STA -ExecutionPolicy Bypass -File "{0}" -GamePath "{1}" -NonInteractive' -f $PSCommandPath, $script:GamePath
        if ($script:Uninstall) {
            $arguments += ' -Uninstall'
        } elseif (@($ResolvedMods).Count -gt 0) {
            $arguments += ' -Mods "{0}"' -f ($ResolvedMods -join ',')
        }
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
            if ($KeepModified -and $entry.installedHash -and (Get-Sha $target) -ne $entry.installedHash) {
                $saved = Get-ChildPath $Transaction ("modified/" + $entry.path)
                $null = New-Item -ItemType Directory -Force -Path (Split-Path -Parent $saved)
                Copy-Item -LiteralPath $target -Destination $saved
            }
        }
        if ($entry.existed) {
            $null = New-Item -ItemType Directory -Force -Path (Split-Path -Parent $target)
            Copy-Item -LiteralPath (Get-ChildPath $Transaction $entry.backup) -Destination $target -Force
        } elseif (Test-Path -LiteralPath $target -PathType Leaf) {
            Remove-Item -LiteralPath $target -Force
        }
    }
}

function Restore-RollbackSnapshot($SnapshotEntries, [string]$Transaction) {
    $items = @($SnapshotEntries)
    [array]::Reverse($items)
    foreach ($item in $items) {
        $target = Get-ChildPath $script:GamePath $item.path
        if ($item.existed) {
            $src = Get-ChildPath $Transaction $item.backup
            $null = New-Item -ItemType Directory -Force -Path (Split-Path -Parent $target)
            Copy-Item -LiteralPath $src -Destination $target -Force
        } elseif (Test-Path -LiteralPath $target -PathType Leaf) {
            Remove-Item -LiteralPath $target -Force
        }
    }
}

try {
    if ($CheckOnly -and $Uninstall) { throw 'Choose either -CheckOnly or -Uninstall.' }
    $explicitMods = @(Split-IdList $Mods)
    $explicitEnable = @(Split-IdList $EnableMods)
    $explicitDisable = @(Split-IdList $DisableMods)
    $hadGamePathArg = [bool]$GamePath
    $hasCliSelection = $AllMods -or (@($explicitMods).Count -gt 0) -or (@($explicitEnable).Count -gt 0) -or (@($explicitDisable).Count -gt 0)

    if (!$GamePath) {
        if ($NonInteractive) { throw 'Specify -GamePath when running with -NonInteractive.' }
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

    $oldTransaction = $null
    $oldReceipt = $null
    $oldReceiptByPath = @{}
    if (Test-Path -LiteralPath $activeFile) {
        $active = Get-Content -LiteralPath $activeFile -Raw | ConvertFrom-Json
        $oldTransaction = Get-ChildPath $state ("transactions/" + $active.transaction)
        $oldReceiptPath = Get-ChildPath $oldTransaction 'receipt.json'
        $oldReceipt = Get-Content -LiteralPath $oldReceiptPath -Raw | ConvertFrom-Json
        if ($oldReceipt.gamePath -ne $GamePath) { throw 'The installation receipt belongs to a different game path.' }
        if ($Uninstall) {
            Request-WriteAccess @()
            Restore-Transaction $oldReceipt $oldTransaction $true
            $oldReceipt.status = 'uninstalled'
            Write-Json $oldReceiptPath $oldReceipt
            Remove-Item -LiteralPath $activeFile
            Write-Host "Restored the original installation. Backups and any modified files: $oldTransaction"
            exit 0
        }
        if ($oldReceipt.status -ne 'installed') {
            throw 'An interrupted installation needs recovery. Run Uninstall.cmd with this same game folder.'
        }
        foreach ($entry in @($oldReceipt.entries)) {
            $oldReceiptByPath[$entry.path] = $entry
        }
    } elseif ($Uninstall) {
        throw 'No modpack installation receipt was found in that game folder.'
    }

    $manifestPath = Join-Path $PSScriptRoot 'manifest.json'
    $manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
    if ($manifest.schemaVersion -notin @(1, 2)) { throw 'Unsupported package manifest version.' }
    $manifestHash = Get-Sha $manifestPath
    $components = @(Get-ManifestComponents $manifest)
    $componentById = @{}
    foreach ($c in $components) { $componentById[$c.id] = $c }

    if ((Get-Sha "$GamePath\gta_sa.exe") -ne $manifest.executableSha256) {
        throw 'Unsupported GTA executable. This release requires the audited GTA SA 1.0 US layout and checksum. See START-HERE.md. No game files were changed.'
    }
    if (!(Test-Path -LiteralPath "$GamePath\models\gta3.img" -PathType Leaf)) {
        throw 'Base game files are missing (models/gta3.img). Install GTA first.'
    }

    # Determine initial/base selection for updates vs fresh installs.
    $prevSelected = @()
    if ($oldReceipt) {
        if ($null -ne $oldReceipt.PSObject.Properties['selectedComponents'] -and $oldReceipt.selectedComponents) {
            $prevSelected = @($oldReceipt.selectedComponents | Where-Object { $componentById.ContainsKey($_) })
        } else {
            # Legacy v1 receipt: all components present in manifest were installed.
            $prevSelected = @($components | ForEach-Object { $_.id })
        }
    }

    # Show interactive mod checkbox picker when launched via Setup.cmd (no -GamePath) or -Interactive.
    $shouldPromptMods = (!$NonInteractive) -and (!$CheckOnly) -and (($Interactive) -or (!$hadGamePathArg -and !$hasCliSelection))
    if ($shouldPromptMods -and @($components).Count -gt 1) {
        $initialForUi = if ($oldReceipt) {
            $prevSelected
        } else {
            @($components | Where-Object { $_.defaultEnabled -or $_.required } | ForEach-Object { $_.id })
        }
        $picked = Show-ModSelectionDialog -Components $components -InitialSelected $initialForUi -PackTitle $manifest.name -IsUpdate ([bool]$oldReceipt)
        if ($null -eq $picked) { exit 0 }
        $explicitMods = @($picked)
        $explicitEnable = @()
        $explicitDisable = @()
        $AllMods = $false
    }

    $selection = Resolve-ComponentSelection -Components $components -BaseIds $prevSelected -ExplicitMods $explicitMods -ExplicitEnable $explicitEnable -ExplicitDisable $explicitDisable -SelectAll:$AllMods
    $selectedComponents = @($selection.Selected)
    $selectedSet = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    foreach ($cid in $selectedComponents) { [void]$selectedSet.Add($cid) }

    if (@($selection.AutoEnabled).Count -gt 0) {
        Write-Host "Auto-enabled required dependencies: $(@($selection.AutoEnabled) -join ', ')"
    }
    if (@($selection.AutoDisabled).Count -gt 0) {
        Write-Host "Auto-disabled dependent mods: $(@($selection.AutoDisabled) -join ', ')"
    }

    # If exact same manifest & component selection are already installed, verify integrity and exit cleanly.
    if ($oldReceipt -and $oldReceipt.manifestHash -eq $manifestHash) {
        $sameSelection = (($prevSelected | Sort-Object) -join ',') -eq (($selectedComponents | Sort-Object) -join ',')
        if ($sameSelection) {
            foreach ($entry in @($oldReceipt.entries)) {
                if (Get-EntryPreserve $entry) { continue }
                $target = Get-ChildPath $GamePath $entry.path
                if (!(Test-Path -LiteralPath $target -PathType Leaf) -or (Get-Sha $target) -ne $entry.installedHash) {
                    throw "Installed file changed: $($entry.path). Run Uninstall.cmd or reinstall to repair."
                }
            }
            Write-Host 'This exact modpack build is already installed. No files changed.'
            exit 0
        }
    }

    # Validate the entire manifest payload (all selected files + structural safety of every manifest entry).
    $payload = Join-Path $PSScriptRoot 'payload'
    $known = @{}
    $selectedKnown = @{}
    $pluginPaths = @{}
    $selectedEntries = [Collections.Generic.List[object]]::new()
    foreach ($entry in @($manifest.files)) {
        $compId = Get-EntryComponent $entry
        if (!$componentById.ContainsKey($compId)) {
            throw "Manifest file '$($entry.path)' references unknown component '$compId'."
        }
        $source = Get-ChildPath $payload $entry.path
        $target = Get-ChildPath $GamePath $entry.path
        if ($known.ContainsKey($entry.path)) { throw "Duplicate manifest entry: $($entry.path)" }
        if ($entry.path -match '^(gta_sa\.exe|vorbisHooked\.dll|\.gta-sa-coop-pack)(/|$)|^(models|data|audio|anim|movies|text)/') {
            throw "Package attempts to replace base game/state files: $($entry.path)"
        }
        $known[$entry.path] = $entry
        if ($selectedSet.Contains($compId)) {
            if (!(Test-Path -LiteralPath $source -PathType Leaf) -or
                (Get-Item -LiteralPath $source).Length -ne $entry.size -or (Get-Sha $source) -ne $entry.sha256) {
                throw "Package is incomplete or damaged: $($entry.path)"
            }
            if ((Test-Path -LiteralPath $target) -and !(Test-Path -LiteralPath $target -PathType Leaf)) {
                throw "A directory occupies an installation file path: $target"
            }
            $selectedKnown[$entry.path] = $entry
            $selectedEntries.Add($entry)
            if ($entry.path.EndsWith('.asi', [StringComparison]::OrdinalIgnoreCase)) {
                $pluginPaths[[IO.Path]::GetFileName($entry.path)] = $entry.path
            }
        }
    }

    # Redirected configuration can override what we put in Program Files.
    if ($env:LOCALAPPDATA -and $GamePath -match '^[A-Za-z]:\\') {
        $virtualRoot = Join-Path (Join-Path $env:LOCALAPPDATA 'VirtualStore') $GamePath.Substring(3)
        if (Test-Path -LiteralPath $virtualRoot) {
            $redirected = @(Get-ChildItem -LiteralPath $virtualRoot -Recurse -File | Where-Object {
                $relative = $_.FullName.Substring($virtualRoot.Length + 1).Replace('\', '/')
                $selectedKnown.ContainsKey($relative) -or $_.Extension -in @('.asi', '.dll')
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
        if ($oldReceiptByPath.ContainsKey($relative)) { continue }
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
    $allowedVorbisHashes = @($original)
    if ($selectedKnown.ContainsKey('vorbisFile.dll')) { $allowedVorbisHashes += $selectedKnown['vorbisFile.dll'].sha256 }
    if ($oldReceiptByPath.ContainsKey('vorbisFile.dll')) { $allowedVorbisHashes += $oldReceiptByPath['vorbisFile.dll'].installedHash }
    if ($vorbisHash -notin $allowedVorbisHashes) {
        throw 'A different ASI loader is already installed as vorbisFile.dll. Use a clean game copy for this pack.'
    }
    if (Test-Path -LiteralPath $hooked) {
        if ((Get-Sha $hooked) -ne $original) { throw 'vorbisHooked.dll is not the expected original audio library.' }
    } elseif ($vorbisHash -ne $original) {
        throw 'The ASI loader is present but its original vorbisHooked.dll is missing.'
    }

    # Verify all existing original backups before planning an in-place update.
    if ($oldReceipt) {
        foreach ($entry in @($oldReceipt.entries)) {
            $null = Get-ChildPath $GamePath $entry.path
            if ($entry.existed) {
                $oldBackup = Get-ChildPath $oldTransaction $entry.backup
                if (!(Test-Path -LiteralPath $oldBackup -PathType Leaf) -or (Get-Sha $oldBackup) -ne $entry.originalHash) {
                    throw "Existing backup is missing or damaged: $($entry.path). Recovery directory: $oldTransaction"
                }
            }
        }
    }

    # Build operation plan: removals (from disabled mods or obsolete files) + installs/updates.
    $removals = [Collections.Generic.List[object]]::new()
    if ($oldReceipt) {
        foreach ($oldEntry in @($oldReceipt.entries)) {
            if ($oldEntry.path -eq 'vorbisHooked.dll') { continue }
            if (!$selectedKnown.ContainsKey($oldEntry.path)) {
                $removals.Add($oldEntry)
            }
        }
    }

    $installActions = [Collections.Generic.List[object]]::new()
    $managedTargets = [Collections.Generic.List[object]]::new()

    if (!(Test-Path -LiteralPath $hooked)) {
        $installActions.Add([pscustomobject]@{
            path = 'vorbisHooked.dll'; source = $vorbis; hash = $original; component = 'core'; preserveExisting = $false; needsCopy = $true
        })
        $managedTargets.Add([pscustomobject]@{
            path = 'vorbisHooked.dll'; hash = $original; component = 'core'; preserveExisting = $false
        })
    } elseif ($oldReceiptByPath.ContainsKey('vorbisHooked.dll')) {
        $managedTargets.Add([pscustomobject]@{
            path = 'vorbisHooked.dll'; hash = $original; component = 'core'; preserveExisting = $false
        })
    }

    foreach ($entry in $selectedEntries) {
        $target = Get-ChildPath $GamePath $entry.path
        $preserve = Get-EntryPreserve $entry
        $compId = Get-EntryComponent $entry
        $targetExists = Test-Path -LiteralPath $target -PathType Leaf
        if ($preserve -and $targetExists) {
            if ($oldReceiptByPath.ContainsKey($entry.path)) {
                $managedTargets.Add([pscustomobject]@{
                    path = $entry.path
                    hash = $oldReceiptByPath[$entry.path].installedHash
                    component = $compId
                    preserveExisting = $true
                })
            }
            continue
        }
        $needsCopy = (!$targetExists) -or ((Get-Sha $target) -ne $entry.sha256)
        $installActions.Add([pscustomobject]@{
            path = $entry.path
            source = (Get-ChildPath $payload $entry.path)
            hash = $entry.sha256
            component = $compId
            preserveExisting = $preserve
            needsCopy = $needsCopy
        })
        $managedTargets.Add([pscustomobject]@{
            path = $entry.path
            hash = $entry.sha256
            component = $compId
            preserveExisting = $preserve
        })
    }

    $copyCount = @($installActions | Where-Object { $_.needsCopy }).Count
    if ($CheckOnly) {
        $modeLabel = if ($oldReceipt) { 'In-place update' } else { 'Fresh install' }
        Write-Host "Preflight passed ($modeLabel): $($manifest.name) $($manifest.version), build $($manifest.buildId). Mods: $($selectedComponents -join ', '). $copyCount file write(s), $($removals.Count) removal(s). No files changed."
        exit 0
    }

    # Ask Windows for elevation only when this selected directory is not writable.
    Request-WriteAccess $selectedComponents

    $id = [guid]::NewGuid().ToString('N')
    $transaction = Get-ChildPath $state ("transactions/" + $id)
    $null = New-Item -ItemType Directory -Force -Path (Join-Path $transaction 'backups')
    $null = New-Item -ItemType Directory -Force -Path (Join-Path $transaction 'rollback')
    $receiptPath = Join-Path $transaction 'receipt.json'

    # 1. Build consolidated pre-modpack baseline backups for the new receipt.
    $receiptEntries = [Collections.Generic.List[object]]::new()
    foreach ($item in $managedTargets) {
        $target = Get-ChildPath $GamePath $item.path
        $backup = 'backups/' + $receiptEntries.Count.ToString()
        $backupPath = Get-ChildPath $transaction $backup
        $existed = $false
        $originalHash = $null

        if ($oldReceiptByPath.ContainsKey($item.path)) {
            $prev = $oldReceiptByPath[$item.path]
            $existed = [bool]$prev.existed
            $originalHash = $prev.originalHash
            if ($existed) {
                $prevBackup = Get-ChildPath $oldTransaction $prev.backup
                Copy-Item -LiteralPath $prevBackup -Destination $backupPath
                if ((Get-Sha $backupPath) -ne $originalHash) { throw "Baseline backup carry-forward failed: $($item.path)" }
            }
        } else {
            $existed = Test-Path -LiteralPath $target -PathType Leaf
            if ($existed) {
                $originalHash = Get-Sha $target
                Copy-Item -LiteralPath $target -Destination $backupPath
                if ((Get-Sha $backupPath) -ne $originalHash) { throw "Backup verification failed: $($item.path)" }
            }
        }
        $receiptEntries.Add([pscustomobject]@{
            path = $item.path
            component = $item.component
            preserveExisting = [bool]$item.preserveExisting
            existed = $existed
            backup = $backup
            originalHash = $originalHash
            installedHash = $item.hash
        })
    }

    # 2. Capture exact pre-operation rollback snapshot for every file we will modify or remove.
    $rollbackEntries = [Collections.Generic.List[object]]::new()
    $touchedPaths = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    foreach ($rem in $removals) { [void]$touchedPaths.Add($rem.path) }
    foreach ($act in $installActions) {
        if ($act.needsCopy) { [void]$touchedPaths.Add($act.path) }
    }
    foreach ($relPath in $touchedPaths) {
        $target = Get-ChildPath $GamePath $relPath
        $existedNow = Test-Path -LiteralPath $target -PathType Leaf
        $rbRel = 'rollback/' + $rollbackEntries.Count.ToString()
        if ($existedNow) {
            Copy-Item -LiteralPath $target -Destination (Get-ChildPath $transaction $rbRel)
        }
        $rollbackEntries.Add([pscustomobject]@{
            path = $relPath
            existed = $existedNow
            backup = $rbRel
        })
    }

    $receipt = [pscustomobject]@{
        schemaVersion = 2
        gamePath = $GamePath
        version = $manifest.version
        manifestHash = $manifestHash
        selectedComponents = @($selectedComponents)
        status = 'installing'
        entries = @($receiptEntries.ToArray())
    }
    Write-Json $receiptPath $receipt
    if (!$oldReceipt) {
        Write-Json $activeFile @{ transaction = $id }
    }

    try {
        Assert-GameClosed
        # Remove files from unchecked/removed components (preserving user-modified files in transaction/modified/).
        foreach ($rem in $removals) {
            $target = Get-ChildPath $GamePath $rem.path
            if (Test-Path -LiteralPath $target -PathType Leaf) {
                if ($rem.installedHash -and (Get-Sha $target) -ne $rem.installedHash) {
                    $saved = Get-ChildPath $transaction ("modified/" + $rem.path)
                    $null = New-Item -ItemType Directory -Force -Path (Split-Path -Parent $saved)
                    Copy-Item -LiteralPath $target -Destination $saved
                }
            }
            if ($rem.existed) {
                $origBackup = Get-ChildPath $oldTransaction $rem.backup
                $null = New-Item -ItemType Directory -Force -Path (Split-Path -Parent $target)
                Copy-Item -LiteralPath $origBackup -Destination $target -Force
            } elseif (Test-Path -LiteralPath $target -PathType Leaf) {
                Remove-Item -LiteralPath $target -Force
            }
        }
        # Copy only added or changed files.
        foreach ($action in $installActions) {
            if (!$action.needsCopy) { continue }
            $target = Get-ChildPath $GamePath $action.path
            $null = New-Item -ItemType Directory -Force -Path (Split-Path -Parent $target)
            Copy-Item -LiteralPath $action.source -Destination $target -Force
            if ((Get-Sha $target) -ne $action.hash) { throw "Installed checksum mismatch: $($action.path)" }
        }
        $receipt.status = 'installed'
        Write-Json $receiptPath $receipt
        Write-Json $activeFile @{ transaction = $id }
    } catch {
        $failure = $_
        Restore-RollbackSnapshot $rollbackEntries $transaction
        $receipt.status = 'rolled-back'
        Write-Json $receiptPath $receipt
        if (!$oldReceipt -and (Test-Path -LiteralPath $activeFile)) {
            Remove-Item -LiteralPath $activeFile
        }
        throw "Installation failed and original files were restored: $failure"
    }

    $verb = if ($oldReceipt) { 'Updated' } else { 'Installed' }
    Write-Host "$verb $($manifest.name) $($manifest.version) [$($manifest.buildId)]."
    Write-Host "Enabled mods ($(@($selectedComponents).Count)): $($selectedComponents -join ', ')"
    if ($removals.Count -gt 0) {
        Write-Host "Removed $($removals.Count) file(s) from disabled mods."
    }
    Write-Host "Launch: $GamePath\Play-Modpack.cmd"
    Write-Host "Rollback receipt: $receiptPath"
} catch {
    [Console]::Error.WriteLine("ERROR: $($_.Exception.Message)")
    exit 1
}
