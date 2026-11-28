<#
.SYNOPSIS
Turns a player's Hitch Logging capture into one hitch report.

.DESCRIPTION
Finds the newest logs\openshim_frames_<label>_<pid>.bin (written with Options ->
Diagnostics -> Hitch Logging, or [Diagnostics] HitchLog = 1) and the
openshim_cpu_samples_<label>_<pid>.bin with the same label and pid, copies them
to OutputDir and runs analyze_frame_hitches.py with --samples. The report starts
with the [Frames][Mission] lines from openshim.log when that file is present.
The logs folder is only read.

.PARAMETER LogsDir
Folder holding the capture. Default: the GOG game's logs folder.

.PARAMETER OutputDir
Where the copies and hitch-report-<label>.txt go. Default: <temp>\openshim-hitch-log.

.PARAMETER ProcessId
Use the capture of this game process id instead of the newest one (alias -Pid;
the parameter cannot be named Pid because $PID is a read-only variable).

.EXAMPLE
.\Analyze-HitchLog.ps1
Newest capture in the GOG logs folder.
#>
[CmdletBinding()]
param(
    [string]$LogsDir = '',
    [string]$OutputDir = '',
    [Alias('Pid')][int]$ProcessId = 0,
    [string]$Python = 'python'
)
$ErrorActionPreference = 'Stop'

# Computed here, not as parameter defaults ($PSScriptRoot/env are not reliable there).
if (-not $LogsDir) { $LogsDir = 'C:\Program Files (x86)\GOG Galaxy\Games\Battlezone 98 Redux\logs' }
if (-not $OutputDir) { $OutputDir = Join-Path ([IO.Path]::GetTempPath()) 'openshim-hitch-log' }
$Repo = Split-Path -Parent $PSScriptRoot

if (-not (Test-Path -LiteralPath $LogsDir -PathType Container)) { throw "LogsDir not found: $LogsDir" }
$frameFile = @(Get-ChildItem -LiteralPath $LogsDir -Filter 'openshim_frames_*.bin' -File |
    Where-Object { $_.Name -match '^openshim_frames_(.+)_(\d+)\.bin$' -and ($ProcessId -eq 0 -or [int]$Matches[2] -eq $ProcessId) } |
    Sort-Object @{ Expression = { $_.Name -like 'openshim_frames_hitchlog_*' }; Descending = $true }, @{ Expression = 'LastWriteTime'; Descending = $true })[0]
if (-not $frameFile) { throw "no openshim_frames_*.bin in $LogsDir (turn on Options -> Experimental -> Hitch Logging first)" }
$null = $frameFile.Name -match '^openshim_frames_(.+)_(\d+)\.bin$'
$label = $Matches[1]; $gp = $Matches[2]
Write-Host "using capture label=$label pid=$gp"

New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null
$copies = @{}
foreach ($kind in 'frames', 'cpu_samples', 'va') {
    $ext = if ($kind -eq 'va') { 'csv' } else { 'bin' }
    $name = "openshim_${kind}_${label}_$gp.$ext"
    $src = Join-Path $LogsDir $name
    if (Test-Path -LiteralPath $src) {
        Copy-Item -LiteralPath $src -Destination (Join-Path $OutputDir $name) -Force
        $copies[$kind] = Join-Path $OutputDir $name
    }
}
if (-not $copies.ContainsKey('cpu_samples')) { Write-Warning "no openshim_cpu_samples_${label}_$gp.bin; reporting frame times only" }

$report = Join-Path $OutputDir "hitch-report-$label.txt"
$analyzer = Join-Path $Repo 'reverse_engineering\analyze_frame_hitches.py'
$argList = @('-I', $analyzer, $copies['frames'])
if ($copies.ContainsKey('cpu_samples')) { $argList += @('--samples', $copies['cpu_samples']) }
if ($copies.ContainsKey('va')) { $argList += @('--va', $copies['va']) }
$header = @("# Hitch log: label=$label pid=$gp logs=$LogsDir", '# Mission summaries from openshim.log:')
$runLog = Join-Path $LogsDir 'openshim.log'
if (Test-Path -LiteralPath $runLog) {
    try { $header += @(Select-String -LiteralPath $runLog -Pattern '\[Frames\]\[Mission\]' -ErrorAction Stop | Where-Object { $_.Line -match "pid:$gp[ \]]" } | ForEach-Object { $_.Line }) }
    catch { Write-Warning "could not read ${runLog}: $_" }
}
$header += ''
$header | Set-Content -LiteralPath $report
# Continue locally: under Stop, PS 5.1 turns the analyzer's first stderr line into a terminating error.
$prevEap = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
try { & $Python @argList 2>&1 | ForEach-Object { "$_" } | Add-Content -LiteralPath $report; $pyExit = $LASTEXITCODE }
finally { $ErrorActionPreference = $prevEap }
if ($pyExit -ne 0) { throw "analyzer exited $pyExit (see $report)" }
Write-Output $report
