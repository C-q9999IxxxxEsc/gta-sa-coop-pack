# Offline importer for one audited UDF/InstallShield 10.5 layout. Never run disc programs.
# Offsets below are partition-relative 2048-byte sectors. Always pin the entire image
# before passing cabinet data to the extractor, and read through the same locked handle.
function Get-DiscHash($InputFile) {
    $hash = [Security.Cryptography.SHA256]::Create()
    $own = $InputFile -is [string]
    $stream = if ($own) { [IO.File]::OpenRead($InputFile) } else { $InputFile }
    try { return [BitConverter]::ToString($hash.ComputeHash($stream)).Replace('-', '') }
    finally { $hash.Dispose(); if ($own) { $stream.Dispose() } }
}

function Get-DiscLicense([string]$Image) {
    $file = [IO.File]::OpenRead($Image)
    try {
        if ($file.Length -ne 4231110656L) { throw 'Unsupported DVD image size.' }
        # English License.txt, a single raw deflate block in data1.cab.
        $file.Position = (257L + 606670) * 2048 + 561959
        $bytes = [IO.BinaryReader]::new($file).ReadBytes(5852)
        $block = [IO.MemoryStream]::new($bytes)
        if ((Get-DiscHash $block) -ne '5e6eab1c0b8c06f6624f818c1c94e42e7c230d7ddb03f34d3c47db5c1ddf57f5') {
            throw 'Unsupported DVD license or image layout.'
        }
        $block.Position = 2
        $inflater = [IO.Compression.DeflateStream]::new($block, [IO.Compression.CompressionMode]::Decompress)
        $reader = [IO.StreamReader]::new($inflater, [Text.Encoding]::Unicode)
        try { return $reader.ReadToEnd() } finally { $reader.Dispose() }
    } finally { $file.Dispose() }
}

function Copy-DiscExtent($Source, [long]$Sector, [long]$Length, $Target, $Buffer, $State) {
    $Source.Position = (257L + $Sector) * 2048
    $out = [IO.File]::Open($Target, 'CreateNew', 'Write', 'None')
    try {
        while ($Length -gt 0) {
            if ($State.Cancel) { throw 'Installation cancelled.' }
            $n = $Source.Read($Buffer, 0, [int][Math]::Min($Length, [long]$Buffer.Length))
            if (!$n) { throw 'Unexpected end of DVD image.' }
            $out.Write($Buffer, 0, $n)
            $Length -= $n
        }
    } finally { $out.Dispose() }
}

function Expand-DiscGroup($Work, $Group, $State) {
    $info = [Diagnostics.ProcessStartInfo]::new()
    $info.FileName = Join-Path $Work 'tool/unshield.exe'
    $info.WorkingDirectory = $Work
    $info.Arguments = '-g "' + $Group + '" -d game x data1.cab'
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $p = [Diagnostics.Process]::Start($info)
    try {
        while (!$p.WaitForExit(200)) {
            if ($State.Cancel) { $p.Kill(); $p.WaitForExit(); throw 'Installation cancelled.' }
        }
        if ($p.ExitCode) { throw "Could not extract $Group (unshield exit $($p.ExitCode))." }
    } finally { $p.Dispose() }
}

function Assert-DiscTree([string]$Game) {
    # Expected inventory: 398 cabinet files, 16 streams and the local executable.
    # Hash ordinal-sorted lowercase relative paths and lengths, separated by LF.
    [string[]]$entries = Get-ChildItem -LiteralPath $Game -File -Recurse | ForEach-Object {
        $_.FullName.Substring($Game.Length + 1).ToLowerInvariant() + ':' + $_.Length
    }
    [Array]::Sort($entries, [StringComparer]::Ordinal)
    $inventory = [IO.MemoryStream]::new([Text.Encoding]::UTF8.GetBytes(($entries -join "`n")))
    if ((Get-DiscHash $inventory) -ne '4ac2fdddf28d3388f8a25df921bb8e979a65815cc5d3b38d96e4c670960c39c3' -or
        (Get-DiscHash (Join-Path $Game 'vorbisFile.dll')) -ne 'a08923479000cec366967fb8259e0920b7aa18859722c7dda1415726bed4774f') {
        throw 'Extracted game files did not pass verification.'
    }
}

function Install-DiscFiles([string]$Image, [string]$Executable, [string]$Destination, $State) {
    $ErrorActionPreference = 'Stop'
    $Destination = [IO.Path]::GetFullPath($Destination)
    $parent = Split-Path -Parent $Destination
    if ((Test-Path -LiteralPath $Destination) -or ![IO.Directory]::Exists($parent)) { throw 'Choose a new folder under an existing directory.' }
    if ([IO.DriveInfo]::new([IO.Path]::GetPathRoot($Destination)).AvailableFreeSpace -lt 8GB) { throw 'Installation needs 8 GiB free, including temporary cabinets.' }
    $work = Join-Path $parent ('.sa-install-' + [guid]::NewGuid().ToString('N'))
    $game = Join-Path $work 'game'
    $null = [IO.Directory]::CreateDirectory($game)
    try {
        $zip = Join-Path $work 'unshield.zip'
        [IO.File]::Copy((Join-Path $PSScriptRoot 'unshield.zip'), $zip)
        if ((Get-DiscHash $zip) -ne '0f9ac914281937b7b4073216708d753cc006666bb412edeca919e6bc3991994f') { throw 'Invalid unshield package. Reinstall the co-op pack.' }
        $exe = Join-Path $game 'gta_sa.exe'
        [IO.File]::Copy($Executable, $exe)
        if ((Get-DiscHash $exe) -ne 'a559aa772fd136379155efa71f00c47aad34bbfeae6196b0fe1047d0645cbd26') { throw 'Select the supported GTA SA 1.0 US executable.' }
        $State.Message = 'Verifying DVD image...'
        $source = [IO.File]::OpenRead($Image)
        try {
            if ($source.Length -ne 4231110656L -or (Get-DiscHash $source) -ne '2cfa6fafc3ec7b8a408a3fbc2198e21d5f55a3d0221c792dcd68444b022db848') {
                throw 'Unsupported or damaged DVD image. Use the existing installation option instead.'
            }
            $buffer = [byte[]]::new(1MB)
            $State.Message = 'Reading installation cabinets...'
            $State.Percent = 12
            foreach ($part in @(
                @('data1.hdr',607317,58154), @('data1.cab',606670,1324317),
                @('data2.cab',607346,1607710720), @('data3.cab',1392361,1377383261), @('data4.cab',2064912,512)
            )) {
                Copy-DiscExtent $source $part[1] $part[2] (Join-Path $work $part[0]) $buffer $State
            }
            $State.Message = 'Copying all 16 audio streams...'
            $State.Percent = 23
            $streams = Join-Path $game 'audio/streams'
            $null = [IO.Directory]::CreateDirectory($streams)
            foreach ($part in @(
                @('AA',95,4987207), @('ADVERTS',2531,55208406), @('AMBIENCE',29489,46514719),
                @('BEATS',52202,30454668), @('CH',67073,63115815), @('CO',97892,72004665),
                @('CR',133051,90482863), @('CUTSCENE',177233,133519190), @('DS',242428,96057329),
                @('HC',289331,82748246), @('MH',329736,88229863), @('MR',372817,82195988),
                @('NJ',412952,68702632), @('RE',446499,84261583), @('RG',487643,92691528), @('TK',532903,96114412)
            )) {
                Copy-DiscExtent $source $part[1] $part[2] (Join-Path $streams $part[0]) $buffer $State
            }
        } finally { $source.Dispose() }
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        [IO.Compression.ZipFile]::ExtractToDirectory($zip, (Join-Path $work 'tool'))
        foreach ($group in @('Root Data','anim','audio','data','models','movies','text')) {
            if ($State.Cancel) { throw 'Installation cancelled.' }
            $State.Message = "Extracting $group..."
            $State.Percent = @{ 'Root Data'=30; anim=31; audio=36; data=70; models=72; movies=96; text=97 }[$group]
            Expand-DiscGroup $work $group $State
        }
        $root = Join-Path $game 'Root Data'
        foreach ($item in [IO.Directory]::GetFiles($root)) { [IO.File]::Move($item, (Join-Path $game ([IO.Path]::GetFileName($item)))) }
        [IO.Directory]::Delete($root)
        $State.Message = 'Checking extracted files...'
        Assert-DiscTree $game
        if ($State.Cancel) { throw 'Installation cancelled.' }
        [IO.Directory]::Move($game, $Destination)
        $State.Percent = 100
    } finally { [IO.Directory]::Delete($work, $true) }
}

function Show-DiscInstaller($Owner, [string]$DefaultParent, [string]$InstanceDir) {
    $dialog = [Windows.Forms.Form]::new()
    $dialog.Text = 'Install GTA San Andreas from ISO'
    $dialog.ClientSize = [Drawing.Size]::new(610, 464)
    $dialog.StartPosition = 'CenterParent'
    $dialog.FormBorderStyle = 'FixedDialog'
    $dialog.MaximizeBox = $false
    $dialog.MinimizeBox = $false
    $dialog.Font = $Owner.Font
    function Add-DiscControl($Type, $Text, $X, $Y, $Width, $Height) {
        $control = New-Object "Windows.Forms.$Type"
        $control.SetBounds($X, $Y, $Width, $Height)
        $control.Text = $Text
        $dialog.Controls.Add($control)
        return $control
    }
    $null = Add-DiscControl Label 'Choose local files. A new GTA-SA-Base folder will be created. Requires 8 GiB free.' 14 12 585 24
    $image = Add-DiscControl TextBox '' 14 42 430 25
    $exe = Add-DiscControl TextBox '' 14 76 430 25
    $target = Add-DiscControl TextBox (Join-Path $DefaultParent 'GTA-SA-Base') 14 110 430 25
    $image.ReadOnly = $exe.ReadOnly = $target.ReadOnly = $true
    $pickImage = Add-DiscControl Button 'Choose ISO...' 452 40 144 28
    $pickExe = Add-DiscControl Button 'Choose EXE...' 452 74 144 28
    $pickFolder = Add-DiscControl Button 'Install under...' 452 108 144 28
    $license = Add-DiscControl TextBox 'Select the DVD image to read its license agreement.' 14 150 582 180
    $license.Multiline = $true
    $license.Height = 180
    $license.ReadOnly = $true
    $license.ScrollBars = 'Vertical'
    $agree = Add-DiscControl CheckBox 'I accept the game license agreement above.' 14 335 580 26
    $agree.Enabled = $false
    $status = Add-DiscControl Label '' 14 366 580 22
    $progress = Add-DiscControl ProgressBar '' 14 391 582 14
    $install = Add-DiscControl Button 'Install' 368 418 110 32
    $cancel = Add-DiscControl Button 'Cancel' 486 418 110 32
    $install.Enabled = $false
    $timer = [Windows.Forms.Timer]::new()
    $timer.Interval = 200
    $session = @{ Worker=$null; Task=$null; State=$null }
    $installer = Join-Path $PSScriptRoot 'IsoInstaller.ps1'
    $refresh = { $install.Enabled = $agree.Checked -and $exe.Text.Length -gt 0 }
    $agree.Add_CheckedChanged($refresh)
    $pickImage.Add_Click({
        $picker = [Windows.Forms.OpenFileDialog]::new()
        $picker.Filter = 'DVD image (*.iso)|*.iso'
        try {
            if ($picker.ShowDialog($dialog) -ne 'OK') { return }
            $agree.Checked = $agree.Enabled = $false
            $image.Text = $picker.FileName
            $license.Text = Get-DiscLicense $image.Text
            $agree.Enabled = $true
            $sibling = Join-Path (Split-Path -Parent $image.Text) 'gta_sa.exe'
            if (!$exe.Text -and [IO.File]::Exists($sibling)) { $exe.Text = $sibling }
        } catch { $license.Text = $_.Exception.Message } finally { $picker.Dispose() }
    })
    $pickExe.Add_Click({
        $picker = [Windows.Forms.OpenFileDialog]::new()
        $picker.Filter = 'GTA SA 1.0 US (*.exe)|*.exe'
        try {
            if ($picker.ShowDialog($dialog) -eq 'OK') { $exe.Text = $picker.FileName; & $refresh }
        } finally { $picker.Dispose() }
    })
    $pickFolder.Add_Click({
        $picker = [Windows.Forms.FolderBrowserDialog]::new()
        $picker.Description = 'Choose a parent directory for a new GTA-SA-Base folder.'
        try {
            if ($picker.ShowDialog($dialog) -eq 'OK') { $target.Text = Join-Path $picker.SelectedPath 'GTA-SA-Base' }
        } finally { $picker.Dispose() }
    })
    $install.Add_Click({
        foreach ($managed in @($InstanceDir, (Join-Path $DefaultParent 'payload'))) {
            $prefix = [IO.Path]::GetFullPath($managed).TrimEnd('\') + '\'
            if ($target.Text.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase)) {
                $status.Text = 'Choose a folder outside instance and payload.'
                return
            }
        }
        $session.State = [hashtable]::Synchronized(@{ Message='Starting...'; Percent=0; Cancel=$false })
        $session.Worker = [PowerShell]::Create()
        $null = $session.Worker.AddScript({
            param($ScriptPath, $ImagePath, $ExePath, $Destination, $State)
            $ErrorActionPreference = 'Stop'
            . $ScriptPath
            Install-DiscFiles $ImagePath $ExePath $Destination $State
        }.ToString()).AddArgument($installer).AddArgument($image.Text).AddArgument($exe.Text).AddArgument($target.Text).AddArgument($session.State)
        $session.Task = $session.Worker.BeginInvoke()
        $install.Enabled = $pickImage.Enabled = $pickExe.Enabled = $pickFolder.Enabled = $agree.Enabled = $false
        $timer.Start()
    })
    $timer.Add_Tick({
        $progress.Value = $session.State.Percent
        $status.Text = if ($session.State.Cancel) { 'Cancelling...' } else { $session.State.Message }
        if (!$session.Task.IsCompleted) { return }
        $timer.Stop()
        try {
            $null = $session.Worker.EndInvoke($session.Task)
            $dialog.Tag = $target.Text
        } catch {
            $status.Text = 'Installation stopped.'
            if (!$session.State.Cancel) { [void][Windows.Forms.MessageBox]::Show($dialog, $_.Exception.GetBaseException().Message, 'Installation failed') }
        } finally {
            $session.Worker.Dispose()
            $session.Task = $null
        }
        if ($dialog.Tag -or $session.State.Cancel) { $dialog.Close() }
        else { $install.Enabled = $pickImage.Enabled = $pickExe.Enabled = $pickFolder.Enabled = $agree.Enabled = $true }
    })
    $dialog.Add_FormClosing({ param($sender, $eventArgs)
        if ($session.Task) { $eventArgs.Cancel = $true; $session.State.Cancel = $true }
    })
    $cancel.Add_Click({ $dialog.Close() })
    try { [void]$dialog.ShowDialog($Owner); return $dialog.Tag }
    finally { $timer.Dispose(); $dialog.Dispose() }
}
