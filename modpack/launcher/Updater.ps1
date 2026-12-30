#requires -Version 5.1
# Loaded in a background runspace. Never take the update origin from a browsed pack.
$updateRepository = 'C-q9999IxxxxEsc/gta-sa-coop-pack'
$baseVersion = '0.5.2'
$baseSha256 = '3bb4d46324c7ded4b48fabaa9399d290a8cd34174279a27d8ea3b05382397967'

# Shared by the GUI and instance builder. Only expose the extra mods as a complete set.
function Test-PackAssets($Root, $Manifest) {
    if (!$Manifest.PSObject.Properties['assetComponents']) { return $true }
    foreach ($entry in $Manifest.files) {
        if ($entry.PSObject.Properties['asset'] -and $entry.asset -and
            ![IO.File]::Exists([IO.Path]::Combine($Root, 'payload', $entry.path))) { return $false }
    }
    return $true
}

function Select-InstalledContent($Root, $Manifest) {
    if (Test-PackAssets $Root $Manifest) { return $true }
    $Manifest.files = @($Manifest.files | Where-Object { !$_.PSObject.Properties['asset'] -or !$_.asset })
    $Manifest.components = @($Manifest.components | Where-Object { $_.id -notin $Manifest.assetComponents })
    return $false
}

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
        $file = "GTA-SA-Coop-Update-$number.zip"
        $names = @($release.assets | ForEach-Object { $_.name })
        if ($names -cnotcontains $file -or $names -cnotcontains "$file.sha256") { continue }
        $Installed = $version
        $best = [pscustomobject]@{
            Version = $number
            File = $file
            Url = "https://github.com/$updateRepository/releases/download/pack-v$number/$file"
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

function Receive-PackZip($Release, $Destination, $ProgressState) {
    Add-Type -AssemblyName System.Net.Http
    $client = [Net.Http.HttpClient]::new()
    $client.DefaultRequestHeaders.UserAgent.ParseAdd('GTA-SA-Coop-Launcher')
    try {
        $expected = $Release.Sha256
        if (!$expected) {
            $sum = $client.GetStringAsync("$($Release.Url).sha256").GetAwaiter().GetResult()
            if ($sum.Trim() -notmatch '^([a-f0-9]{64})\s+(\S+)$' -or $Matches[2] -cne $Release.File) {
                throw 'Invalid release checksum file.'
            }
            $expected = $Matches[1]
        }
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

function Open-PackBase($Root, $Stage, $ProgressState) {
    if ($ProgressState.AssetSource) {
        # A local repack is fine: each extracted file is checked against our own manifest.
        return [IO.Compression.ZipFile]::OpenRead($ProgressState.AssetSource)
    }
    $file = "GTA-SA-Coop-Pack-$baseVersion.zip"
    $local = Join-Path $Root $file
    if ([IO.File]::Exists($local)) {
        $ProgressState.Message = 'Verifying local base pack...'
        if ((Get-UpdateHash $local) -eq $baseSha256) {
            return [IO.Compression.ZipFile]::OpenRead($local)
        }
    }
    if ($ProgressState.Cancel) { throw 'Download cancelled.' }
    $ProgressState.Percent = 0
    $ProgressState.Message = 'Downloading base pack (542 MiB)...'
    $base = [pscustomobject]@{
        Version = "$baseVersion base pack"
        File = $file
        Url = "https://github.com/$updateRepository/releases/download/pack-v$baseVersion/$file"
        Sha256 = $baseSha256
    }
    $zip = Join-Path (Split-Path -Parent $Stage) 'base.zip'
    Receive-PackZip $base $zip $ProgressState
    return [IO.Compression.ZipFile]::OpenRead($zip)
}

function Complete-UpdatePayload($Root, $Stage, $Entries, $ProgressState, $IncludeAssets) {
    $ProgressState.Message = 'Checking and reusing installed files...'
    $payload = (Join-Path $Stage 'payload') + '\'
    $base = $null
    $folder = $ProgressState.AssetSource
    if ($folder -and [IO.Directory]::Exists($folder)) {
        if ([IO.Directory]::Exists((Join-Path $folder 'payload'))) { $folder = Join-Path $folder 'payload' }
    } else { $folder = $null }
    try {
        foreach ($entry in $Entries) {
            if ($ProgressState.Cancel) { throw 'Download cancelled.' }
            $path = [IO.Path]::GetFullPath([IO.Path]::Combine($payload, $entry.path))
            if (!$path.StartsWith($payload, [StringComparison]::OrdinalIgnoreCase) -or
                $entry.path -match '[:\\]|[. ](/|$)|//' -or $entry.path.StartsWith('/')) {
                throw "Invalid payload path: $($entry.path)"
            }
            if (![IO.File]::Exists($path)) {
                if (!$IncludeAssets -and $entry.asset) { continue }
                [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($path))
                $live = Join-Path $Root "payload/$($entry.path)"
                if ([IO.File]::Exists($live)) {
                    [IO.File]::Copy($live, $path)
                    if ((Get-UpdateHash $path) -eq $entry.sha256) { continue }
                }
                if ($ProgressState.Setup -and !$entry.asset) {
                    throw "Damaged launcher package. Re-extract the small ZIP: $($entry.path)"
                }
                if ($folder) {
                    [IO.File]::Copy([IO.Path]::Combine($folder, $entry.path), $path, $true)
                } else {
                    if (!$base) {
                        $base = Open-PackBase $Root $Stage $ProgressState
                        $ProgressState.Message = 'Installing and verifying assets...'
                    }
                    $source = $base.GetEntry("payload/$($entry.path)")
                    if (!$source) { throw "Missing base file: $($entry.path)" }
                    [IO.Compression.ZipFileExtensions]::ExtractToFile($source, $path, $true)
                }
            }
            if ((Get-UpdateHash $path) -ne $entry.sha256) { throw "Invalid payload file: $($entry.path)" }
        }
    } finally {
        if ($base) { $base.Dispose() }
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
        [void][IO.Directory]::CreateDirectory($backup)
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        $managed = @('payload')
        if ($Release) {
            if ([version]$installed.version -ge [version]$Release.Version) { throw 'Pack already updated. Reopen the launcher.' }
            Receive-PackZip $Release $zip $ProgressState
            $ProgressState.Message = 'Extracting update...'
            [IO.Compression.ZipFile]::ExtractToDirectory($zip, $stage)
            $next = Get-Content -LiteralPath (Join-Path $stage 'manifest.json') -Raw -Encoding UTF8 | ConvertFrom-Json
            if ($next.version -ne $Release.Version) { throw 'Unexpected update version.' }
            if ([IO.File]::Exists((Join-Path $stage 'IsoInstaller.ps1'))) {
                $managed += @('IsoInstaller.ps1', 'unshield.zip')
            }
            $managed += @('Instance.ps1', 'Updater.ps1', 'Launcher.ps1', 'Play-Coop.cmd',
                          'Reset-Instance.cmd', 'START-HERE.md', 'dependencies.json', 'dependencies.lock.json', 'manifest.json')
        } else {
            # The extracted update already contains the current scripts, manifest and changed files.
            $next = $installed
        }
        if ($next.name -ne 'GTA SA Co-op Pack' -or $next.schemaVersion -ne 2 -or
            !$next.files -or $next.baseVersion -ne $baseVersion) {
            throw 'Invalid update manifest or unsupported base version.'
        }
        # Only swap package-owned entries. Never traverse instance junctions or overlay user data.
        foreach ($name in $managed) {
            if ($name -ne 'payload' -and ![IO.File]::Exists((Join-Path $stage $name))) { throw "Missing $name in update." }
            if ($name -like '*.ps1') {
                $errors = $null
                [void][Management.Automation.Language.Parser]::ParseFile((Join-Path $stage $name), [ref]$null, [ref]$errors)
                if ($errors) { throw "Invalid script in update: $name" }
            }
        }
        $includeAssets = $ProgressState.Setup -or (Test-PackAssets $Root $installed)
        Complete-UpdatePayload $Root $stage $next.files $ProgressState $includeAssets
        Assert-PackIdle
        $ProgressState.Committing = $true
        if ($ProgressState.Cancel) { throw 'Download cancelled.' }
        $ProgressState.Message = if ($Release) { 'Installing and restarting...' } else { 'Finishing setup...' }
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
            if ($Release) {
                Start-Process -FilePath "$PSHOME\powershell.exe" -WorkingDirectory $Root -ArgumentList $RestartArgs
            }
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
    if ($Release -or $ProgressState.Setup) {
        Install-PackRelease $Root $Release $ProgressState $RestartArgs
    } else {
        $releases = Invoke-RestMethod "https://api.github.com/repos/$updateRepository/releases?per_page=100" `
            -UserAgent 'GTA-SA-Coop-Launcher' -TimeoutSec 12
        Find-PackRelease $releases $Installed
    }
}
