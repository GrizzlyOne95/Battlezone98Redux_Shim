-- lcbench_rangesniper: #1616 weapon range readout on the pilot's sniper rifle.
-- The player hops out (asuser: weaponName1 = handgun, weaponName2 = gsnipe).
-- Stock SetWeaponMask only sets the AI weapon mask, not the selected slot,
-- so the sniper is given into the pilot's selected slot 1 with GiveWeapon
-- (the handgun reads 150m first). OpenShim logs
-- "[HUDFEEDBACK] weapon range readout: <label>" whenever the label changes;
-- with ReticleWeaponRange = 1 the fix shows 500m (1000 m/s x 0.5 s).

local elapsed = 0.0
local hopped, pilotReady, selected, done = false, false, false, false
local hopAttempts = 0
local readyAt = 0.0

local function Marker(text)
    print(string.format("[RANGESNIPER] T+%.2f %s", elapsed, text))
end

local function IsPilot(h)
    local result = false
    pcall(function() result = IsPerson(h) end)
    return result
end

function Start()
    Marker("START")
end

function Update(dt)
    elapsed = elapsed + (dt or 0.0)
    if not hopped and elapsed >= 5.0 and hopAttempts < 20 then
        local h = GetPlayerHandle()
        if h ~= nil and IsValid(h) then
            hopAttempts = hopAttempts + 1
            hopped = pcall(HopOut, h)
            Marker(string.format("HOP_OUT attempt=%d ok=%s", hopAttempts, tostring(hopped)))
        end
    end
    if hopped and not pilotReady and IsPilot(GetPlayerHandle()) then
        pilotReady = true
        readyAt = elapsed
        Marker("PILOT_READY")
    end
    if pilotReady and not selected and elapsed >= readyAt + 3.0 then
        local ok = pcall(GiveWeapon, GetPlayerHandle(), "gsnipe")
        selected = true
        Marker("SNIPER_GIVEN ok=" .. tostring(ok))
    end
    if selected and not done and elapsed >= readyAt + 10.0 then
        done = true
        Marker("DONE")
    end
end

function CreateObject(h) end
function AddObject(h) end
function DeleteObject(h) end
function Save() return elapsed end
function Load(a) elapsed = a or 0.0 end
