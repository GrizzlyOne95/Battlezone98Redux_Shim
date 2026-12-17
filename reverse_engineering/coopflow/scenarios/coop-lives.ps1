# The lobby's Player Lives reach the host and the guest in CR co-op. As is, the
# host's number applies and the guest uses it up; with
# -LobbyHook coopflow\lobby-lives-inf.ps1 both players die more often and play on.
param([int]$HostClient = 0, [int]$GuestClient = 1, [int]$Deaths = 7, [int]$RespawnTimeout = 45)
$H, $G = $HostClient, $GuestClient
$script:CRFlowSkipParity = $true   # deaths and respawns are per-client by design

function Get-LivesState([int]$Client) {
    Invoke-CRFlow $Client 'local s = CRCoop.GetRespawn().GetState(); return { respawns = s.respawns, left = s.livesLeft, how = s.lastRespawn and s.lastRespawn.how, out = CRCoop.IsOutOfLives(), lives = CRCoop.GetLivesPerPlayer() or 0, native = exu.GetLives() }'
}
# Kills the player (craft, then the ejected pilot) until CRCoop counts a respawn.
function Invoke-PlayerDeath([int]$Client) {
    $before = Get-LivesState $Client
    $deadline = (Get-Date).AddSeconds($RespawnTimeout)
    Invoke-CRFlow $Client 'kill(me()); return true' | Out-Null
    while ((Get-Date) -lt $deadline) {
        Start-Sleep -Milliseconds 700
        $s = Get-LivesState $Client
        if ([int]$s.respawns -gt [int]$before.respawns -or $s.out) { return $s }
        if ([int]$s.native -eq [int]$before.native) { Invoke-CRFlow $Client 'if IsValid(me()) then kill(me()) end; return true' | Out-Null }
    }
    throw "client $Client did not respawn: $(ConvertTo-Json (Get-LivesState $Client) -Compress)"
}

$script:coopLives = 0   # 0 = unlimited
Invoke-CRFlowStep 'both clients have the same lobby lives' {
    Wait-CRFlowEvent $H attach -TimeoutSeconds 120 | Out-Null
    Wait-CRFlowEvent $G attach -TimeoutSeconds 120 | Out-Null
    Wait-CRFlow $H 'return M.coopMissionStarted and role().ready' -TimeoutSeconds 120 | Out-Null
    Start-Sleep -Seconds 3
    $a, $b = (Get-LivesState $H), (Get-LivesState $G)
    if ([int]$a.lives -ne [int]$b.lives) { throw "host $($a.lives), guest $($b.lives)" }
    $script:coopLives = [int]$a.lives
    @{ host = $a; guest = $b }
}
Invoke-CRFlowStep 'keep the mission alive (test assist)' {
    # A death during CR's dropship opening upsets the engine's film camera; players cannot die in there.
    foreach ($client in $H, $G) { Wait-CRFlow $client 'return type(M.dropin) ~= "table" or M.dropin.released or M.dropin.phase == "done"' -TimeoutSeconds 90 | Out-Null }
    Invoke-CRFlow $H @'
every('protect', 1, function()
    for _, k in ipairs({ "solar1", "solar2", "solar3", "solar4", "launch", "avrecycler", "rescue1", "rescue2", "avrec", "lemnos" }) do
        if M[k] then heal(M[k]) end
    end
    clearAroundPlayers(5, nil, 500)
end)
return true
'@ | Out-Null
    'protected'
}
if ($script:coopLives -eq 0) {
    foreach ($c in $G, $H) {
        Invoke-CRFlowStep "unlimited: client $c dies $Deaths times and keeps playing" {
            $log = @()
            for ($i = 0; $i -lt $Deaths; $i++) {
                $s = Invoke-PlayerDeath $c
                $log += "$($s.how)/$($s.native)"
                if ($s.out) { throw "out of lives after $($i + 1) deaths: $($log -join ' ')" }
                Start-Sleep -Seconds 2
            }
            @{ deaths = $log; state = Get-LivesState $c }
        }
    }
} else {
    Invoke-CRFlowStep "guest uses up its $($script:coopLives) lives -> mission fails on both clients" {
        for ($i = 1; $i -le $script:coopLives; $i++) {
            $s = Invoke-PlayerDeath $G
            if ([bool]$s.out -ne ($i -eq $script:coopLives)) { throw "death $i of $($script:coopLives): out=$($s.out)" }
            Start-Sleep -Seconds 2
        }
        $a = Wait-CRFlowOp $H FailMission -TimeoutSeconds 30
        $b = Wait-CRFlowOp $G FailMission -TimeoutSeconds 30
        @{ lives = $script:coopLives; hostFail = $a.t; guestFail = $b.t }
    }
}
