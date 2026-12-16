-- Regen and alert live test. Replaces addon\lcbench\lcbench.lua for the run (back it up first); results print as
-- [REGENTEST] in BZLogger.txt, next to the [REGEN] and [RTS] lines in openshim.log. Used with PilotRegenSeconds = 5,
-- ScrapRegenSeconds = 2. Team 1: geyser, recycler, 2 barracks. Team 2: recycler 450 m from the geyser, no barracks.
local t0, step, lastLog, h = nil, 0, -10, {}
local function say(s) print(string.format("[REGENTEST] t=%.1f %s", t0 and GetTime() - t0 or 0, s)) end
local function at(dx, dz) local p = GetPosition(GetPlayerHandle()); local x, z = p.x + dx, p.z + dz; return SetVector(x, GetTerrainHeightAndNormal(SetVector(x, 0, z)), z) end
local function ammo(u) return u and IsValid(u) and string.format("%d/%d", GetCurAmmo(u) or -1, GetMaxAmmo(u) or -1) or "gone" end
function Start() end
local steps = {
  {8,  function() SetCurAmmo(h.a, 1); say("EXPECT ammo alert: tank A emptied") end},
  {18, function() SetCurAmmo(h.b, 1); say("EXPECT silent: tank B emptied inside 30 s") end},
  {30, function() SetCurAmmo(h.a, GetMaxAmmo(h.a)); say("tank A refilled") end},
  {45, function() SetCurAmmo(h.a, 1); say("EXPECT ammo alert: tank A emptied again") end},
  {60, function() SetScrap(1, GetMaxScrap(1)); say("EXPECT scrap alert: filled") end},
  {70, function() SetScrap(1, 5); say("scrap spent") end},
  {75, function() SetScrap(1, GetMaxScrap(1)); say("EXPECT silent: refilled inside 60 s") end},
  {115, function() SetScrap(1, 5); say("scrap spent") end},
  {130, function() SetScrap(1, GetMaxScrap(1)); say("EXPECT scrap alert: refilled after 60 s") end},
  {145, function() say("DONE") end},
}
function Update()
  if not t0 then
    if not IsValid(GetPlayerHandle()) then return end
    t0 = GetTime()
    h.g = BuildObject("eggeizr1", 0, at(120, 120)); h.r = BuildObject("avrecy", 1, at(135, 120))
    h.b1 = BuildObject("abbarr", 1, at(-120, 120)); h.b2 = BuildObject("abbarr", 1, at(-120, 200))
    h.r2 = BuildObject("svrecy", 2, at(300, -300)); Ally(1, 2); Ally(2, 1)
    h.a = BuildObject("avtank", 1, at(30, 30)); h.b = BuildObject("avtank", 1, at(45, 30)); h.c = BuildObject("avtank", 1, at(60, 30))
    SetCurAmmo(h.c, 1)
    for t = 1, 2 do SetMaxScrap(t, 60); SetScrap(t, 0); SetPilot(t, 0) end
    say("start; tank C built empty (EXPECT silent)")
  end
  local t = GetTime() - t0
  if t - lastLog >= 5 then lastLog = t
    say(string.format("T1 pilots %d/%d scrap %d/%d | T2 pilots %d/%d scrap %d/%d | ammo A %s B %s C %s", GetPilot(1), GetMaxPilot(1), GetScrap(1), GetMaxScrap(1), GetPilot(2), GetMaxPilot(2), GetScrap(2), GetMaxScrap(2), ammo(h.a), ammo(h.b), ammo(h.c))) end
  local s = steps[step + 1]
  if s and t >= s[1] then step = step + 1; local ok, e = pcall(s[2]); if not ok then say("ERROR " .. tostring(e)) end end
end
