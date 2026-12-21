# Co-op producer build effects on the remote copy (OpenShim #1712, 'CP' kind 4).
# Any CR co-op mission whose host owns a deployed producer labelled $Producer
# (misn03cr: the Montana). Run with OPENSHIM_TEST_COOPPROD_PICK=<BuildOdf>: the
# owner's exu.SelectOne on its own producer then starts that build locally.
#   -Owner host (default): the host's labelled producer builds;
#   -Owner guest: the first guest spawns its own $GuestProducerOdf, deploys
#     it on the map's free $GuestGeyser, and builds on it.
# Every other peer (all guests, or the host and the other guests; -Clients 3
# covers a third player) must then see:
#   1. its copy of the producer shows the build (IsBusy), which
#      Producer::Simulate needs for the effect;
#   2. the build finishes exactly once: one new unit on each peer, and every
#      copy goes idle;
#   3. (host owner only) a producer killed mid-build refunds nothing on any
#      guest: their pool stays the host's.
param([int]$HostClient = 0, [int[]]$GuestClients = @(),
      [ValidateSet('host', 'guest')][string]$Owner = 'host',
      [string]$Producer = 'avrec3-1_recycler', [string]$GuestProducerOdf = 'avrecy', [string]$GuestGeyser = 'geyser1',
      [string]$BuildOdf = 'avturr', [int]$PoolScrap = 60)

$H = $HostClient
$Guests = if ($GuestClients.Count) { $GuestClients } elseif ($guestIndices) { @($guestIndices) } else { @(1) }
$Builder = if ($Owner -eq 'host') { $H } else { $Guests[0] }
$Observers = @(@($H) + $Guests | Where-Object { $_ -ne $Builder })
$script:CRFlowSkipParity = $true
if ($env:OPENSHIM_TEST_COOPPROD_PICK -ne $BuildOdf) { throw "set OPENSHIM_TEST_COOPPROD_PICK=$BuildOdf before the run" }
$exu = 'local x = package.loaded.exu or exu'
$count = "local n = 0 for h in AllObjects() do if GetOdf(h) == '$BuildOdf' and IsAlive(h) then n = n + 1 end end"

Invoke-CRFlowStep 'probes attached and mission running' {
    foreach ($i in @($H) + $Guests) {
        [void](Wait-CRFlowEvent $i attach -TimeoutSeconds 120)
        [void](Wait-CRFlow $i 'return role().ready and M ~= nil' -TimeoutSeconds 120)
    }
    $hr = Invoke-CRFlow $H 'return role()'
    if (-not $hr.authority) { throw "host has no authority" }
    $teams = @{ $H = [int]$hr.team }
    foreach ($g in $Guests) {
        $gr = Invoke-CRFlow $g 'return role()'
        if ($gr.authority) { throw "guest $g has authority" }
        $teams[$g] = [int]$gr.team
    }
    $script:BuilderTeam = $teams[$Builder]
    @{ owner = $Owner; builder = $Builder; builderTeam = $script:BuilderTeam; observers = ($Observers -join ',') }
}

Invoke-CRFlowStep 'sharing opted in on every client' {
    $bad = @()
    foreach ($i in @($H) + $Guests) {
        $r = Invoke-CRFlow $i "$exu return { ok = x and x.AllowCoopProductionSharing and x.AllowCoopProductionSharing(true) or false }"
        if (-not $r.ok) { $bad += $i }
    }
    if ($bad.Count) { throw "AllowCoopProductionSharing failed on client(s) $($bad -join ',') (fixture: is the staged exu.dll current?)" }
    @{ clients = (@($H) + $Guests).Count }
}

# Lua expression resolving the producer on any peer.
if ($Owner -eq 'host') {
    $find = "local r = GetHandle('$Producer')"
} else {
    $find = "local r = nil for h in AllObjects() do if GetOdf(h) == '$GuestProducerOdf' and GetTeamNum(h) == $($script:BuilderTeam) and IsAlive(h) then r = h end end"
}

if ($Owner -eq 'guest') {
    Invoke-CRFlowStep 'fixture: guest spawns and deploys its own producer' {
        # A Recycler deploys only on a free geyser; Goto(geyser) deploys on arrival.
        [void](Invoke-CRFlow $Builder "$exu local g = GetHandle('$GuestGeyser') assert(IsValid(g), 'no geyser $GuestGeyser') local p = GetPosition(g) p.x = p.x - 40 p.y = GetTerrainHeightAndNormal(p) local r = x.BuildSyncObject('$GuestProducerOdf', $($script:BuilderTeam), p) assert(IsAlive(r), 'no producer') Goto(r, g) return true")
        [void](Wait-CRFlow $Builder "$find return r and IsDeployed(r) and true" -TimeoutSeconds 90)
        foreach ($o in $Observers) { [void](Wait-CRFlow $o "$find return r and IsDeployed(r) and true" -TimeoutSeconds 20) }
        Start-Sleep -Seconds 4 # timeDeploy, before the producer can build
        @{ deployed = $true }
    }
}

Invoke-CRFlowStep 'fixture: producer deployed and idle, order cleared, pool set' {
    [void](Wait-CRFlow $Builder "$find return IsAlive(r) and IsDeployed(r) and not IsBusy(r) and true" -TimeoutSeconds 60)
    $team = $script:BuilderTeam
    [void](Invoke-CRFlow $H "SetMaxScrap($team, 200) SetScrap($team, $PoolScrap) SetPilot($team, 10) return true")
    if ($Builder -ne $H) { [void](Invoke-CRFlow $Builder "SetMaxScrap($team, 200) SetScrap($team, $PoolScrap) SetPilot($team, 10) return true") }
    [void](Invoke-CRFlow $Builder "$find Stop(r, 0) return true")
    foreach ($o in $Observers) { [void](Wait-CRFlow $o "return GetScrap($team) == $PoolScrap and true" -TimeoutSeconds 10) }
    Start-Sleep -Seconds 2
    $script:Count0 = @{}
    foreach ($i in @($H) + $Guests) { $script:Count0[$i] = [int](Invoke-CRFlow $i "$count return { n = n }").n }
    # The run summary is JSON: string keys only.
    $out = @{}
    foreach ($i in $script:Count0.Keys) { $out["n$i"] = $script:Count0[$i] }
    $out
}

Invoke-CRFlowStep 'build: every other peer''s copy shows the build' {
    [void](Invoke-CRFlow $Builder "$exu $find x.SelectOne(r) return true")
    $hb = try { Wait-CRFlow $Builder "$find return IsBusy(r) and { scrap = GetScrap($($script:BuilderTeam)) }" -TimeoutSeconds 8 } catch { $null }
    if (-not $hb) { throw 'owner never started its own pick (fixture)' }
    [void](Invoke-CRFlow $Builder "$exu if x.SelectNone then x.SelectNone() end return true")
    $out = @{ owner = $hb }
    foreach ($o in $Observers) {
        $ob = try { Wait-CRFlow $o "$find return IsBusy(r) and true" -TimeoutSeconds 4 } catch { $null }
        Add-CRFlowCheck "client $o copy is busy within 4 s of the owner build" ($null -ne $ob) @{ owner = $hb }
        $out["busy$o"] = ($null -ne $ob)
    }
    $out
}

Invoke-CRFlowStep 'finish: exactly one unit per peer, every copy idle' {
    [void](Wait-CRFlow $Builder "$find return not IsBusy(r) and true" -TimeoutSeconds 60)
    Start-Sleep -Seconds 4
    $out = @{}
    foreach ($i in @($H) + $Guests) {
        $n = [int](Invoke-CRFlow $i "$count return { n = n }").n
        Add-CRFlowCheck "client $i sees exactly one new unit (no duplicate)" ($n -eq $script:Count0[$i] + 1) @{ before = $script:Count0[$i]; after = $n }
        $out["n$i"] = $n
    }
    foreach ($o in $Observers) {
        $busy = (Invoke-CRFlow $o "$find return { b = IsBusy(r) }").b
        Add-CRFlowCheck "client $o copy idle after the build" (-not $busy) @{ busy = $busy }
    }
    $out
}

if ($Owner -eq 'host') {
    Invoke-CRFlowStep 'kill mid-build: guest pools stay the host pool (no refund)' {
        [void](Invoke-CRFlow $H "SetScrap(1, $PoolScrap) return true")
        Start-Sleep -Seconds 2
        [void](Invoke-CRFlow $H "$exu $find x.SelectOne(r) return true")
        [void](Wait-CRFlow $H "$find return IsBusy(r) and true" -TimeoutSeconds 8)
        [void](Invoke-CRFlow $H "$exu if x.SelectNone then x.SelectNone() end return true")
        $busy = @{}
        foreach ($g in $Guests) { $busy[$g] = try { Wait-CRFlow $g "$find return IsBusy(r) and true" -TimeoutSeconds 4 } catch { $null } }
        $paid = [int](Invoke-CRFlow $H 'return { s = GetScrap(1) }').s
        [void](Invoke-CRFlow $H "$find Damage(r, 100000) return true")
        $samples = @{}
        foreach ($g in $Guests) { $samples[$g] = @() }
        for ($i = 0; $i -lt 6; $i++) {
            Start-Sleep -Milliseconds 700
            foreach ($g in $Guests) { $samples[$g] += [int](Invoke-CRFlow $g 'return { s = GetScrap(1) }').s }
        }
        $hostAfter = [int](Invoke-CRFlow $H 'return { s = GetScrap(1) }').s
        foreach ($g in $Guests) {
            $maxGuest = ($samples[$g] | Measure-Object -Maximum).Maximum
            Add-CRFlowCheck "client $g copy was busy before the kill" ($null -ne $busy[$g]) @{}
            Add-CRFlowCheck "client $g pool never rises above the host pool after the kill" ($maxGuest -le [Math]::Max($paid, $hostAfter)) @{ paid = $paid; hostAfter = $hostAfter; guest = $samples[$g] }
            Add-CRFlowCheck "client $g pool settles on the host pool" ($samples[$g][-1] -eq $hostAfter) @{ host = $hostAfter; guest = $samples[$g][-1] }
        }
        @{ paid = $paid; hostAfter = $hostAfter }
    }
}
