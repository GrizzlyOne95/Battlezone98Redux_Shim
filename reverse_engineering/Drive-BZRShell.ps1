# Drive the GOG shell (menus) in the background with posted clicks; captures land in %TEMP%\bzr-shell\<Label>.
# Use -GameArgs "-nointro", then "wait 18; key 27" to reach the main menu. Click positions are client pixels.
# Steps: "wait 5; shot a; click 640 400; key 27".
# Backs up and hash-restores openshim.ini, BZPLYR.DEF and ogre.cfg.
param([string]$Video = '', [string]$Label, [string]$Steps, [string]$Ini = '', [string]$Env = '', [string]$GameArgs = '')
$ErrorActionPreference = 'Stop'
$g = 'C:\Program Files (x86)\GOG Galaxy\Games\Battlezone 98 Redux'
. "$PSScriptRoot\BZRWindowInput.ps1"
. "$PSScriptRoot\BZRHarness.ps1"
$out = Join-Path $env:TEMP "bzr-shell\$Label"
New-Item -ItemType Directory -Force $out | Out-Null
$lock = "$g\bzr_livetest.lock"
if (Test-Path $lock) { throw "lock held: $(Get-Content $lock)" }
"shell drive $Label | $(Get-Date -Format o) | pid $PID" | Set-Content $lock
$files = @("$g\openshim\openshim.ini", "$g\BZPLYR.DEF", "$g\ogre.cfg") | Where-Object { Test-Path $_ }
foreach ($f in $files) { Copy-Item $f (Join-Path $out ((Split-Path $f -Leaf) + '.bak')) -Force }
$proc = $null
try {
    if ($Video) { $c = [IO.File]::ReadAllText("$g\ogre.cfg"); $c = $c -replace '(?m)^Video Mode=[^\r\n]*', "Video Mode=$Video @ 32-bit colour" -replace '(?m)^Full Screen=Yes', 'Full Screen=No'; [IO.File]::WriteAllText("$g\ogre.cfg", $c) }
    foreach ($kv in ($Ini -split ';' | Where-Object { $_ })) {
        $sk, $v = $kv -split '=', 2; $s, $k = $sk -split '/', 2
        $p = "$g\openshim\openshim.ini"; $t = [IO.File]::ReadAllText($p)
        $sec = [regex]::Match($t, "(?ms)^\[$s\][^\r\n]*\r?\n.*?(?=^\[|\z)")
        if (-not $sec.Success) { throw "no section $s" }
        $body = $sec.Value
        if ($body -match "(?m)^\s*$k\s*=") { $body = [regex]::Replace($body, "(?m)^\s*$k\s*=[^\r\n]*", "$k=$v") }
        else { $body = [regex]::Replace($body, "^([^\r\n]*\r?\n)", "`${1}$k=$v`r`n") }
        [IO.File]::WriteAllText($p, $t.Remove($sec.Index, $sec.Length).Insert($sec.Index, $body))
    }
    $env:BZR_FORCE_WINDOWED = '1'; $env:OPENSHIM_RUN_IN_BACKGROUND = '1'
    foreach ($kv in ($Env -split ';' | Where-Object { $_ })) { $k, $v = $kv -split '=', 2; Set-Item "env:$k" $v }
    $a = @{ FilePath = "$g\battlezone98redux.exe"; WorkingDirectory = $g; PassThru = $true }
    if ($GameArgs) { $a.ArgumentList = $GameArgs }
    $proc = Start-BZRGameProcess @a
    foreach ($step in ($Steps -split ';' | ForEach-Object { $_.Trim() } | Where-Object { $_ })) {
        $w = $step -split '\s+'
        if ($proc.HasExited) { Write-Host "game exited before '$step' code=$($proc.ExitCode)"; break }
        switch ($w[0]) {
            'wait'  { Start-Sleep -Seconds ([double]$w[1]) }
            'shot'  { Save-BZRClientCapture $proc.Id (Join-Path $out "$($w[1]).png") | Out-Null }
            'click' { Send-BZRClientClick $proc.Id ([int]$w[1]) ([int]$w[2]) | Out-Null; Start-Sleep -Milliseconds 700 }
            'key'   { Send-BZRClientKey $proc.Id ([int]$w[1]) | Out-Null; Start-Sleep -Milliseconds 700 }
        }
    }
}
finally {
    if ($proc -and -not $proc.HasExited) { Stop-Process -Id $proc.Id -Force; $proc.WaitForExit(15000) | Out-Null }
    Start-Sleep -Seconds 1
    Copy-Item "$g\logs\openshim.log" $out -Force -ErrorAction SilentlyContinue
    foreach ($f in $files) { Copy-Item (Join-Path $out ((Split-Path $f -Leaf) + '.bak')) $f -Force }
    Remove-Item $lock -Force
}
