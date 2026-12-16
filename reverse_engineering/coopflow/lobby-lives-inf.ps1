# Lobby hook (Run-BZRCoopMission.ps1 -LobbyHook): clicks Player Lives until it reads Inf.
# The advertised gameSettings carry lives in field 8; OpenShim's Inf step is 6.
for ($attempt = 0; $attempt -lt 8; $attempt++) {
    $livesSettings = Get-GameSettings
    if ($livesSettings -and $livesSettings[8] -eq '6') { break }
    Click $hostClient @(740, 329, 'C')
    $null = Wait-NewSettings $(if ($livesSettings) { $livesSettings[0] } else { '' })
}
$null = Wait-Until 'host-lives-inf' { $s = Get-GameSettings; if ($s -and $s[8] -eq '6') { $s -join '*' } }
