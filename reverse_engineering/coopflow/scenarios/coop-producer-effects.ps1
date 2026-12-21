# Co-op producer build effects on the remote copy (OpenShim #1712, 'CP' kind 4).
# Any CR co-op mission whose host owns a deployed producer labelled $Producer
# (misn03cr: the Montana). Run with OPENSHIM_TEST_COOPPROD_PICK=<BuildOdf>: the
# host's exu.SelectOne on its own producer then starts that build locally.
#   1. the guest's copy of the host producer shows the build (IsBusy), which
#      Producer::Simulate needs for the effect;
#   2. the build finishes exactly once: one new unit on each peer, and the
#      guest's copy goes idle;
#   3. a producer killed mid-build refunds nothing on the guest: its pool stays
#      the host's.
# Not covered: a guest-owned producer seen on the host (same code path, other
# direction).
param([int]$HostClient = 0, [int]$GuestClient = 1,
      [string]$Producer = 'avrec3-1_recycler', [string]$BuildOdf = 'avturr',
      [int]$PoolScrap = 60)

$H, $G = $HostClient, $GuestClient
$script:CRFlowSkipParity = $true
if ($env:OPENSHIM_TEST_COOPPROD_PICK -ne $BuildOdf) { throw "set OPENSHIM_TEST_COOPPROD_PICK=$BuildOdf before the run" }
$exu = 'local x = package.loaded.exu or exu'
$count = "local n = 0 for h in AllObjects() do if GetOdf(h) == '$BuildOdf' and IsAlive(h) then n = n + 1 end end"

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

Invoke-CRFlowStep 'fixture: host producer deployed and idle, order cleared, pool set' {
    [void](Wait-CRFlow $H "local r = GetHandle('$Producer') return IsAlive(r) and IsDeployed(r) and not IsBusy(r) and true" -TimeoutSeconds 60)
    [void](Invoke-CRFlow $H "Stop(GetHandle('$Producer'), 0) SetMaxScrap(1, 200) SetScrap(1, $PoolScrap) SetPilot(1, 10) return true")
    [void](Wait-CRFlow $G "return GetScrap(1) == $PoolScrap and true" -TimeoutSeconds 10)
    Start-Sleep -Seconds 2
    $script:Count0 = @{
        host  = [int](Invoke-CRFlow $H "$count return { n = n }").n
        guest = [int](Invoke-CRFlow $G "$count return { n = n }").n }
    $script:Count0
}

Invoke-CRFlowStep 'build: the guest copy of the host producer shows the build' {
    [void](Invoke-CRFlow $H "$exu x.SelectOne(GetHandle('$Producer')) return true")
    $hb = try { Wait-CRFlow $H "return IsBusy(GetHandle('$Producer')) and { scrap = GetScrap(1) }" -TimeoutSeconds 8 } catch { $null }
    if (-not $hb) { throw 'host never started its own pick (fixture)' }
    [void](Invoke-CRFlow $H "$exu if x.SelectNone then x.SelectNone() end return true")
    $gb = try { Wait-CRFlow $G "return IsBusy(GetHandle('$Producer')) and true" -TimeoutSeconds 4 } catch { $null }
    Add-CRFlowCheck 'guest copy is busy within 4 s of the host build' ($null -ne $gb) @{ host = $hb }
    @{ host = $hb; guestBusy = ($null -ne $gb) }
}

Invoke-CRFlowStep 'finish: exactly one unit per peer, guest copy idle' {
    [void](Wait-CRFlow $H "return not IsBusy(GetHandle('$Producer')) and true" -TimeoutSeconds 60)
    Start-Sleep -Seconds 4
    $hn = [int](Invoke-CRFlow $H "$count return { n = n }").n
    $gn = [int](Invoke-CRFlow $G "$count return { n = n }").n
    $gIdle = (Invoke-CRFlow $G "return { b = IsBusy(GetHandle('$Producer')) }").b
    Add-CRFlowCheck 'host built exactly one' ($hn -eq $script:Count0.host + 1) @{ before = $script:Count0.host; after = $hn }
    Add-CRFlowCheck 'guest sees exactly one (no local duplicate)' ($gn -eq $script:Count0.guest + 1) @{ before = $script:Count0.guest; after = $gn }
    Add-CRFlowCheck 'guest copy idle after the build' (-not $gIdle) @{ busy = $gIdle }
    @{ host = $hn; guest = $gn; guestBusy = $gIdle }
}

Invoke-CRFlowStep 'kill mid-build: guest pool stays the host pool (no refund)' {
    [void](Invoke-CRFlow $H "SetScrap(1, $PoolScrap) return true")
    Start-Sleep -Seconds 2
    [void](Invoke-CRFlow $H "$exu x.SelectOne(GetHandle('$Producer')) return true")
    [void](Wait-CRFlow $H "return IsBusy(GetHandle('$Producer')) and true" -TimeoutSeconds 8)
    [void](Invoke-CRFlow $H "$exu if x.SelectNone then x.SelectNone() end return true")
    $gBusy = try { Wait-CRFlow $G "return IsBusy(GetHandle('$Producer')) and true" -TimeoutSeconds 4 } catch { $null }
    $paid = [int](Invoke-CRFlow $H 'return { s = GetScrap(1) }').s
    [void](Invoke-CRFlow $H "Damage(GetHandle('$Producer'), 100000) return true")
    $samples = @()
    for ($i = 0; $i -lt 6; $i++) {
        Start-Sleep -Milliseconds 700
        $samples += [int](Invoke-CRFlow $G 'return { s = GetScrap(1) }').s
    }
    $hostAfter = [int](Invoke-CRFlow $H 'return { s = GetScrap(1) }').s
    $maxGuest = ($samples | Measure-Object -Maximum).Maximum
    Add-CRFlowCheck 'guest copy was busy before the kill' ($null -ne $gBusy) @{}
    Add-CRFlowCheck 'guest pool never rises above the host pool after the kill' ($maxGuest -le [Math]::Max($paid, $hostAfter)) @{ paid = $paid; hostAfter = $hostAfter; guest = $samples }
    Add-CRFlowCheck 'guest pool settles on the host pool' ($samples[-1] -eq $hostAfter) @{ host = $hostAfter; guest = $samples[-1] }
    @{ paid = $paid; hostAfter = $hostAfter; guest = $samples }
}
