-- DX11 Enhanced special refraction fixture (Docs/DX11_ENHANCED_SPECIAL_REFRACTION.md).
-- Deploy over addon/lcbworld/<map>.lua (capture_refraction_specials.ps1 does it).
-- Spawns two friendly Grizzlies ahead of the player, each with a minigun and a
-- special: one Phantom VIR (gphantom), one RED Field (gredfld). EXU switches the
-- specials on for real (no DEBUG_FORCE), and a cinematic camera visits each tank
-- close and far, logging "[REFR] phase N <label>" so captures can be matched.
-- Lua 5.1 (no goto, no io/os/debug).

local CR_WORKSHOP_ID = "3686673790"
do
    local root = string.match(package.cpath, "([^;]*)loadall%.dll")
    if root ~= nil then
        package.cpath = package.cpath .. ";" .. root .. "mods\\" .. CR_WORKSHOP_ID .. "\\?.dll"
    end
end
local okExu, exu = pcall(require, "exu")
if not okExu then exu = nil end

local elapsed, ready, phase = 0, false, 0
local vir, red = nil, nil
local PHASE_LEN = 8
-- {look at, right, up, forward} in centimetres, local to the PLAYER: the
-- cinematic camera does not orbit a cloaked unit like a visible one (it
-- stayed ~50 m off), so every station hangs off the player and only looks
-- at the tank. VIR sits 8 m right / 15 m ahead, RED 8 m left / 15 m ahead.
local STATIONS = {
    { "vir", 0, 400, -800, "both" },
    { "vir", 500, 200, 1000, "vir close" },
    { "vir", 1400, 300, 1300, "vir side close" },
    { "red", -500, 200, 1000, "red close" },
    { "red", -1400, 300, 1300, "red side close" },
    { "vir", 500, 200, 1000, "vir off (decloak restore)" },
}
local DECLOAK_PHASE = 6

local function SpecialOn(h)
    if exu == nil or h == nil or not IsValid(h) then return false end
    for slot = 0, 4 do
        local ok, on = pcall(exu.IsSpecialActive, h, slot)
        if ok and on then return true end
    end
    return false
end

local function Arm(h, special)
    GiveWeapon(h, "gminigun")
    GiveWeapon(h, special)
    SetMaxHealth(h, 100000) SetCurHealth(h, 100000)
    Stop(h, 1)
end

function Start() print("[REFR] start exu=" .. tostring(exu ~= nil)) end

function Update(dt)
    elapsed = elapsed + (dt or 0)
    local p = GetPlayerHandle()
    if not p or not IsValid(p) then return end
    if not ready and elapsed > 4 then
        local pos = GetPosition(p)
        SetMaxHealth(p, 100000) SetCurHealth(p, 100000)
        -- Player-local placement (left-handed, y up: right = (f.z, 0, -f.x)).
        local f = GetFront(p)
        local function At(rightM, forwardM)
            return SetVector(pos.x + f.x * forwardM + f.z * rightM, pos.y,
                             pos.z + f.z * forwardM - f.x * rightM)
        end
        vir = BuildObject("avtank", 1, At(8, 15))
        red = BuildObject("avtank", 1, At(-8, 15))
        Stop(p, 1)
        Arm(vir, "gphantom")
        Arm(red, "gredfld")
        CameraReady()
        ready = true
        print("[REFR] spawned vir=" .. tostring(vir) .. " red=" .. tostring(red))
        return
    end
    if not ready then return end
    -- Switch each special on, and again if the AI drops it; in the last
    -- phase switch VIR off so the decloak restore is on camera.
    for _, h in ipairs({ vir, red }) do
        local wantOn = not (h == vir and phase == DECLOAK_PHASE)
        if exu ~= nil and IsValid(h) and SpecialOn(h) ~= wantOn then
            pcall(exu.FireSpecialWeapon, h)
        end
    end
    local want = math.floor((elapsed - 4) / PHASE_LEN) + 1
    if want > #STATIONS then want = #STATIONS end
    if want ~= phase then
        phase = want
        print("[REFR] phase " .. phase .. " " .. STATIONS[phase][5] ..
              " virOn=" .. tostring(SpecialOn(vir)) .. " redOn=" .. tostring(SpecialOn(red)))
        local function P(h) local v = GetPosition(h) return string.format("(%.1f,%.1f,%.1f)", v.x, v.y, v.z) end
        local f = GetFront(p)
        print("[REFR] pos player=" .. P(p) .. " front=(" .. string.format("%.2f,%.2f", f.x, f.z) ..
              ") vir=" .. P(vir) .. " red=" .. P(red))
    end
    local s = STATIONS[phase]
    CameraObject(p, s[2], s[3], s[4], s[1] == "vir" and vir or red)
end

function CreateObject(h) end
function AddObject(h) end
function DeleteObject(h) end
