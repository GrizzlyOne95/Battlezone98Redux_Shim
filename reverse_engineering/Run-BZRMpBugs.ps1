# Stock multiplayer bug pack (coopflow\battleload\mpbugs.lua) on the private
# server: stages the mpbugs map, then runs one case through Run-BZRCoopMission.
#
#   MissionEnd  a mission result called on the host only (or on every peer, as
#               the control arm) and whether each guest's mission ends.
#   HostLeave   the host closes the game mid-mission; what the guests keep.
#   Weapons     one Daywrecker and one Splinter, from the host or a guest
#               (-ScenarioArgs @{ Launcher = 'guest' }): explosive lifetimes,
#               witness damage per owner and terrain per peer. Splinter extras
#               (-ScenarioArgs @{ SplinterDistances = 12,25; KillSplinter =
#               'launcher'|'receiver' }): lifetimes, close-ring witness loss
#               per owner (receiver / launcher ratio), and whether destroying
#               the deployed Splinter on one peer ends it on the others. Turns on the
#               MPAUTH trace (Docs\MPAUTH_* investigations) unless -NoTrace.
#   LockAllies  LockAllies(true) from Start(), then U/Y on every peer: whether
#               the ally box still opens (stock Redux resets the lock).
#   TurretAim   a deployed beam turret per peer, each shooting a raised, circling
#               target the other peer owns: base heading, turret heading and
#               pitch on both machines, and the beam damage on the target.
#   Snipe       each peer's player snipes a crewed AI tank it owns, then one the
#               other peer owns: kill count and kill message on every machine.
#   PrivateChat a long ally or whisper chat line and whether the receiving game
#               survives it. The fix has no switch: run -Expect Stock without
#               -OpenShimRepo, against an installed build that lacks it.
#
# -Expect Stock passes when the stock defect reproduces; -Expect Fixed passes
# when it is gone, so the same case serves as a regression test after a fix.
param([Parameter(Mandatory)][ValidateSet('MissionEnd','HostLeave','Weapons','LockAllies','TurretAim','PrivateChat','Snipe')][string]$Case,
      [ValidateRange(2,4)][int]$Clients = 2,
      [ValidateSet('Stock','Fixed')][string]$Expect = 'Stock',
      [hashtable]$ScenarioArgs = @{},
      [string]$Impair = '',
      [string]$Python = 'python',
      [switch]$AllowNoAudioEndpoint,
      # Run beside another session's game (see Run-BZRCoopMission.ps1).
      [switch]$AllowOtherGames,
      [switch]$MaxNetworkLogging,
      [switch]$NoTrace,
      # Reuse the prepared C:\BZRCoop instances instead of re-mirroring the install.
      [switch]$SkipPrepare,
      # Deploy this repository's Release build into the instances (with Prepare).
      [string]$OpenShimRepo = '',
      [string]$RunName = ('mpbugs-' + $Case.ToLower() + '-' + (Get-Date -Format 'yyyyMMdd-HHmmss')),
      [int]$InheritedLaunchLockOwner = 0)
$ErrorActionPreference = 'Stop'
$override = Join-Path 'C:\BZRCoop\runs' ($RunName + '-map')
& $Python (Join-Path $PSScriptRoot 'coopflow\battleload\prepare_battle_map.py') --output $override --map mpbugs
if ($LASTEXITCODE -ne 0) { throw 'Bug pack map staging failed.' }
$scenarioName = @{ MissionEnd = 'mpbugs-mission-end.ps1'; HostLeave = 'mpbugs-host-leave.ps1'; Weapons = 'mpbugs-weapons.ps1'; LockAllies = 'mpbugs-lock-allies.ps1'; TurretAim = 'mpbugs-turret-aim.ps1'; PrivateChat = 'mpbugs-private-chat.ps1'; Snipe = 'mpbugs-snipe.ps1' }[$Case]
# The clients inherit this process's environment.
if ($Case -eq 'Weapons' -and -not $NoTrace) { $env:OPENSHIM_TRACE_MPAUTH = '1' }
if ($Case -eq 'TurretAim') { $env:OPENSHIM_TRACE_TURRET_AIM = '1' }
# The Stock arm turns the case's OpenShim fix off in each instance's ini, so a
# fixed build still shows the stock defect. Needs Prepare (no -SkipPrepare).
$stockOff = @{ MissionEnd = 'Fixes.MissionEndSync=0'; Weapons = 'Fixes.DaywreckerArmoryCollision=0;Fixes.SplinterSync=0'; HostLeave = 'Fixes.HostLeave=0'; LockAllies = 'Network.AllyLockSurvivesStart=0'; TurretAim = 'Fixes.TurretRemoteAim=0'; Snipe = 'Fixes.SniperKillCredit=0' }[$Case]
if ($Expect -eq 'Stock' -and $stockOff) {
    if ($SkipPrepare) { throw "-Expect Stock for $Case writes the instance ini; drop -SkipPrepare." }
    $env:BZRCOOP_INI_SET = (@($env:BZRCOOP_INI_SET, $stockOff) | Where-Object { $_ }) -join ';'
}
$scenario = Join-Path $override $scenarioName
Copy-Item -LiteralPath (Join-Path $PSScriptRoot ('coopflow\scenarios\' + $scenarioName)) -Destination $scenario
$ScenarioArgs = $ScenarioArgs.Clone()
$ScenarioArgs.Expect = $Expect
& (Join-Path $PSScriptRoot 'Run-BZRCoopMission.ps1') -Mission mpbugs -Scenario $scenario `
    -MapListY 99 -ContentOverride $override -Clients $Clients -SkipPrepare:$SkipPrepare -MuteClients `
    -MaxNetworkLogging:$MaxNetworkLogging -RunName $RunName -Python $Python -Impair $Impair `
    -AllowNoAudioEndpoint:$AllowNoAudioEndpoint -AllowOtherGames:$AllowOtherGames `
    -InheritedLaunchLockOwner $InheritedLaunchLockOwner -HardTimeoutSeconds 1500 -OpenShimRepo $OpenShimRepo `
    -ScenarioArgs $ScenarioArgs
exit $LASTEXITCODE
