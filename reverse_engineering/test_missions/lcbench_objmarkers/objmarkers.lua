-- More than 32 objective markers ([Fixes] ObjectiveCapGuard, the marker half). Runs by itself, about 20 s.
-- Replace addon\lcbench\lcbench.lua for the run (back it up first).
--   Guard off: the 33rd marker overwrites the list's count; expect a crash before "done".
--   Guard on:  32 listed, the rest ignored with an [OBJMARKER] line, and slots can be used again.
local N, t0, step, u = 40, nil, 0, {}
local function say(s) print(string.format("[OBJM] t=%.0f %s", GetTime() - t0, s)) end
local function listed() local n = 0; for _ in ObjectiveObjects() do n = n + 1 end return n end
local steps = {
  { 3, function() for i = 1, 32 do SetObjectiveOn(u[i]) end; say("32 marked, listed " .. listed()) end },
  { 6, function() say("marking " .. (N - 32) .. " more"); for i = 33, N do SetObjectiveOn(u[i]) end; say("marked") end },
  { 12, function() say("listed " .. listed()); SetObjectiveOff(u[1]); SetObjectiveOn(u[N]); say("one off, last one on, listed " .. listed()) end },
  { 15, function() for i = 1, N do SetObjectiveOff(u[i]) end; say("all off, listed " .. listed()) end },
  { 18, function() say("done") end },
}
function Update()
  local me = GetPlayerHandle(); if not IsValid(me) then return end
  if not t0 then
    t0 = GetTime(); local p = GetPosition(me); local f = GetFront(me)
    for i = 1, N do local q = SetVector(p.x + f.x * 80 + (i % 8) * 12, 0, p.z + f.z * 80 + math.floor(i / 8) * 12)
      q.y = GetTerrainHeightAndNormal(q); u[i] = BuildObject("apcamr", 1, q) end
    say("built " .. N); return
  end
  local s = steps[step + 1]; if s and GetTime() - t0 >= s[1] then step = step + 1; s[2]() end
end
