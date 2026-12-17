# Co-op ship paint: a player's own paint shows on their craft on both PCs, a player on stock shows
# the team colour. Needs -LobbyHook coopflow\lobby-paint.ps1 (host tiger_urban, guest stock), CR
# content with the co-op paint rule, and an EXU with SetCraftPaint. Set OPENSHIM_FRAME_CAPTURE for
# With COOP_PAINT_GUEST=1 (host stock, guest tiger_urban) the guest also takes over a tank that
# already wears the team colour. CR writes the '@' of a team colour as '_' on an occupied craft.
# pictures (DX11 Enhanced); the checks read the material names each client really draws.
param([int]$HostClient = 0, [int]$GuestClient = 1)
$H, $G = $HostClient, $GuestClient
$script:CRFlowSkipParity = $true
$shots = $script:CRFlowRun.shots
$looks = @'
local function names(h)
    local out = {}
    for i = 0, (exu.GetSubEntityCount(h) or 0) - 1 do out[#out + 1] = tostring(exu.GetSubEntityMaterial(h, i)) end
    return table.concat(out, " ")
end
local other
for id, p in pairs(CRCoop.GetPlayers()) do if id ~= CRCoop.GetLocalPlayerId() then other = p.handle end end
local craft, paint = exu.GetLocalCraftPaint()
return { mine = names(me()), other = other and names(other) or "", choice = paint or "none" }
'@
$craftLook = @'
local out = {}
for i = 0, (exu.GetSubEntityCount(_G.paintCraft) or 0) - 1 do out[#out + 1] = tostring(exu.GetSubEntityMaterial(_G.paintCraft, i)) end
return { names = table.concat(out, " ") }
'@
function Wait-Look([string]$Name, [string]$HostWant, [string]$GuestWant) {
    Invoke-CRFlowStep $Name {
        $deadline = (Get-Date).AddSeconds(25)
        do {
            $onHost = Invoke-CRFlow $H $looks; $onGuest = Invoke-CRFlow $G $looks
            $ok = $onHost.mine -match $HostWant -and $onGuest.other -match $HostWant -and $onGuest.mine -match $GuestWant -and $onHost.other -match $GuestWant
            if (-not $ok) { Start-Sleep -Seconds 1 }
        } while (-not $ok -and (Get-Date) -lt $deadline)
        $seen = [ordered]@{ hostSeesSelf = $onHost.mine; guestSeesHost = $onGuest.other; guestSeesSelf = $onGuest.mine; hostSeesGuest = $onHost.other; hostChoice = $onHost.choice; guestChoice = $onGuest.choice }
        if (-not $ok) { throw "want host '$HostWant', guest '$GuestWant': $($seen | ConvertTo-Json -Compress)" }
        $seen
    }
}
function Save-Pictures([string]$Label) {
    Invoke-CRFlowStep "pictures: $Label" {
        # 18 m in front of the host, turned to face it
        Invoke-CRFlow $G 'for id, p in pairs(CRCoop.GetPlayers()) do if id ~= CRCoop.GetLocalPlayerId() then local q, f = GetPosition(p.handle), GetFront(p.handle); SetTransform(me(), BuildDirectionalMatrix(SetVector(q.x + f.x * 18, q.y + 1, q.z + f.z * 18), SetVector(-f.x, 0, -f.z))) end end return true' | Out-Null
        Start-Sleep -Seconds 8
        foreach ($c in $H, $G) {
            Get-ChildItem (Join-Path (Get-CRFlowClient $c).dir 'logs\openshim_frame_*.png') -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending |
                Select-Object -Skip 1 -First 2 | ForEach-Object { Copy-Item -LiteralPath $_.FullName (Join-Path $shots "$Label-c$c-$($_.Name)") }
        }
        $true
    }
}
Invoke-CRFlowStep 'both clients are in the mission' {
    foreach ($c in $H, $G) { Wait-CRFlowEvent $c attach -TimeoutSeconds 120 | Out-Null }
    Wait-CRFlow $H 'return M.coopMissionStarted and role().ready' -TimeoutSeconds 120 | Out-Null
    foreach ($c in $H, $G) {
        $has = Invoke-CRFlow $c 'return { set = type(exu.SetCraftPaint), get = type(exu.GetLocalCraftPaint) }'
        if ($has.set -ne 'function' -or $has.get -ne 'function') { throw "client $c runs an EXU without the paint functions" }
    }
    $true
}
try {
    if ($env:COOP_PAINT_GUEST) {
        Wait-Look 'host on stock wears the camo, guest wears tiger_urban' '[@_]crteam_host' '@ospaint_tiger_urban'
        Invoke-CRFlowStep 'a spare guest tank wears the team colour' {
            Invoke-CRFlow $G 'local p = GetPosition(me()); _G.paintCraft = BuildObject("avtank", 2, SetVector(p.x + 20, p.y + 2, p.z)); return true' | Out-Null
            $deadline = (Get-Date).AddSeconds(25)
            do { Start-Sleep -Seconds 1; $n = (Invoke-CRFlow $G $craftLook).names } while ($n -notmatch '[@_]crteam_t2' -and (Get-Date) -lt $deadline)
            if ($n -notmatch '[@_]crteam_t2' -or $n -match '@ospaint_') { throw "spare tank: '$n'" }
            $n
        }
        # exu.SetAsUser swaps the craft on one PC only; the host must see a real hop out and boarding.
        Invoke-CRFlowStep 'guest gets out and boards the spare tank' {
            Invoke-CRFlow $G 'RemovePilot(_G.paintCraft); HopOut(me()); return true' | Out-Null
            Start-Sleep -Seconds 4
            $tries = @()
            # Boarding is the stock walk-into-craft (H only gets out): start beside the tank, face it, run (W).
            foreach ($side in '8, 0', '-8, 0', '0, 8', '0, -8', '8, 0', '0, 8') {
                Invoke-CRFlow $G "local p, dx, dz = GetPosition(_G.paintCraft), $side; SetTransform(me(), BuildDirectionalMatrix(SetVector(p.x + dx, GetTerrainHeightAndNormal(SetVector(p.x + dx, 0, p.z + dz)) + 0.5, p.z + dz), SetVector(-dx / 8, 0, -dz / 8))) return true" | Out-Null
                Start-Sleep -Milliseconds 700
                Send-BZRMissionKey (Get-CRFlowClient $G).pid 0x57 -HoldMs 2500
                Start-Sleep -Milliseconds 800
                $r = Invoke-CRFlow $G 'return { inside = me() == _G.paintCraft, odf = tostring(GetOdf(me())), distance = GetDistance(me(), _G.paintCraft) }'
                $tries += "from ($side): $($r.odf) at $($r.distance) m"
                if ($r.inside) { return ($tries -join ', ') }
            }
            throw "the guest did not board the spare tank: $($tries -join ', ')"
        }
        Wait-Look 'the spare tank now wears tiger_urban on both PCs' '[@_]crteam_host' '@ospaint_tiger_urban'
        Save-Pictures 'guest-paint'
        return
    }
    Wait-Look 'host wears tiger_urban, guest on stock wears the team colour' '@ospaint_tiger_urban' '[@_]crteam_t2'
    Save-Pictures 'paint'
    # A damage clone remembers the painted material and puts it back after the player has left.
    Invoke-CRFlowStep 'host craft takes damage while painted' {
        Invoke-CRFlow $H '_G.paintCraft = me(); return true' | Out-Null
        Invoke-CRFlow $G 'for id, p in pairs(CRCoop.GetPlayers()) do if id ~= CRCoop.GetLocalPlayerId() then _G.paintCraft = p.handle end end return true' | Out-Null
        Invoke-CRFlow $H 'Damage(me(), GetMaxHealth(me()) * 0.5); return true' | Out-Null
        Start-Sleep -Seconds 4
        [ordered]@{ host = (Invoke-CRFlow $H $craftLook).names; guest = (Invoke-CRFlow $G $craftLook).names }
    }
    Invoke-CRFlowStep 'host hops out: the pilot wears the paint too' {
        Invoke-CRFlow $H 'HopOut(GetPlayerHandle()); return true' | Out-Null
        $true
    }
    Wait-Look 'host on foot wears tiger_urban on both PCs' 'spilo1?@ospaint_tiger_urban' '[@_]crteam_t2'
    Invoke-CRFlowStep 'the craft left behind loses the paint on both PCs' {
        $deadline = (Get-Date).AddSeconds(60)
        do {
            $a = (Invoke-CRFlow $H $craftLook).names; $b = (Invoke-CRFlow $G $craftLook).names
            # a damage clone still in place hides which material it will put back
            $clean = "$a $b" -notmatch '@ospaint_|exu_surface_'
            if (-not $clean) { Start-Sleep -Seconds 2 }
        } while (-not $clean -and (Get-Date) -lt $deadline)
        if ("$a $b" -match '@ospaint_') { throw "paint left behind: host '$a', guest '$b'" }
        [ordered]@{ host = $a; guest = $b; damageCloneGone = $clean }
    }
}
finally {
    foreach ($c in 0, 1) {
        $ini = "C:\BZRCoop\instances\Instance$c\Battlezone 98 Redux\openshim\openshim.ini"
        $text = [IO.File]::ReadAllText($ini)
        [IO.File]::WriteAllText($ini, [regex]::Replace($text, '(?m)^PlayerPaint *=.*?(\r?)$', 'PlayerPaint = stock$1'))
    }
}
