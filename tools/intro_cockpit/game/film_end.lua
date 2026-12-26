-- The 1998 intro cockpit across a mission end: the dash is up, then the mission fails.
local t0, done
function Start() SetMaxScrap(1, 60); SetScrap(1, 40) end
function Update()
    t0 = t0 or GetTime(); local t = GetTime() - t0
    if t > 6 and not done then done = true; print("FILMTEST", "fail mission"); FailMission(GetTime() + 2) end
end
