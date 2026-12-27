-- Live check of the 1998 intro cockpit in cinematics: 2 s in the cockpit, 2 s on a scripted camera, over and over.
-- The dash may only show in the cockpit; every other shot looks at the craft from outside.
local t0, up = nil, false
local function say(...) print("FILMTEST", ...) end
function Update()
    local h = GetPlayerHandle(); if not IsValid(h) then return end
    t0 = t0 or GetTime()
    local t = GetTime() - t0
    local want = t > 2 and math.floor(t / 2) % 2 == 1
    if want and not up then CameraReady(); up = true; say("camera on", t) end
    if up and not want then CameraFinish(); up = false; say("camera off", t) end
    if up then CameraObject(h, 800, 600, 2000, h) end
end
