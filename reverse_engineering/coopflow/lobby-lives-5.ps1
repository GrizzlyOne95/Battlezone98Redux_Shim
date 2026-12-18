# Lobby hook (Run-BZRCoopMission.ps1 -LobbyHook) for coop-respawn: clicks Player Lives until it reads 5.
# The scenario kills the guest twice before its last-life step. The advertised gameSettings carry lives in field 8.
for ($attempt = 0; $attempt -lt 8; $attempt++) {
    $livesSettings = Get-GameSettings
    if ($livesSettings -and $livesSettings[8] -eq '5') { break }
    Click $hostClient @(740, 329, 'C')
    $null = Wait-NewSettings $(if ($livesSettings) { $livesSettings[0] } else { '' })
}
$null = Wait-Until 'host-lives-5' { $s = Get-GameSettings; if ($s -and $s[8] -eq '5') { $s -join '*' } }
