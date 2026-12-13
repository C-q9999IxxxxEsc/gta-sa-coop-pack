#requires -Version 5.1
# Loaded in a background runspace. Never take the update origin from a browsed pack.
$updateRepository = 'C-q9999IxxxxEsc/gta-sa-coop-pack'

function Get-UpdateHash($Path) {
    $stream = [IO.File]::OpenRead($Path)
    try {
        $sha = [Security.Cryptography.SHA256]::Create()
        try { return [BitConverter]::ToString($sha.ComputeHash($stream)).Replace('-', '') }
        finally { $sha.Dispose() }
    } finally { $stream.Dispose() }
}

function Find-PackRelease($Releases, [version]$Installed) {
    $best = $null
    foreach ($release in $Releases) {
        if ($release.draft -or $release.prerelease -or
            $release.tag_name -cnotmatch '^pack-v([0-9]+\.[0-9]+\.[0-9]+)$') { continue }
        $number = $Matches[1]
        $version = [version]$number
        if ($version -le $Installed) { continue }
        $file = "GTA-SA-Coop-Pack-$number.zip"
        $names = @($release.assets | ForEach-Object { $_.name })
        if ($names -cnotcontains $file -or $names -cnotcontains "$file.sha256") { continue }
        $Installed = $version
        $best = [pscustomobject]@{
            Version = $number
            File = $file
            Url = "https://github.com/$updateRepository/releases/download/pack-v$number/$file"
            Assets = $names
        }
    }
    # An explicit $null becomes a one-element result in PowerShell.EndInvoke().
    if ($null -ne $best) { return $best }
}

function Assert-PackIdle {
    if (Get-Process -Name gta_sa,coop-server -ErrorAction SilentlyContinue) {
        throw 'Close GTA and the co-op server before updating.'
    }
}

function Get-AssetId($Root, $Entries, $Pattern, $ProgressState) {
    # Match make_release_zips in manifest order, hashing the actual files so a
    # damaged install gets repaired by one full download instead of two downloads.
    $index = [Text.StringBuilder]::new()
    foreach ($entry in $Entries) {
        if ($entry.path -cnotmatch $Pattern) { continue }
        if ($ProgressState.Cancel) { throw 'Download cancelled.' }
        if ($entry.path -match '[:\\]|[. ](/|$)|//') { return }
        $path = Join-Path $Root "payload/$($entry.path)"
        if (![IO.File]::Exists($path)) { return }
        $hash = (Get-UpdateHash $path).ToLowerInvariant()
        [void]$index.Append("$($entry.path):$hash`n")
    }
    if (!$index.Length) { return }
    $sha = [Security.Cryptography.SHA256]::Create()
    try { $digest = $sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($index.ToString())) }
    finally { $sha.Dispose() }
    return [BitConverter]::ToString($digest, 0, 8).Replace('-', '').ToLowerInvariant()
}

function Select-PackDownload($Root, $Installed, $Release, $ProgressState) {
    $prefix = "GTA-SA-Coop-Update-$($Release.Version)-"
    if (!($Release.Assets -clike "$prefix*.zip")) { return $Release }

    $ProgressState.Message = 'Checking installed assets...'
    $reuse = '^coop/voices/'
    $voiceId = Get-AssetId $Root $Installed.files $reuse $ProgressState
    if (!$voiceId) { return $Release }
    $file = "$prefix$voiceId.zip"
    if ($Release.Assets -clike "$prefix$voiceId-*.zip") {
        $assets = '^(coop/skinpacks/|coop/packs/|modloader/)'
        $assetId = Get-AssetId $Root $Installed.files $assets $ProgressState
        $small = "$prefix$voiceId-$assetId.zip"
        if ($assetId -and $Release.Assets -ccontains $small -and $Release.Assets -ccontains "$small.sha256") {
            $file = $small
            $reuse = "$reuse|$assets"
        }
    }
    if ($Release.Assets -cnotcontains $file -or $Release.Assets -cnotcontains "$file.sha256") { return $Release }
    return [pscustomobject]@{
        Version = $Release.Version
        File = $file
        Url = "https://github.com/$updateRepository/releases/download/pack-v$($Release.Version)/$file"
        ReusePattern = $reuse
    }
}

function Receive-PackZip($Release, $Destination, $ProgressState) {
    Add-Type -AssemblyName System.Net.Http
    $client = [Net.Http.HttpClient]::new()
    $client.DefaultRequestHeaders.UserAgent.ParseAdd('GTA-SA-Coop-Launcher')
    try {
        $sum = $client.GetStringAsync("$($Release.Url).sha256").GetAwaiter().GetResult()
        if ($sum.Trim() -notmatch '^([a-f0-9]{64})\s+(\S+)$' -or $Matches[2] -cne $Release.File) {
            throw 'Invalid release checksum file.'
        }
        $expected = $Matches[1]
        $response = $client.GetAsync($Release.Url, [Net.Http.HttpCompletionOption]::ResponseHeadersRead).GetAwaiter().GetResult()
        try {
            [void]$response.EnsureSuccessStatusCode()
            $stream = $response.Content.ReadAsStreamAsync().GetAwaiter().GetResult()
            $length = $response.Content.Headers.ContentLength
            $buffer = [byte[]]::new(131072)
            $output = [IO.File]::Create($Destination)
            try {
                while ($true) {
                    if ($ProgressState.Cancel) { throw 'Download cancelled.' }
                    $read = $stream.ReadAsync($buffer, 0, $buffer.Length)
                    if (!$read.Wait(30000)) { throw 'Download timed out.' }
                    if (!$read.Result) { break }
                    $output.Write($buffer, 0, $read.Result)
                    if ($length) { $ProgressState.Percent = [Math]::Min(100.0, 100.0 * $output.Position / $length) }
                    $ProgressState.Message = 'Downloading v{0}: {1:N1} MB' -f $Release.Version, ($output.Position / 1MB)
                }
            } finally { $output.Dispose() }
        } finally { $response.Dispose() }
    } finally { $client.Dispose() }
    $ProgressState.Message = 'Verifying download...'
    if ((Get-UpdateHash $Destination) -ne $expected) {
        throw 'Download checksum mismatch. Please retry.'
    }
}

function Install-PackRelease($Root, $Release, $ProgressState, $RestartArgs) {
    Assert-PackIdle
    $work = Join-Path $Root ('.update-' + [guid]::NewGuid().ToString('N'))
    $backup = Join-Path $work 'previous'
    $stage = Join-Path $work 'new'
    $zip = Join-Path $work 'pack.zip'
    $keepBackup = $false
    $lock = [IO.FileStream]::new((Join-Path $Root '.update.lock'), [IO.FileMode]::OpenOrCreate,
        [IO.FileAccess]::ReadWrite, [IO.FileShare]::None, 4096, [IO.FileOptions]::DeleteOnClose)
    try {
        $installed = Get-Content -LiteralPath (Join-Path $Root 'manifest.json') -Raw | ConvertFrom-Json
        if ([version]$installed.version -ge [version]$Release.Version) { throw 'Pack already updated. Reopen the launcher.' }
        [void][IO.Directory]::CreateDirectory($backup)
        $download = Select-PackDownload $Root $installed $Release $ProgressState
        Receive-PackZip $download $zip $ProgressState
        $ProgressState.Message = 'Extracting update...'
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        [IO.Compression.ZipFile]::ExtractToDirectory($zip, $stage)
        $next = Get-Content -LiteralPath (Join-Path $stage 'manifest.json') -Raw -Encoding UTF8 | ConvertFrom-Json
        if ($next.version -ne $Release.Version -or $next.name -ne 'GTA SA Co-op Pack' -or
            $next.schemaVersion -ne 2 -or !$next.files -or !(Test-Path -LiteralPath (Join-Path $stage 'payload') -PathType Container)) {
            throw 'Invalid release manifest or missing payload.'
        }
        # Only swap package-owned entries. Never traverse instance junctions or overlay user data.
        $managed = @('payload', 'Instance.ps1', 'Updater.ps1', 'Launcher.ps1', 'Play-Coop.cmd',
                     'Reset-Instance.cmd', 'START-HERE.md', 'dependencies.json', 'dependencies.lock.json', 'manifest.json')
        foreach ($name in $managed) {
            if ($name -ne 'payload' -and ![IO.File]::Exists((Join-Path $stage $name))) { throw "Missing $name in update." }
            if ($name -like '*.ps1') {
                $errors = $null
                [void][Management.Automation.Language.Parser]::ParseFile((Join-Path $stage $name), [ref]$null, [ref]$errors)
                if ($errors) { throw "Invalid script in update: $name" }
            }
        }
        $ProgressState.Message = 'Checking extracted files...'
        $payload = (Join-Path $stage 'payload') + '\'
        foreach ($entry in $next.files) {
            if ($ProgressState.Cancel) { throw 'Download cancelled.' }
            $path = [IO.Path]::GetFullPath([IO.Path]::Combine($payload, $entry.path))
            if (!$path.StartsWith($payload, [StringComparison]::OrdinalIgnoreCase)) {
                throw "Invalid payload path: $($entry.path)"
            }
            if ($download.ReusePattern -and $entry.path -cmatch $download.ReusePattern) {
                [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($path))
                [IO.File]::Copy((Join-Path $Root "payload/$($entry.path)"), $path)
            }
            if (![IO.File]::Exists($path) -or (Get-UpdateHash $path) -ne $entry.sha256) {
                throw "Invalid payload file: $($entry.path)"
            }
        }
        Assert-PackIdle
        $ProgressState.Committing = $true
        if ($ProgressState.Cancel) { throw 'Download cancelled.' }
        $ProgressState.Message = 'Installing and restarting...'
        $undo = [Collections.Stack]::new()
        try {
            foreach ($name in $managed) {
                $live = Join-Path $Root $name
                $old = Join-Path $backup $name
                $new = Join-Path $stage $name
                if (Test-Path -LiteralPath $live) {
                    if ((Get-Item -LiteralPath $live -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) {
                        throw "Cannot replace linked entry: $name"
                    }
                    [IO.Directory]::Move($live, $old)
                    $undo.Push(@($old, $live))
                }
                [IO.Directory]::Move($new, $live)
                $undo.Push(@($live, $new))
            }
            # PowerShell loads scripts into memory, so no external bootstrapper is needed.
            Start-Process -FilePath "$PSHOME\powershell.exe" -WorkingDirectory $Root -ArgumentList $RestartArgs
        } catch {
            while ($undo.Count) {
                $move = $undo.Pop()
                try { [IO.Directory]::Move($move[0], $move[1]) } catch { $keepBackup = $true }
            }
            if ($keepBackup) { throw "Rollback incomplete. Previous files saved in $backup" }
            throw
        }
    } finally {
        $lock.Dispose()
        if (!$keepBackup) {
            try { [IO.Directory]::Delete($work, $true) } catch { Write-Warning "Could not remove $work" }
        }
    }
}

function Invoke-PackUpdate($Root, $Installed, $Release, $ProgressState, $RestartArgs) {
    $ErrorActionPreference = 'Stop'
    [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
    if ($Release) {
        Install-PackRelease $Root $Release $ProgressState $RestartArgs
    } else {
        $releases = Invoke-RestMethod "https://api.github.com/repos/$updateRepository/releases?per_page=100" `
            -UserAgent 'GTA-SA-Coop-Launcher' -TimeoutSec 12
        Find-PackRelease $releases $Installed
    }
}
