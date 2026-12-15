# Deployed turret aim on other machines (mpbugs map, Run-BZRMpBugs.ps1 -Case TurretAim).
#
# Stock: a deployed turret tank sends no steer and no pitch. On every machine
# but its owner's the base spins with the turret, and a beam is level, so it
# misses a raised target there (the target's owner decides the damage).
#
# Each peer owns one avturr with flash cannons (a beam) and the raised target
# circling the other peer's turret. OPENSHIM_TRACE_TURRET_AIM logs, on each
# peer and for both turrets, the world heading of the root and of the base, the
# turret's local heading, and the pitch input.
param([ValidateSet('Stock','Fixed')][string]$Expect = 'Stock',
      [int]$HostClient = 0,
      [string]$Weapon = 'gflashgn',
      [int]$Distance = 60, [int]$Height = 25, [double]$Rate = 0.35,
      [int]$Seconds = 25)

$guest = @(Get-CRFlowClientIndices | Where-Object { $_ -ne $HostClient })[0]
$C = @($HostClient, $guest)
$script:CRFlowSkipParity = $true # Not a presentation-stream case.
$site = @{}
$site[$HostClient] = @{ x = 2460; z = 2900 }
$site[$guest] = @{ x = 2760; z = 2900 }
$rateText = $Rate.ToString([cultureinfo]::InvariantCulture)
function Get-Other([int]$Client) { if ($Client -eq $HostClient) { $guest } else { $HostClient } }
$logs, $marks = @{}, @{}
foreach ($i in $C) { $logs[$i] = Join-Path (Get-CRFlowClient $i).dir 'logs\openshim.log'; $marks[$i] = 0 }
$pattern = 'trace id=(0x[0-9A-F]+) remote=(\d) fix=(\d) root=(\S+) base=(\S+) turretLocal=(\S+) pitch=(\S+)'
function Get-Trace([int]$Client) {
    foreach ($m in [regex]::Matches((Read-CRFlowShared $logs[$Client] $marks[$Client]).Text, $pattern)) {
        $g = $m.Groups
        [pscustomobject]@{ id = $g[1].Value; remote = $g[2].Value -eq '1'; root = [double]$g[4].Value
                           base = [double]$g[5].Value; turret = [double]$g[6].Value; pitch = [double]$g[7].Value }
    }
}
# The largest turn away from the first sample, in degrees.
function Get-Spread($Values) {
    $first = @($Values)[0]
    $max = 0.0
    foreach ($v in $Values) {
        $d = [math]::Abs((($v - $first) % 360 + 540) % 360 - 180)
        if ($d -gt $max) { $max = $d }
    }
    [math]::Round($max, 1)
}
function Get-Mean($Values) { [math]::Round(($Values | Measure-Object -Average).Average, 3) }

Invoke-CRFlowStep 'each peer deploys its turret' {
    foreach ($i in $C) { Invoke-CRFlow $i "return BugPlaceAimTurret($($site[$i].x), $($site[$i].z), '$Weapon')" | Out-Null }
    $clock = [Diagnostics.Stopwatch]::StartNew()
    do {
        Start-Sleep -Seconds 1
        $up = @($C | Where-Object { (Invoke-CRFlow $_ 'return BugAimState()').turret.deployed }).Count
    } while ($up -lt 2 -and $clock.Elapsed.TotalSeconds -lt 30)
    if ($up -lt 2) { throw "only $up of 2 turrets deployed" }
    @{ seconds = [math]::Round($clock.Elapsed.TotalSeconds) }
} | Out-Null

Invoke-CRFlowStep 'each peer places the target for the other turret' {
    foreach ($i in $C) {
        $s = $site[(Get-Other $i)]
        Invoke-CRFlow $i "return BugPlaceAimTarget($($s.x), $($s.z), $Distance, $Height, $rateText)" | Out-Null
        Invoke-CRFlow $i "return BugWatchPoint($($s.x), $($s.z), 22)" | Out-Null
    }
    Start-Sleep -Seconds 4
    $aimed = @{}
    foreach ($i in $C) { $aimed["c$i"] = Invoke-CRFlow $i 'return BugAimAtTarget()' }
    Start-Sleep -Seconds 4
    $aimed
} | Out-Null

foreach ($i in $C) { $marks[$i] = (Get-Item -LiteralPath $logs[$i]).Length }
$final = Invoke-CRFlowStep "the targets circle for $Seconds s" {
    foreach ($i in $C) { Invoke-CRFlow $i 'return BugMoveAimTarget(true)' | Out-Null }
    for ($n = 0; $n -lt 3; $n++) {
        Start-Sleep -Seconds ([math]::Ceiling($Seconds / 3))
        Save-CRFlowShots "circling-$n" | Out-Null
    }
    $states = @{}
    foreach ($i in $C) { $states["c$i"] = Invoke-CRFlow $i 'return BugAimState()' }
    $states
}

$summary = [ordered]@{}
foreach ($i in $C) {
    $o = Get-Other $i
    $mine = @(Get-Trace $i | Where-Object { -not $_.remote })
    $seen = @(Get-Trace $o | Where-Object { $_.remote })
    if (-not $mine.Count -or -not $seen.Count) {
        Add-CRFlowCheck "c$i turret traced on both peers" $false @{ own = $mine.Count; remote = $seen.Count }
        continue
    }
    $row = [ordered]@{
        ownerTurretTurn = Get-Spread $mine.turret; ownerBaseTurn = Get-Spread $mine.base
        remoteTurretTurn = Get-Spread $seen.turret; remoteBaseTurn = Get-Spread $seen.base
        remoteRootTurn = Get-Spread $seen.root
        ownerPitch = Get-Mean $mine.pitch; remotePitch = Get-Mean $seen.pitch
        damageOnOtherPeer = $final["c$o"].target.damage; hits = $final["c$o"].target.hits
    }
    $summary["c$i"] = $row
    Add-CRFlowCheck "c$i turret turned on its owner" ($row.ownerTurretTurn -gt 60) $row
    if ($Expect -eq 'Fixed') {
        Add-CRFlowCheck "c$i turret: base still on c$o" ($row.remoteBaseTurn -lt 5) $row
        Add-CRFlowCheck "c$i turret: turns on c$o" ($row.remoteTurretTurn -gt 60) $row
        Add-CRFlowCheck "c$i turret: pitch matches on c$o" ([math]::Abs($row.ownerPitch) -gt 0.05 -and [math]::Abs($row.ownerPitch - $row.remotePitch) -lt 0.1) $row
        Add-CRFlowCheck "c$i turret: beam hits the target owned by c$o" ($row.hits -gt 0) $row
    } else {
        Add-CRFlowCheck "c$i turret: stock base spins on c$o" ($row.remoteBaseTurn -gt 60) $row
        Add-CRFlowCheck "c$i turret: stock pitch stays level on c$o" ([math]::Abs($row.remotePitch) -lt 0.01) $row
    }
}
$summary | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $script:CRFlowRun.runDir 'turret-aim.json')
