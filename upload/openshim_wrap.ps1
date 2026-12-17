# openshim_wrap.ps1 - wrap the game launch, bundle the session, upload it to Discord.
#
# The Windows counterpart of upload/openshim_wrap.sh. Read that file's header for why
# this is a launch-option wrapper rather than something inside the DLL; the
# reasoning is identical and is not repeated here.
#
# Steam launch options (Windows):
#   cmd /c ""%LOCALAPPDATA%\openshim\openshim_wrap.bat" %command%"
#
# The doubled outer quotes are load-bearing, not a typo. cmd /? : quotes are
# preserved only when there are EXACTLY TWO of them on the line; otherwise cmd
# strips the first and the last. %command% expands to a quoted path, so the
# obvious form -- cmd /c "...openshim_wrap.bat" %command% -- has four, and cmd hands
# itself `...openshim_wrap.bat" "...game.exe`, then fails with "The filename, directory
# name, or volume label syntax is incorrect." Nothing launches, nothing logs,
# no crash is recorded. The extra pair gives cmd two throwaway quotes to strip
# and leaves the real ones intact.
#
# This is the Windows install's first launch option ever. It is opt-in tooling
# for the test crew, not part of the player install - and that opt-in IS the
# consent step: no wrapper in the launch options, nothing ever uploads.
#
# THE WEBHOOK URL IS NEVER COMMITTED. Run `-Setup` once; it writes
# %APPDATA%\openshim\upload.conf.
#
# PRIVACY: a bundle contains every peer's public IP. The destination must be a
# private channel. See upload\README.md.

[CmdletBinding()]
param(
    [switch]$Setup,
    [switch]$Status,
    [switch]$Retry,
    [Parameter(ValueFromRemainingArguments = $true)]
    [string[]]$Command
)

$ErrorActionPreference = "Continue"

$ConfDir  = Join-Path $env:APPDATA "openshim"
$ConfFile = Join-Path $ConfDir "upload.conf"
$DataDir  = Join-Path $env:LOCALAPPDATA "openshim"
$Outbox   = Join-Path $DataDir "outbox"
$Work     = Join-Path $DataDir "work"

# One definition, used by meta.txt, -Status and the installer's staleness
# check - the same rule openshim_wrap.sh uses. This was previously
# inlined in the meta.txt block only, and it cost exactly what that comment
# predicted: on 2026-08-15 both testers uploaded bundles stamped
# V4.91-harvest while this repo shipped V4.92-arms, and the drift was only
# visible after reading a bundle's meta.txt.
$WrapperVersion = "OpenShim-upload-20261217-currentlogs"
# Overwritten by every launch, so the previous session's copy is kept as
# <name>.prelaunch.<ext> in the bundle. Keep in step with PRELAUNCH_LOG_FILES
# in openshim_wrap.sh.
$PrelaunchLogFiles = @("BZOgreLogfile.log", "openshim_crash.log", "crc32host.log", "crc32mission.log", "openshim_boot_stall.log")
$PrelaunchDir = ""

# Discord's webhook attachment cap is ~10 MB unboosted. Leave room for the
# multipart envelope.
$MaxPartBytes = 9 * 1024 * 1024

# Write-Host alone was useless in the field: Steam runs this through
# `cmd /c openshim_wrap.bat`, whose console dies with the process, so a launch that
# went wrong left NOTHING behind -- no game, no BZLogger, no error, nothing to
# ask a tester for. "It crashes on boot" was unfalsifiable. Tee every line to a
# file that outlives the console, timestamped, appended across runs.
$WrapLog = Join-Path $DataDir "openshim_wrap.log"
function Write-WrapLog {
    param([string]$Message)
    $line = "[{0}] {1}" -f (Get-Date -Format "yyyy-MM-dd HH:mm:ss"), $Message
    Write-Host "[openshim_wrap] $Message"
    try {
        if (-not (Test-Path $DataDir)) { New-Item -ItemType Directory -Force -Path $DataDir | Out-Null }
        Add-Content -Path $WrapLog -Value $line -Encoding utf8 -ErrorAction Stop
    } catch {
        # Logging must never be the reason someone cannot play.
    }
}

function Get-Conf {
    # UploadMenu defaults ON. It used to default off, on the reasoning that a
    # menu-only session teaches nothing about the netcode - true, but it made
    # "no bundle arrived" ambiguous: skipped-on-purpose and silently-broken
    # look identical from the channel, and two testers reported the uploader
    # as broken when it had correctly decided their session was uninteresting.
    # Only the test crew has an uploader at all (it needs a webhook), and a
    # menu-only bundle is a few kB. Cheap noise beats an unfalsifiable gap.
    # Set BZ_UPLOAD_MENU='0' in upload.conf to restore the old behaviour.
    $conf = @{ Webhook = ""; Player = ""; IncludeProton = $false; UploadMenu = $true }
    if (Test-Path $ConfFile) {
        foreach ($line in (Get-Content $ConfFile)) {
            if ($line -match '^\s*#') { continue }
            if ($line -match '^\s*([A-Za-z_]+)\s*=\s*(.*)$') {
                $k = $Matches[1]; $v = $Matches[2].Trim().Trim("'").Trim('"')
                switch ($k) {
                    "OPENSHIM_WEBHOOK" { $conf.Webhook = $v }
                    "OPENSHIM_PLAYER" { $conf.Player = $v }
                    "OPENSHIM_INCLUDE_PROTON" { $conf.IncludeProton = ($v -eq "1") }
                    "OPENSHIM_UPLOAD_MENU" { $conf.UploadMenu = ($v -eq "1") }
                    "BZ_WEBHOOK" { if (-not $conf.Webhook) { $conf.Webhook = $v } }
                    "BZ_PLAYER"  { if (-not $conf.Player) { $conf.Player = $v } }
                    "BZ_INCLUDE_PROTON" { $conf.IncludeProton = ($v -eq "1") }
                    "BZ_UPLOAD_MENU" { $conf.UploadMenu = ($v -eq "1") }
                }
            }
        }
    }
    if ($env:OPENSHIM_UPLOAD_WEBHOOK) { $conf.Webhook = $env:OPENSHIM_UPLOAD_WEBHOOK }
    elseif ($env:BZ_UPLOAD_WEBHOOK) { $conf.Webhook = $env:BZ_UPLOAD_WEBHOOK }
    return $conf
}

function Invoke-Setup {
    New-Item -ItemType Directory -Force -Path $ConfDir | Out-Null
    $conf = Get-Conf

    Write-Host ""
    Write-Host "openshim_wrap setup"
    Write-Host "------------------"
    Write-Host "The webhook URL is pinned in the private Discord channel the bundles land"
    Write-Host "in. It is a weak secret: anyone holding it can post to that one channel,"
    Write-Host "nothing more. It is never written to the repo, and it must not be pasted"
    Write-Host "anywhere public - Discord auto-revokes webhook URLs that appear on GitHub."
    Write-Host ""

    $suffix = if ($conf.Webhook) { " [keep existing]" } else { "" }
    $url = Read-Host "Discord webhook URL$suffix"
    if (-not $url) { $url = $conf.Webhook }
    if (-not $url) { Write-WrapLog "no webhook URL given; nothing saved"; return 1 }
    if ($url -notmatch '^https://discord(app)?\.com/api/webhooks/') {
        Write-WrapLog "that does not look like a Discord webhook URL"
        Write-WrapLog "expected https://discord.com/api/webhooks/<id>/<token>"
        return 1
    }

    $suffix = if ($conf.Player) { " [$($conf.Player)]" } else { "" }
    $player = Read-Host "Your player name (empty = your in-game name, read from BZLogger at upload time)$suffix"
    if (-not $player) { $player = $conf.Player }

    @(
        "# Written by openshim_wrap.ps1 -Setup. Do not commit this file."
        "OPENSHIM_WEBHOOK='$url'"
        "OPENSHIM_PLAYER='$player'"
        "OPENSHIM_INCLUDE_PROTON=0"
    ) | Out-File -FilePath $ConfFile -Encoding utf8

    Write-WrapLog "saved $ConfFile"
    Write-Host ""
    Write-Host "Now set your Steam launch options for Battlezone 98 Redux to:"
    Write-Host ""
    Write-Host '  cmd /c ""%LOCALAPPDATA%\openshim\openshim_wrap.bat" %command%"'
    Write-Host ""
    if ((Split-Path -Parent $PSCommandPath) -ne $DataDir) {
        Write-Host "Copy this script and openshim_wrap.bat into $DataDir first."
        Write-Host ""
    }
    Write-Host "What gets sent: openshim.log, openshim_crash.log, the proxy log,"
    Write-Host "BZLogger (before and after), multi.ini, the loader and Ogre logs,"
    Write-Host "the game's file-check logs, any netcode traces you turned on, and a"
    Write-Host "meta file."
    Write-Host "Bundles contain every peer's public IP, which is why the destination"
    Write-Host "is a private channel."
    Write-Host ""
    Write-Host "A console window stays open while the game runs - that is this wrapper"
    Write-Host "waiting to bundle on exit. Closing it kills the upload, not the game."
    return 0
}

function Show-Status {
    $conf = Get-Conf
    $present = if (Test-Path $ConfFile) { "(present)" } else { "(MISSING - run -Setup)" }
    Write-Host "wrapper     : $WrapperVersion"
    Write-Host "config file : $ConfFile $present"
    Write-Host "webhook     : $(if ($conf.Webhook) { 'configured' } else { 'NOT SET' })"
    Write-Host "player      : $(if ($conf.Player) { $conf.Player } else { '<auto: in-game name, read from BZLogger at upload time>' })"
    Write-Host "outbox      : $Outbox"
    if (Test-Path $Outbox) {
        $n = @(Get-ChildItem -File $Outbox -ErrorAction SilentlyContinue |
               Where-Object { $_.Name -like "*.zip*" -and $_.Name -notlike "*.msg" }).Count
        Write-Host "              $n bundle(s) waiting"
    } else {
        Write-Host "              empty"
    }
}

# Steam substitutes %command% without quoting, so a game path with spaces
# ("...\Battlezone 98 Redux\battlezone98redux.exe") can arrive split across
# arguments. Greedily rejoin leading tokens until they name a file that
# exists; if the first token already does, nothing changes.
function Resolve-SplitCommand {
    param([string[]]$CommandArgs)
    if ($CommandArgs.Count -le 1 -or (Test-Path -LiteralPath $CommandArgs[0] -PathType Leaf)) { return ,$CommandArgs }
    for ($n = 2; $n -le $CommandArgs.Count; $n++) {
        $candidate = ($CommandArgs[0..($n - 1)] -join " ")
        if (Test-Path -LiteralPath $candidate -PathType Leaf) {
            $rest = if ($n -lt $CommandArgs.Count) { $CommandArgs[$n..($CommandArgs.Count - 1)] } else { @() }
            return ,([string[]](@($candidate) + $rest))
        }
    }
    return ,$CommandArgs
}

# The dir this returns is where logs are HARVESTED from, so it must be the
# game root (the folder holding battlezone98redux.exe), not wherever the exe
# Steam named happens to live. Steam's %command% names Launcher\BZLauncher.exe,
# and returning that exe's parent uncorrected is why the first real Windows
# bundle (2026-08-02, a full hosted evening) came back holding only meta.txt:
# every log was harvested from ...\launcher, where the game writes nothing.
function Resolve-GameRoot {
    param([string]$Dir)
    if (-not $Dir) { return $Dir }
    if (Test-Path -LiteralPath (Join-Path $Dir "battlezone98redux.exe")) { return $Dir }
    $up = Split-Path -Parent $Dir
    if ($up -and (Test-Path -LiteralPath (Join-Path $up "battlezone98redux.exe"))) { return $up }
    return $Dir
}

function Get-GameDirFromCommand {
    param([string[]]$CommandArgs)
    foreach ($a in $CommandArgs) {
        if ($a -match 'battlezone98redux\.exe$') { return (Split-Path -Parent $a) }
    }
    # -LiteralPath: a Steam library path containing [ or ] would silently fail
    # a wildcard-interpreting Test-Path and lose the bundle for that tester.
    foreach ($a in $CommandArgs) {
        if (Test-Path -LiteralPath $a -PathType Leaf) {
            return (Resolve-GameRoot (Split-Path -Parent $a))
        }
    }
    return ""
}

# What would catch a crash dump on this machine, if anything. The wrapper only
# REPORTS this (arming procdump is tester_diag's job; WER LocalDumps needs
# admin) - but the 2026-08-03 map-load crash produced no dump and nobody knew
# none could exist until the bundle was already the only evidence. Now the
# bundle says so itself.
# OpenShim's own crash logger writes logs\openshim_crash_<time>.dmp for the
# crashes it can catch (not __fastfail) unless [Diagnostics] CrashMinidumps = 0
# or OPENSHIM_DISABLE_CRASH_DUMP / OPENSHIM_DISABLE_CRASH_LOGGER is set.
function Get-ShimMinidumpEnabled([string]$GameDir) {
    foreach ($name in @("OPENSHIM_DISABLE_CRASH_LOGGER", "OPENSHIM_DISABLE_CRASH_DUMP", "BZR_DISABLE_CRASH_DUMP")) {
        $v = [Environment]::GetEnvironmentVariable($name)
        if ($v -and $v -ne "0") { return $false }
    }
    if (-not $GameDir) { return $true }
    $ini = Join-Path $GameDir "openshim\openshim.ini"
    if (-not (Test-Path -LiteralPath $ini)) { $ini = Join-Path $GameDir "openshim.ini" }
    if (-not (Test-Path -LiteralPath $ini)) { return $true }
    $section = ""
    foreach ($line in (Get-Content -LiteralPath $ini -ErrorAction SilentlyContinue)) {
        $t = $line.Trim()
        if ($t -match '^\[(.+)\]$') { $section = $Matches[1]; continue }
        if ($section -eq "Diagnostics" -and $t -match '^CrashMinidumps\s*=\s*([^;#\s]+)') {
            return -not ($Matches[1] -match '^(0|false|off|no)$')
        }
    }
    return $true
}

function Get-CrashCaptureStatus([string]$GameDir) {
    $shim = if (Get-ShimMinidumpEnabled $GameDir) { "shim-minidump" } else { "" }
    $os = ""
    $wer = Get-ItemProperty -Path "HKLM:\SOFTWARE\Microsoft\Windows\Windows Error Reporting\LocalDumps" -ErrorAction SilentlyContinue
    if ($wer) { $os = "wer-localdumps" }
    else {
        $candidates = @(
            (Get-Command procdump.exe -ErrorAction SilentlyContinue | ForEach-Object { $_.Source }),
            "C:\Program Files\Sysinternals\procdump.exe",
            "C:\Sysinternals\procdump.exe"
        ) | Where-Object { $_ -and (Test-Path $_) }
        if ($candidates.Count -gt 0) { $os = "procdump-available-not-armed (run tester_diag to arm it)" }
    }
    if ($shim -and $os) { return "$shim+$os" }
    if ($shim) { return "$shim (no OS capture: __fastfail and loader crashes leave no dump; enable WER LocalDumps or procdump + tester_diag)" }
    if ($os) { return $os }
    return "NONE (a crash leaves no dump; enable WER LocalDumps or install procdump + tester_diag)"
}

# A BZLogger that never wrote "Exiting Game With Return Code" ended abruptly.
# Same rule tools\analyze_drops.py uses.
function Test-Crashed {
    param([string]$LogPath)
    if (-not (Test-Path $LogPath)) { return $false }
    $tail = Get-Content $LogPath -Tail 2000 -ErrorAction SilentlyContinue
    return -not ($tail -match 'Exiting Game With Return Code')
}

# Separate a missing clean-exit marker from actual exception evidence. The
# crash logger creates a fresh, empty openshim_crash.log on every launch, so
# existence and mtime alone are not evidence that an exception occurred.
# A log of only [FIRST-CHANCE] lines records handled faults: with exit 0, no
# [CRASH] record and no fresh dump the session is not a crash.
function Get-TerminationKind {
    param(
        [string]$LogPath,
        [int]$ExitCode,
        [bool]$HasExceptionEvidence,
        [bool]$HasCrashRecord = $HasExceptionEvidence
    )

    # Only this session's BZLogger is bundled, so none means the game never got
    # as far as writing one. Exit codes and crash evidence still count.
    $hasLog = Test-Path -LiteralPath $LogPath
    if ($hasLog -and -not (Test-Crashed $LogPath)) {
        if ($HasExceptionEvidence) { return "clean-with-exception" }
        return "clean"
    }

    if ($HasExceptionEvidence) {
        if (-not $HasCrashRecord -and $ExitCode -eq 0) { return "clean-with-handled-faults" }
        return "crash-with-exception"
    }
    if ($ExitCode -eq 130) { return "interrupted-sigint" }
    if ($ExitCode -eq -1073741510) { return "interrupted-console-control" }
    if (-not $hasLog) { return "game-not-started" }
    return "abrupt-exit"
}

# Installed mods, so a bundle shows at once whether a map's dependency is on
# disk (2026-12-12: a BZP-T player without BZP exited at map load with nothing
# logged). Steam: the library's workshop\content\301650; GOG: <game>\mods.
# One line per item: id, file count, newest file time (UTC). Keep in step with
# write_workshop_inventory in openshim_wrap.sh.
function Write-WorkshopInventory {
    param([string]$GameDir, [string]$OutPath)
    try {
        $lines = @()
        $roots = @(
            @{ Label = "steam"; Path = Join-Path $GameDir "..\..\workshop\content\301650" },
            @{ Label = "mods";  Path = Join-Path $GameDir "mods" }
        )
        foreach ($root in $roots) {
            if (-not (Test-Path -LiteralPath $root.Path)) { $lines += "[$($root.Label)] (none)"; continue }
            $lines += "[$($root.Label)] $((Resolve-Path -LiteralPath $root.Path).Path)"
            foreach ($dir in (Get-ChildItem -LiteralPath $root.Path -Directory -ErrorAction SilentlyContinue | Sort-Object Name)) {
                $files = @(Get-ChildItem -LiteralPath $dir.FullName -File -Recurse -ErrorAction SilentlyContinue)
                # Sort, not Measure-Object -Maximum: Windows PowerShell 5.1 cannot measure DateTime.
                $newest = ($files | Sort-Object LastWriteTimeUtc | Select-Object -Last 1).LastWriteTimeUtc
                $stamp = if ($newest) { $newest.ToString("yyyy-MM-ddTHH:mm:ssZ") } else { "-" }
                $lines += "$($dir.Name) files=$($files.Count) newest=$stamp"
            }
        }
        $lines | Out-File -FilePath $OutPath -Encoding utf8
    } catch {
        Write-WrapLog "workshop inventory failed: $($_.Exception.Message)"
    }
}

# Short causes for the Discord line, read from OpenShim's own markers:
# [DEPS] a mission started without a required Workshop item, [ALERT] the
# engine's error alert text, [EXIT] the exit code the game passed to exit().
# Keep in step with diagnosis_hints in openshim_wrap.sh.
function Get-DiagnosisHints {
    param([string]$ShimLog)
    if (-not (Test-Path -LiteralPath $ShimLog)) { return "" }
    $hints = ""
    $deps = @(Select-String -LiteralPath $ShimLog -Pattern 'starts without required Workshop item (\d+)' -ErrorAction SilentlyContinue |
              ForEach-Object { $_.Matches[0].Groups[1].Value } | Select-Object -Unique)
    if ($deps.Count -gt 0) { $hints += " **MISSING MOD** $($deps -join ', ')" }
    $alert = Select-String -LiteralPath $ShimLog -Pattern '\[ALERT\] engine error alert \(game state -?\d+\): (.*)' -ErrorAction SilentlyContinue |
             Select-Object -Last 1
    if ($alert) {
        # No account name in a public channel line; Discord markup neutralised.
        $text = ($alert.Matches[0].Groups[1].Value -replace '(?i)[A-Z]:[\\/](Users|home)[\\/][^\\/]+', '%USERPROFILE%' `
                                                   -replace '/home/[^/]+', '%HOME%' `
                                                   -replace '[`*_~|]', ' ').Trim()
        if ($text.Length -gt 140) { $text = $text.Substring(0, 140) + "..." }
        $hints += " **ALERT** ``$text``"
    }
    $exit = Select-String -LiteralPath $ShimLog -Pattern '\[EXIT\] exit\((-?\d+)\)' -ErrorAction SilentlyContinue | Select-Object -Last 1
    if ($exit -and $exit.Matches[0].Groups[1].Value -ne "0") { $hints += " exit($($exit.Matches[0].Groups[1].Value))" }
    return $hints
}

function Get-MapName {
    param([string]$LogPath)
    if (-not (Test-Path $LogPath)) { return "unknown" }
    $hit = Select-String -Path $LogPath -Pattern 'Launching Network Game .*, Map ([^,]+)' `
                         -ErrorAction SilentlyContinue | Select-Object -Last 1
    if ($hit) { return $hit.Matches[0].Groups[1].Value.Trim() }
    return "unknown"
}

# Built on HttpClient, NOT Invoke-RestMethod -Form: the .bat runs `powershell`,
# which is Windows PowerShell 5.1 on every stock machine, and -Form only
# exists in PowerShell 6+. HttpClient is identical in both, and the explicit
# quotes on the part names force the RFC-style quoted Content-Disposition
# Discord expects (pwsh's -Form emits them unquoted).
function Send-Bundle {
    param([string]$FilePath, [string]$Message, [switch]$IsRetry)
    $conf = Get-Conf
    if (-not $conf.Webhook) { return $false }
    $client = $null
    try {
        Add-Type -AssemblyName System.Net.Http -ErrorAction SilentlyContinue
        $client = New-Object System.Net.Http.HttpClient
        $client.Timeout = [TimeSpan]::FromSeconds(300)
        $mp = New-Object System.Net.Http.MultipartFormDataContent
        $payload = @{ content = $Message } | ConvertTo-Json -Compress
        $sc = New-Object System.Net.Http.StringContent($payload, [System.Text.Encoding]::UTF8)
        $mp.Add($sc, '"payload_json"')
        $bytes = [System.IO.File]::ReadAllBytes($FilePath)
        $bc = New-Object System.Net.Http.ByteArrayContent(@(,$bytes))
        $bc.Headers.ContentType = New-Object System.Net.Http.Headers.MediaTypeHeaderValue("application/octet-stream")
        $name = [System.IO.Path]::GetFileName($FilePath)
        # Set the disposition by hand: the Add(name, fileName) overload also
        # emits an RFC 5987 filename* pair that double-encodes the quotes.
        $bc.Headers.ContentDisposition = New-Object System.Net.Http.Headers.ContentDispositionHeaderValue("form-data")
        $bc.Headers.ContentDisposition.Name = '"file1"'
        $bc.Headers.ContentDisposition.FileName = ('"{0}"' -f $name)
        $mp.Add($bc)
        $resp = $client.PostAsync($conf.Webhook, $mp).GetAwaiter().GetResult()
        if (-not $resp.IsSuccessStatusCode) {
            $code = [int]$resp.StatusCode
            $answer = ""
            try { $answer = $resp.Content.ReadAsStringAsync().GetAwaiter().GetResult() } catch { }
            $shown = $answer -replace '[\x00-\x1f]', ''
            if ($shown.Length -gt 300) { $shown = $shown.Substring(0, 300) }
            Write-WrapLog "upload failed: HTTP ${code}: $shown"
            if ($code -eq 429 -and -not $IsRetry) {
                # At most 60 s, so a launch is never held up for long.
                $wait = 5
                if ($answer -match '"retry_after"\s*:\s*(\d{1,6})') { $wait = [int]$Matches[1] + 1 }
                $wait = [Math]::Min($wait, 60)
                Write-WrapLog "rate limited; retrying once in ${wait}s"
                Start-Sleep -Seconds $wait
                return (Send-Bundle -FilePath $FilePath -Message $Message -IsRetry)
            }
            # The server answered and refused this bundle: Clear-Outbox counts
            # these. 408 and 429 are about the moment, not the bundle.
            $script:UploadRejected = ($code -ge 400 -and $code -lt 500 -and $code -ne 408 -and $code -ne 429)
            return $false
        }
        return $true
    } catch {
        Write-WrapLog "upload failed: $($_.Exception.Message)"
        return $false
    } finally {
        if ($client) { $client.Dispose() }
    }
}

function Move-ToOutbox {
    param([string]$FilePath, [string]$Message)
    New-Item -ItemType Directory -Force -Path $Outbox | Out-Null
    $dest = Join-Path $Outbox (Split-Path -Leaf $FilePath)
    Move-Item -Force $FilePath $dest
    $Message | Out-File -FilePath "$dest.msg" -Encoding utf8
    Write-WrapLog "upload failed; parked in $Outbox (retried on the next wrapped launch)"
}

# A bundle the server refuses (HTTP 4xx) this many times is deleted, so one
# bad bundle cannot block the queue forever.
$OutboxMaxRejections = 3

function Clear-Outbox {
    if (-not (Test-Path $Outbox)) { return }
    $parked = Get-ChildItem -File $Outbox -ErrorAction SilentlyContinue |
              Where-Object { $_.Name -like "*.zip" -or ($_.Name -like "*.zip.part*" -and $_.Name -notlike "*.msg" -and $_.Name -notlike "*.tries") }
    foreach ($f in $parked) {
        $msgFile = "$($f.FullName).msg"
        $msg = if (Test-Path $msgFile) { Get-Content $msgFile -Raw } else { "(retry) $($f.Name)" }
        $triesFile = "$($f.FullName).tries"
        $script:UploadRejected = $false
        if (Send-Bundle -FilePath $f.FullName -Message $msg) {
            Write-WrapLog "uploaded parked bundle $($f.Name)"
            Remove-Item -Force $f.FullName, $msgFile, $triesFile -ErrorAction SilentlyContinue
        } elseif ($script:UploadRejected) {
            $tries = 1
            if (Test-Path $triesFile) { $tries += [int](Get-Content $triesFile -Raw) }
            if ($tries -ge $OutboxMaxRejections) {
                Write-WrapLog "parked bundle $($f.Name) refused $tries times; deleting it (its message: $(($msg -replace '\s+', ' ').Trim()))"
                Remove-Item -Force $f.FullName, $msgFile, $triesFile -ErrorAction SilentlyContinue
            } else {
                Set-Content -Path $triesFile -Value $tries
                Write-WrapLog "parked bundle $($f.Name) refused ($tries/$OutboxMaxRejections); trying the next one"
            }
        } else {
            Write-WrapLog "parked bundle still not uploadable; leaving it"
            return
        }
    }
}

# The name the bundle carries must be the name the game itself uses -- the
# one every peer's BZLogger prints in its Adding Player lines. The session's
# own log states it outright ("Authenticated to BZRNet As S<steamid>:<name>"),
# and unlike the Adding Player lines that one only ever names the LOCAL
# player. The Steam persona in loginusers.vdf proved to be a login-time
# snapshot that matched nobody's in-game name.
# OpenShim writes logs\name; the stock game writes name in the game root.
# Prefer logs\ when both exist.
function Resolve-HarvestedPath {
    param([string]$GameDir, [string]$Name)
    if (-not $GameDir) { return $null }
    foreach ($rel in @((Join-Path "logs" $Name), $Name)) {
        $src = Join-Path $GameDir $rel
        if (Test-Path -LiteralPath $src) { return $src }
    }
    return $null
}

function Copy-Harvested {
    param([string]$GameDir, [string]$Name, [string]$DestDir, [string]$DestName = "")
    if (-not $DestName) { $DestName = $Name }
    $src = Resolve-HarvestedPath -GameDir $GameDir -Name $Name
    if (-not $src) { return $false }
    Copy-Item -Force -LiteralPath $src -Destination (Join-Path $DestDir $DestName)
    return $true
}

function Get-GamePlayerName([string]$GameDir) {
    if (-not $GameDir) { return $null }
    $log = Resolve-HarvestedPath -GameDir $GameDir -Name "BZLogger.txt"
    if (-not $log) { return $null }
    $hit = Select-String -Path $log -Pattern 'Authenticated to BZRNet As S\d+:(.+)$' |
           Select-Object -Last 1
    # OpenShim's repeat limiter quotes the line and appends a count; that
    # suffix is not part of the name.
    if ($hit) { return ($hit.Matches[0].Groups[1].Value -replace ' x\d+ in the last \d+s \(OpenShim rate-limits repeats\)\s*$', '').Trim() }
    return $null
}

# Fallback only, for a session that died before authenticating: the Steam
# persona of the "MostRecent" "1" block in Steam's config/loginusers.vdf.
function Get-SteamPlayerName([string]$GameDir) {
    if (-not $GameDir) { return $null }
    $m = [regex]::Match($GameDir, '^(.*?)[\\/]steamapps[\\/]')
    if (-not $m.Success) { return $null }
    $vdf = Join-Path $m.Groups[1].Value "config/loginusers.vdf"
    if (-not (Test-Path $vdf)) { return $null }
    $name = $null
    foreach ($line in (Get-Content $vdf -ErrorAction SilentlyContinue)) {
        if ($line -match '"PersonaName"\s+"([^"]+)"') { $name = $Matches[1] }
        elseif ($name -and $line -match '"MostRecent"\s+"1"') { return $name }
    }
    return $name
}

function New-BundleAndUpload {
    param([string]$GameDir, [string]$Snapshot, [string]$ShimSnapshot, [string]$StartUtc, [int]$ExitCode)

    $conf = Get-Conf
    # An explicit configured name still wins; otherwise the in-game name
    # from this session's own log, then the Steam persona, and the OS
    # account name only as a last resort. Sanitized because it lands in the
    # bundle filename.
    $player = $conf.Player
    if (-not $player) { $player = Get-GamePlayerName $GameDir }
    if (-not $player) { $player = Get-SteamPlayerName $GameDir }
    if (-not $player) { $player = $env:USERNAME }
    $player = $player -replace '[^A-Za-z0-9._-]', '-'
    $host_  = $env:COMPUTERNAME
    $stamp  = (Get-Date).ToUniversalTime().ToString("yyyyMMddTHHmmssZ")
    $bundle = Join-Path $Work "openshim_${player}_${stamp}"
    New-Item -ItemType Directory -Force -Path $bundle | Out-Null

    $offset = [int](Get-Date).Subtract((Get-Date).ToUniversalTime()).TotalSeconds
    @(
        "player=$player"
        "hostname=$host_"
        "start_utc=$StartUtc"
        "overrides=$($SessionOverrides -join ' ')"
        "crash_capture=$(Get-CrashCaptureStatus $GameDir)"
        "end_utc=$((Get-Date).ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ssZ'))"
        "end_local=$((Get-Date).ToString('yyyy-MM-ddTHH:mm:sszzz'))"
        "utc_offset_seconds=$offset"
        "game_exit_code=$ExitCode"
        "game_dir=$GameDir"
        "platform=windows"
        "wrapper_version=$WrapperVersion"
    ) | Out-File -FilePath (Join-Path $bundle "meta.txt") -Encoding utf8

    # The pre-launch snapshot is the whole point: this is the previous
    # session's log, which this launch has already overwritten. openshim.log
    # is opened with "w" each launch, so it needs the same treatment.
    if ($Snapshot -and (Test-Path $Snapshot)) {
        Copy-Item -Force $Snapshot (Join-Path $bundle "BZLogger.prelaunch.txt")
    }
    if ($ShimSnapshot -and (Test-Path $ShimSnapshot)) {
        Copy-Item -Force $ShimSnapshot (Join-Path $bundle "openshim.prelaunch.log")
    }
    if ($script:PrelaunchDir -and (Test-Path -LiteralPath $script:PrelaunchDir)) {
        Get-ChildItem -LiteralPath $script:PrelaunchDir -File | ForEach-Object {
            Copy-Item -Force -LiteralPath $_.FullName (Join-Path $bundle $_.Name)
        }
    }

    foreach ($f in @("BZLogger.txt", "winmm_proxy.log", "dsound_proxy.log",
                     "multi.ini", "openshim.log", "openshim_crash.log")) {
        # A launch that never starts the game leaves the previous session's
        # logs behind. multi.ini is settings, so its age does not matter.
        $src = Resolve-HarvestedPath -GameDir $GameDir -Name $f
        if ($src -and $f -ne "multi.ini" -and
            (Get-Item -LiteralPath $src).LastWriteTimeUtc -lt $SessionStart) {
            Write-WrapLog "skipping stale $f (predates this session)"
            continue
        }
        Copy-Harvested -GameDir $GameDir -Name $f -DestDir $bundle | Out-Null
    }
    # Files that persist after the session that wrote them, so with logging
    # off a bundle would ship YESTERDAY'S copy looking current (happened
    # 2026-08-03 with the capture ring). Only take them if written during this
    # session. Same rule for OpenShim minidumps: the splitter already handles
    # Discord's 10 MB cap. Besides the capture files: Ogre's renderer log, the
    # game's file-check logs (crc32*), and the opt-in netcode traces. The
    # in-game troubleshooting bundle already collects these; keep this list in
    # step with SESSION_LOG_FILES in openshim_wrap.sh.
    $sessionFiles = @(
        "bz_buffer_log.bin", "bz_buffer_log.meta.txt", "capture_verify.txt",
        "BZOgreLogfile.log", "crc32host.log", "crc32mission.log",
        "bzrnet_trace.jsonl", "bzrnet_session.json", "bz_relay_control.jsonl",
        "openshim_boot_stall.log"
    )
    foreach ($f in $sessionFiles) {
        $src = Resolve-HarvestedPath -GameDir $GameDir -Name $f
        if (-not $src) { continue }
        if ((Get-Item -LiteralPath $src).LastWriteTimeUtc -lt $SessionStart) {
            Write-WrapLog "skipping stale $f (predates this session)"
            continue
        }
        Copy-Item -Force -LiteralPath $src -Destination (Join-Path $bundle $f)
    }
    # bzloader.log, beside the exe, is the plugin host's log: when
    # plugins\openshim.dll fails to load, openshim.log is never written and
    # this is the only record of why. It is append-only across runs, so only
    # its tail rides along, and only if this session's loader wrote to it.
    $loaderLog = Resolve-HarvestedPath -GameDir $GameDir -Name "bzloader.log"
    if ($loaderLog) {
        if ((Get-Item -LiteralPath $loaderLog).LastWriteTimeUtc -lt $SessionStart) {
            Write-WrapLog "skipping stale bzloader.log (predates this session)"
        } else {
            Get-Content -LiteralPath $loaderLog -Tail 2000 -ErrorAction SilentlyContinue |
                Out-File -FilePath (Join-Path $bundle "bzloader.log") -Encoding utf8
        }
    }
    $logDir = Join-Path $GameDir "logs"
    $hasFreshDump = $false
    if (Test-Path -LiteralPath $logDir) {
        foreach ($dump in (Get-ChildItem -LiteralPath $logDir -File -ErrorAction SilentlyContinue |
                           Where-Object { $_.Name -like "openshim_crash_*.dmp" -or $_.Name -like "openshim_crash_*.log" })) {
            if ($dump.LastWriteTimeUtc -lt $SessionStart) {
                Write-WrapLog "skipping stale $($dump.Name) (predates this session)"
                continue
            }
            Copy-Item -Force -LiteralPath $dump.FullName -Destination (Join-Path $bundle $dump.Name)
            $hasFreshDump = $true
        }
    }

    # The wrapper's own log tail rides along so that a bundle that arrives
    # empty or odd explains itself instead of costing a support round-trip
    # (the 2026-08-02 meta.txt-only bundle took exactly that).
    if (Test-Path $WrapLog) {
        Get-Content $WrapLog -Tail 200 -ErrorAction SilentlyContinue |
            Out-File -FilePath (Join-Path $bundle "openshim_wrap.log.tail.txt") -Encoding utf8
    }

    $shimCrashSource = Resolve-HarvestedPath -GameDir $GameDir -Name "openshim_crash.log"
    $hasFreshCrashLog = $false
    if ($shimCrashSource) {
        $shimCrashInfo = Get-Item -LiteralPath $shimCrashSource
        $hasFreshCrashLog = $shimCrashInfo.Length -gt 0 -and
                            $shimCrashInfo.LastWriteTimeUtc -ge $SessionStart
    }
    $hasExceptionEvidence = $hasFreshCrashLog -or $hasFreshDump
    $hasCrashRecord = $hasFreshDump -or ($hasFreshCrashLog -and
        [bool](Select-String -LiteralPath $shimCrashSource -SimpleMatch '[CRASH]' -Quiet -ErrorAction SilentlyContinue))
    $terminationKind = Get-TerminationKind `
        -LogPath (Join-Path $bundle "BZLogger.txt") `
        -ExitCode $ExitCode `
        -HasExceptionEvidence $hasExceptionEvidence `
        -HasCrashRecord $hasCrashRecord
    @(
        "termination_kind=$terminationKind"
        "exception_evidence=$([int]$hasExceptionEvidence)"
    ) | Add-Content -LiteralPath (Join-Path $bundle "meta.txt") -Encoding utf8

    $statusFlag = switch ($terminationKind) {
        "clean"                { "" }
        "clean-with-exception" { " **EXCEPTION** (handled; game logged a clean exit)" }
        "clean-with-handled-faults" { " **HANDLED FAULTS** (first-chance only; exit 0, no crash record or dump)" }
        "game-not-started"     { " **GAME DID NOT START** (it wrote no log this session)" }
        "crash-with-exception" { " **CRASH** (non-empty OpenShim crash evidence)" }
        "interrupted-sigint"   { " **INTERRUPTED** (SIGINT)" }
        "interrupted-console-control" { " **INTERRUPTED** (console control event)" }
        default                { " **ABRUPT EXIT** (no clean-exit marker or crash evidence)" }
    }
    $map = Get-MapName (Join-Path $bundle "BZLogger.txt")

    Write-WorkshopInventory -GameDir $GameDir -OutPath (Join-Path $bundle "workshop_inventory.txt")

    # Menu-only sessions (no network game, no crash) teach nothing about the
    # netcode; a crash without a map line still goes.
    if ($map -eq "unknown" -and -not $statusFlag -and -not $conf.UploadMenu) {
        Write-WrapLog "no network game this session and no crash; OPENSHIM_UPLOAD_MENU=0 is set, skipping upload"
        Remove-Item -Recurse -Force $bundle
        return
    }

    # Hints only after the menu-only gate, so they never turn a skipped session into an upload.
    $statusFlag += Get-DiagnosisHints (Join-Path $bundle "openshim.log")
    $minutes = [int](((Get-Date).ToUniversalTime() - [datetime]::Parse($StartUtc).ToUniversalTime()).TotalMinutes)
    $message = "**$player** - map ``$map``, $minutes min, exit $ExitCode$statusFlag"

    # Compress-Archive is Deflate, not xz -- less effective on a 31 MB
    # BZLogger, but it is in the box on every supported Windows.
    $zip = "$bundle.zip"
    if (Test-Path $zip) { Remove-Item -Force $zip }
    Compress-Archive -Path (Join-Path $bundle "*") -DestinationPath $zip
    Remove-Item -Recurse -Force $bundle

    $size = (Get-Item $zip).Length
    Write-WrapLog "bundle $(Split-Path -Leaf $zip) is $([int]($size / 1024)) kB"

    if ($size -le $MaxPartBytes) {
        if (Send-Bundle -FilePath $zip -Message $message) {
            Write-WrapLog "uploaded"
            Remove-Item -Force $zip
        } else {
            Move-ToOutbox -FilePath $zip -Message $message
        }
        return
    }

    # Oversized: split into raw byte-range parts. The receiver reassembles with
    # `cmd /c copy /b part00+part01 bundle.zip`, or `cat` anywhere else.
    Write-WrapLog "bundle exceeds the webhook cap; splitting"
    $bytes = [System.IO.File]::ReadAllBytes($zip)
    $total = [math]::Ceiling($bytes.Length / $MaxPartBytes)
    for ($i = 0; $i -lt $total; $i++) {
        $start = $i * $MaxPartBytes
        $len = [math]::Min($MaxPartBytes, $bytes.Length - $start)
        $part = "$zip.part{0:d2}" -f $i
        $fs = [System.IO.File]::OpenWrite($part)
        $fs.Write($bytes, $start, $len)
        $fs.Close()
        $partMsg = "$message - part $($i + 1) of $total (reassemble with copy /b)"
        if (Send-Bundle -FilePath $part -Message $partMsg) {
            Remove-Item -Force $part
        } else {
            Move-ToOutbox -FilePath $part -Message $partMsg
        }
    }
    Remove-Item -Force $zip
}

# -- Main ---------------------------------------------------------------------

if ($Setup)  { exit (Invoke-Setup) }
if ($Status) { Show-Status; exit 0 }
if ($Retry)  { Clear-Outbox; exit 0 }

# Log what Steam actually handed us before anything can go wrong with it. When
# a launch fails there is otherwise no way to tell a mangled %command% (bad
# quoting, a trailing flag bound to the wrong parameter, a path that no longer
# exists) from a game that started and died.
Write-WrapLog ("=== run start === argc={0}" -f $(if ($Command) { $Command.Count } else { 0 }))
if ($Command) {
    for ($i = 0; $i -lt $Command.Count; $i++) {
        Write-WrapLog ("  arg[{0}] = {1}" -f $i, $Command[$i])
    }
}

if (-not $Command -or $Command.Count -eq 0) {
    Write-WrapLog "no command passed - Steam launch options are probably malformed"
    Write-Host "Usage: openshim_wrap.ps1 [-Setup|-Status|-Retry] | <game command...>"
    exit 0
}

# EVERYTHING before Start-Process is best-effort: the one job this wrapper
# must never fail at is launching the game. A tester's report of "crashing
# before the launcher opens" traced to exactly this stretch (the $Args
# parameter clobbered by PowerShell's automatic variable), so the whole
# pre-launch phase is now fenced.
$gameDir = ""
$snapshot = ""
$shimSnapshot = ""
$startUtc = (Get-Date).ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ")
$SessionStart = (Get-Date).ToUniversalTime()
$SessionOverrides = @()
try {
    New-Item -ItemType Directory -Force -Path $Work | Out-Null

    # Per-session BZ_* overrides, for switching A/B arms without editing the
    # Steam launch line: one KEY=VALUE per line in %APPDATA%\openshim\
    # openshim.env (OPENSHIM_ or BZ_ keys only - this file is a tuning knob, not a general
    # environment editor). The host switching BZ_GOV_START between
    # 16000/40000/80000 is the use this exists for. Every override is logged
    # and recorded in meta.txt so the bundle says which arm it was.
    $envFile = Join-Path $ConfDir "openshim.env"
    if (Test-Path -LiteralPath $envFile) {
        foreach ($line in (Get-Content $envFile)) {
            if ($line -match '^\s*((?:OPENSHIM_|BZ_)[A-Za-z0-9_]+)\s*=\s*(.*)$') {
                $k = $Matches[1]; $v = $Matches[2].Trim().Trim("'").Trim('"')
                Set-Item -Path "env:$k" -Value $v
                $SessionOverrides += "$k=$v"
                Write-WrapLog "session override: $k=$v (from openshim.env)"
            }
        }
    }

    $resolved = Resolve-SplitCommand -CommandArgs $Command
    if ($resolved -and $resolved.Count -gt 0) { $Command = $resolved }
    $gameDir = Get-GameDirFromCommand -CommandArgs $Command
    if (-not $gameDir) {
        Write-WrapLog "could not work out the game directory from the command line"
        Write-WrapLog "launching anyway; no bundle will be collected"
    }

    # Pre-launch: snapshot BZLogger and openshim.log before the game truncates them.
    if ($gameDir) {
        $bzPrev = Resolve-HarvestedPath -GameDir $gameDir -Name "BZLogger.txt"
        if ($bzPrev) {
            $snapshot = Join-Path $Work "BZLogger.prelaunch.$PID.txt"
            Copy-Item -Force -LiteralPath $bzPrev $snapshot
            Write-WrapLog "snapshotted the previous session's BZLogger"
        }
        $shimPrev = Resolve-HarvestedPath -GameDir $gameDir -Name "openshim.log"
        if ($shimPrev) {
            $shimSnapshot = Join-Path $Work "openshim.prelaunch.$PID.log"
            Copy-Item -Force -LiteralPath $shimPrev $shimSnapshot
            Write-WrapLog "snapshotted the previous session's openshim.log"
        }
        # These are rewritten every launch too, and the session that went
        # wrong is usually the previous one (a red screen gets quit and
        # relaunched). Keep its copies. Keep in step with PRELAUNCH_LOG_FILES
        # in openshim_wrap.sh.
        $script:PrelaunchDir = Join-Path $Work "prelaunch.$PID"
        foreach ($f in $PrelaunchLogFiles) {
            $prev = Resolve-HarvestedPath -GameDir $gameDir -Name $f
            if (-not $prev) { continue }
            New-Item -ItemType Directory -Force -Path $script:PrelaunchDir | Out-Null
            $dest = [IO.Path]::GetFileNameWithoutExtension($f) + ".prelaunch" + [IO.Path]::GetExtension($f)
            Copy-Item -Force -LiteralPath $prev (Join-Path $script:PrelaunchDir $dest)
            $age = (Get-Item -LiteralPath $prev).LastWriteTime.ToString("yyyy-MM-ddTHH:mm:ss")
            Write-WrapLog "snapshotted the previous session's $f (written $age)"
        }
    }

    # Anything parked from a previous run goes now, before the game saturates
    # the uplink.
    Clear-Outbox
} catch {
    Write-WrapLog "pre-launch wrapper step failed: $($_.Exception.Message)"
    Write-WrapLog "launching the game anyway"
}

# Run the game. Never let a wrapper failure stop someone playing.
$rc = 1
try {
    $exe = $Command[0]
    # Start the game with its own folder as the working directory: BZLogger.txt
    # is written relative to the cwd, so without this the game runs fine but
    # drops its log wherever the wrapper happened to be -- %LOCALAPPDATA%\
    # openshim via `cmd /c openshim_wrap.bat` -- and the bundle we upload contains
    # no BZLogger at all. Measured on Windows 11 2026-08-01: launched from
    # C:\Users the process starts but the game dir gets no BZLogger; with the
    # working directory set it appears immediately. Steam sets the directory
    # itself, which is why this only bites through the wrapper.
    # %command% can name Launcher\BZLauncher.exe rather than the game exe, and
    # the launcher's own folder is the wrong place to run from -- the game root
    # (the folder holding battlezone98redux.exe, and our winmm.dll) is right.
    # $gameDir is already root-corrected by Resolve-GameRoot; the fallback for
    # an unresolved $gameDir gets the same correction.
    $workDir = $gameDir
    if (-not $workDir) { $workDir = Resolve-GameRoot (Split-Path -Parent $exe) }
    if ($workDir -and -not (Test-Path -LiteralPath $workDir)) { $workDir = "" }
    if (-not $workDir) { Write-WrapLog "no working directory resolved; the game may not start" }
    else { Write-WrapLog "working directory: $workDir" }

    # Start-Process rejects an empty -ArgumentList, and %command% is often
    # just the exe path.
    $spArgs = @{ FilePath = $exe; PassThru = $true; Wait = $true }
    if ($Command.Count -gt 1) { $spArgs.ArgumentList = $Command[1..($Command.Count - 1)] }
    if ($workDir) { $spArgs.WorkingDirectory = $workDir }
    $proc = Start-Process @spArgs
    if ($proc) { $rc = $proc.ExitCode }
} catch {
    Write-WrapLog "FAILED TO LAUNCH THE GAME: $($_.Exception.Message)"
    Write-WrapLog "command was: $($Command -join ' ')"
}

# Steam's %command% is Launcher\BZLauncher.exe, which spawns
# battlezone98redux.exe and exits within seconds. -Wait therefore returns while
# the session is only just starting, so the wrapper would bundle a BZLogger
# with no games in it, find no "Exiting Game With Return Code", flag it a
# CRASH, upload that, and finish long before the real session ended. That is
# why testers saw crash-shaped bundles arrive and never got a normal one.
# Waiting on the game process itself is correct whichever exe Steam names: if
# %command% already was the game, it has exited by now and this returns at
# once.
$waited = 0
while ((Get-Process -Name battlezone98redux -ErrorAction SilentlyContinue) -and $waited -lt 43200) {
    if ($waited -eq 0) { Write-WrapLog "launcher returned; game still running - waiting for it to exit" }
    Start-Sleep -Seconds 5
    $waited += 5
}
if ($waited -gt 0) { Write-WrapLog "game process ended after a further $waited s" }

Write-WrapLog "game exited with $rc"

if ($gameDir) {
    try {
        New-BundleAndUpload -GameDir $gameDir -Snapshot $snapshot -ShimSnapshot $shimSnapshot -StartUtc $startUtc -ExitCode $rc
    } catch {
        Write-WrapLog "bundle collection failed: $($_.Exception.Message)"
        Write-WrapLog "the game session itself was unaffected"
    }
}
if ($snapshot -and (Test-Path $snapshot)) { Remove-Item -Force $snapshot }
if ($shimSnapshot -and (Test-Path $shimSnapshot)) { Remove-Item -Force $shimSnapshot }
if ($script:PrelaunchDir -and (Test-Path -LiteralPath $script:PrelaunchDir)) {
    Remove-Item -Recurse -Force -LiteralPath $script:PrelaunchDir -ErrorAction SilentlyContinue
}

exit $rc
