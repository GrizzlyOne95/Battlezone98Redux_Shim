# EXU companion version handshake (#1336, ExtraUtilities #211): every peer runs the
# same OpenShim and the same EXU, so exu.AllPeersMatchExu() and
# exu.OpenShimAllPeersMatch() are true on every client, and each openshim.log has
# the change-only "[OSVER] companion ... all=1" line. Any CR co-op mission, 2+ clients.
# -Expect Mismatch is for a run where one instance's exu.dll was swapped for another
# build after Prepare: AllPeersMatchExu() is then false everywhere, OpenShim still matches.
param([int]$HostClient = 0, [ValidateSet('Match', 'Mismatch')][string]$Expect = 'Match',
      [int]$SettleSeconds = 30)
$H = $HostClient
$C = @(Get-CRFlowClientIndices)
$guests = @($C | Where-Object { $_ -ne $H })

Invoke-CRFlowStep 'probes attached; mission running on every client' {
    foreach ($client in $C) {
        $attached = Wait-CRFlowEvent $client attach -TimeoutSeconds 120
        if (-not $attached.bzfile) { throw "bzfile missing on c$client; no command channel" }
    }
    Wait-CRFlow $H 'return role().ready and M.coopMissionStarted' -TimeoutSeconds 120 | Out-Null
    foreach ($client in $guests) { Wait-CRFlow $client 'return role().ready and M.coopMissionStarted' -TimeoutSeconds 90 | Out-Null }
    'coopMissionStarted on all'
}

# The 'OV' message resends inside a window after join; give it time to settle.
Start-Sleep -Seconds $SettleSeconds

Invoke-CRFlowStep "EXU and OpenShim peer match on every client (expect $Expect)" {
    $rows = @()
    foreach ($client in $C) {
        $s = Invoke-CRFlow $client @'
local hasExu = type(exu) == "table" and type(exu.AllPeersMatchExu) == "function"
local hasOs = type(exu) == "table" and type(exu.OpenShimAllPeersMatch) == "function"
return { version = exu and exu.VERSION, hasExu = hasExu, hasOs = hasOs,
         exuMatch = hasExu and exu.AllPeersMatchExu() or nil,
         osMatch = hasOs and exu.OpenShimAllPeersMatch() or nil, players = #players() }
'@
        $rows += @{ client = $client; state = $s }
        Add-CRFlowCheck "c$client has exu.AllPeersMatchExu (EXU with #211)" ([bool]$s.hasExu) $s
        Add-CRFlowCheck "c$client sees all $($C.Count) players" ($s.players -eq $C.Count) $s
        Add-CRFlowCheck "c$client OpenShimAllPeersMatch() is true" ($s.osMatch -eq $true) $s
        $want = ($Expect -eq 'Match')
        Add-CRFlowCheck "c$client AllPeersMatchExu() is $want" ($s.exuMatch -eq $want) $s
    }
    $rows
}

Invoke-CRFlowStep 'openshim.log: [OSVER] companion line on every client' {
    $rows = @()
    $want = if ($Expect -eq 'Match') { 'all=1' } else { 'all=0' }
    foreach ($client in $C) {
        $log = Join-Path (Get-CRFlowClient $client).dir 'logs\openshim.log'
        $line = @(Select-String -LiteralPath $log -Pattern '\[OSVER\] companion peers=' -ErrorAction SilentlyContinue | Select-Object -Last 1)
        $text = if ($line.Count) { $line[0].Line } else { '' }
        Add-CRFlowCheck "c$client logged [OSVER] companion ... $want" ($text -match [regex]::Escape($want)) $text
        $rows += @{ client = $client; line = $text }
    }
    $rows
}
