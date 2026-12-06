$ErrorActionPreference = 'Stop'
# The launch lock is per install: a holder on one game root never blocks another root.
$env:BZR_LAUNCH_LOCK_HELD = "$PID-nolaunch"
$GameRoot = $null
. "$PSScriptRoot\BZRHarness.ps1"
$steam = 'C:\Program Files (x86)\Steam\steamapps\common\Battlezone 98 Redux'
$gog = 'C:\Program Files (x86)\GOG Galaxy\Games\Battlezone 98 Redux'
if ((Get-BZRLaunchLockName $steam) -eq (Get-BZRLaunchLockName $gog)) { throw 'Steam and GOG share a lock name.' }
if ((Get-BZRLaunchLockName "$steam\") -ne (Get-BZRLaunchLockName $steam.ToUpperInvariant())) { throw 'Lock name depends on case or a trailing slash.' }
if ((Get-BZRLaunchLockName '') -ne 'Local\BZROpenShimGameLaunch') { throw 'No-root name changed.' }
$ps51 = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
$probe = { param($n) "`$m=New-Object Threading.Mutex(`$false,'$n'); if(`$m.WaitOne(500)){`$m.ReleaseMutex(); exit 0}else{exit 1}" }
$lease = Enter-BZRLaunchLock -TimeoutSeconds 1 -GameRoot $steam
try {
    & $ps51 -NoProfile -Command (& $probe (Get-BZRLaunchLockName $gog))
    if ($LASTEXITCODE -ne 0) { throw 'A Steam holder blocked the GOG lock.' }
    & $ps51 -NoProfile -Command (& $probe (Get-BZRLaunchLockName $steam))
    if ($LASTEXITCODE -ne 1) { throw 'A second Steam run got the Steam lock while it was held.' }
    if ($env:BZR_LAUNCH_LOCK_NAME -ne (Get-BZRLaunchLockName $steam)) { throw 'BZR_LAUNCH_LOCK_NAME not exported.' }
} finally { Exit-BZRLaunchLock $lease }
Write-Host '[PASS] Steam and GOG locks are independent; one install still serializes.'
