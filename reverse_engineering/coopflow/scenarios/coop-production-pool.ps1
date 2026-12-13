# Co-op production sharing over the network (OpenShim #1054 + 'C','P' sync).
# Any CR co-op mission whose host owns a deployed producer labelled $Producer
# (misn03cr: the Montana). Run with OPENSHIM_TEST_COOPPROD_PICK=<BuildOdf> in
# the environment: the guest's exu.SelectOne on the host producer then fires
# the same SetActiveMode hook a player's build click reaches (no focused input).
#   1. the host's Team 1 pool reaches the guest (Team 1 and the guest's team);
#   2. a guest pick on the host's producer starts the build on the host and the
#      shared pool pays for it;
#   3. a guest's change to its own team reaches the host pool; a guest's change
#      to Team 1 does not (the host owns Team 1).
param([int]$HostClient = 0, [int]$GuestClient = 1,
      [string]$Producer = 'avrec3-1_recycler', [string]$BuildOdf = 'avturr',
      [int]$PoolScrap = 40)

$H, $G = $HostClient, $GuestClient
$script:CRFlowSkipParity = $true
if ($env:OPENSHIM_TEST_COOPPROD_PICK -ne $BuildOdf) { throw "set OPENSHIM_TEST_COOPPROD_PICK=$BuildOdf before the run" }
$exu = 'local x = package.loaded.exu or exu'

Invoke-CRFlowStep 'probes attached and mission running' {
    foreach ($i in @($H, $G)) {
        [void](Wait-CRFlowEvent $i attach -TimeoutSeconds 120)
        [void](Wait-CRFlow $i 'return role().ready and M ~= nil' -TimeoutSeconds 120)
    }
    $hr = Invoke-CRFlow $H 'return role()'
    $gr = Invoke-CRFlow $G 'return role()'
    if (-not $hr.authority -or $gr.authority) { throw "authority host=$($hr.authority) guest=$($gr.authority)" }
    $script:GuestTeam = [int]$gr.team
    @{ hostTeam = $hr.team; guestTeam = $gr.team }
}

Invoke-CRFlowStep 'sharing opted in on both clients' {
    $h = Invoke-CRFlow $H "$exu return { ok = x and x.AllowCoopProductionSharing and x.AllowCoopProductionSharing(true) or false }"
    $g = Invoke-CRFlow $G "$exu return { ok = x and x.AllowCoopProductionSharing and x.AllowCoopProductionSharing(true) or false }"
    if (-not $h.ok -or -not $g.ok) { throw "AllowCoopProductionSharing host=$($h.ok) guest=$($g.ok) (fixture)" }
    @{ host = $h.ok; guest = $g.ok }
}

Invoke-CRFlowStep 'fixture: host producer deployed and idle' {
    $p = Wait-CRFlow $H "local r = GetHandle('$Producer') return IsAlive(r) and IsDeployed(r) and not IsBusy(r) and { team = GetTeamNum(r) }" -TimeoutSeconds 60
    if ([int]$p.team -ne 1) { throw "producer team $($p.team), expected 1 (fixture)" }
    $p
}

Invoke-CRFlowStep 'pool: host Team 1 reaches the guest' {
    [void](Invoke-CRFlow $H "SetMaxScrap(1, 200) SetScrap(1, $PoolScrap) SetPilot(1, 10) return true")
    $seen = Wait-CRFlow $G "local a, b = GetScrap(1), GetScrap($script:GuestTeam) return a == $PoolScrap and b == $PoolScrap and { team1 = a, own = b, pilots = GetPilot(1) }" -TimeoutSeconds 10
    Add-CRFlowCheck "guest sees the host pool ($PoolScrap) on Team 1 and its own team" ($null -ne $seen) $seen
    $seen
}

Invoke-CRFlowStep 'fixture: clear the mission order (priority-1 orders block selection)' {
    # GameObject::CanCommand (Redux 0x004DBC80, the selection gate) refuses a
    # unit whose current command has priority != 0; misn03 orders the Montana.
    [void](Invoke-CRFlow $H "Stop(GetHandle('$Producer'), 0) return true")
    Start-Sleep -Seconds 2
    @{ host = (Invoke-CRFlow $H "return { cmd = GetCurrentCommand(GetHandle('$Producer')) }").cmd
       guest = (Invoke-CRFlow $G "return { cmd = GetCurrentCommand(GetHandle('$Producer')) }").cmd }
}

Invoke-CRFlowStep 'build: guest pick on the host producer, paid by the pool' {
    $before = Invoke-CRFlow $H 'return { scrap = GetScrap(1) }'
    $sel = Invoke-CRFlow $G "$exu local r = GetHandle('$Producer') x.SelectOne(r) return { found = r ~= nil, alive = IsAlive(r), team = GetTeamNum(r) }"
    if (-not $sel.found) { throw "guest cannot resolve '$Producer' (fixture)" }
    $after = try { Wait-CRFlow $H "local r = GetHandle('$Producer') return IsBusy(r) and { scrap = GetScrap(1) }" -TimeoutSeconds 10 } catch { $null }
    $spent = if ($after) { [int]$before.scrap - [int]$after.scrap } else { 0 }
    Add-CRFlowCheck 'host producer started the guest pick' ($null -ne $after) @{ after = $after; guestSelect = $sel }
    Add-CRFlowCheck 'the shared pool paid for it' ($spent -gt 0) @{ before = $before.scrap; after = $after.scrap; spent = $spent }
    if (-not $after) {
        # Control: the host selects its own producer (the test pick then builds
        # locally). Host builds + guest did not = the guest's remote copy fails
        # the selection gate; neither = the fixture.
        [void](Invoke-CRFlow $H "$exu x.SelectOne(GetHandle('$Producer')) return true")
        $ctl = try { Wait-CRFlow $H "return IsBusy(GetHandle('$Producer')) and { scrap = GetScrap(1) }" -TimeoutSeconds 8 } catch { $null }
        Add-CRFlowCheck 'control: host selecting its own producer starts the pick' ($null -ne $ctl) $ctl
        throw "the host producer never started the guest pick (guest select: $(ConvertTo-Json $sel -Compress); host control built: $($null -ne $ctl))"
    }
    Start-Sleep -Seconds 3
    $guest = Invoke-CRFlow $G "return { team1 = GetScrap(1), own = GetScrap($script:GuestTeam) }"
    Add-CRFlowCheck 'guest pool follows the spend' ([int]$guest.team1 -eq [int]$after.scrap -and [int]$guest.own -eq [int]$after.scrap) $guest
    [void](Invoke-CRFlow $G "$exu if x.SelectNone then x.SelectNone() end return true")
    @{ before = $before; after = $after; guest = $guest }
}

Invoke-CRFlowStep 'delta: guest own-team change reaches the host; a Team 1 change does not' {
    Start-Sleep -Seconds 2
    $base = [int](Invoke-CRFlow $H 'return { s = GetScrap(1) }').s
    [void](Invoke-CRFlow $G "AddScrap($script:GuestTeam, 5) return true")
    $up = Wait-CRFlow $H "return GetScrap(1) == $($base + 5) and { s = GetScrap(1) }" -TimeoutSeconds 10
    Add-CRFlowCheck 'guest own-team +5 reaches the host pool' ($null -ne $up) @{ base = $base; now = (Invoke-CRFlow $H 'return { s = GetScrap(1) }').s }
    [void](Invoke-CRFlow $G 'AddScrap(1, 7) return true')
    Start-Sleep -Seconds 4
    $host1 = [int](Invoke-CRFlow $H 'return { s = GetScrap(1) }').s
    $guest1 = [int](Invoke-CRFlow $G 'return { s = GetScrap(1) }').s
    Add-CRFlowCheck 'guest Team 1 change is not forwarded, and the host pool overwrites it' ($host1 -eq $base + 5 -and $guest1 -eq $host1) @{ host = $host1; guest = $guest1 }
    # A guest-team change that runs on every peer (mission Lua, a silo built
    # on every machine) must count once: the guest's delta carries it and the
    # host drops its own copy.
    [void](Invoke-CRFlow $H "AddScrap($script:GuestTeam, 10) return true")
    [void](Invoke-CRFlow $G "AddScrap($script:GuestTeam, 10) return true")
    Start-Sleep -Seconds 4
    $host2 = [int](Invoke-CRFlow $H 'return { s = GetScrap(1) }').s
    $guest2 = [int](Invoke-CRFlow $G 'return { s = GetScrap(1) }').s
    Add-CRFlowCheck 'a guest-team change run on both peers counts once' ($host2 -eq $host1 + 10 -and $guest2 -eq $host2) @{ before = $host1; host = $host2; guest = $guest2 }
    if ($host2 -ne $host1 + 10) { throw "guest-team change on both peers moved the pool by $($host2 - $host1), not 10" }
    @{ base = $base; host = $host1; guest = $guest1; bothPeers = $host2 }
}
