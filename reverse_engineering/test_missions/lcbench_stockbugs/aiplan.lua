-- AI build plan with a level nobody can build (#1839). Needs sbplan.aip next to
-- lcbench.lua. Team 2 has a deployed svmuf and no Recycler; sbplan.aip asks for a
-- scavenger first. [Fixes] AiSkipUnbuildableItems = 1: tanks appear. 0: nothing does.
local AI = 2
SetAIControl(AI, true) -- only works at load
local t0, last, muf = nil, -1, nil
local function say(s) print("[SBPLAN] " .. s) end
function Update()
  local me = GetPlayerHandle(); if not IsValid(me) then return end
  if not t0 then
    t0 = GetTime()
    local p = GetPosition(me); local q = SetVector(p.x, 0, p.z + 180); q.y = GetTerrainHeightAndNormal(q)
    BuildObject("eggeizr1", 0, q); muf = BuildObject("svmuf", AI, q)
    SetMaxScrap(AI, 500); SetMaxPilot(AI, 50); SetPilot(AI, 50); SetAIP("sbplan.aip", AI)
    return
  end
  local t = math.floor(GetTime() - t0); if t == last then return end; last = t
  SetScrap(AI, 500); SetCurHealth(me, GetMaxHealth(me))
  if IsValid(muf) and not IsDeployed(muf) and t % 10 == 1 then Deploy(muf) end
  if t % 8 == 0 then
    local n = {}
    for h in AllObjects() do if GetTeamNum(h) == AI and h ~= muf then
      local o = string.gsub(GetOdf(h), "%z.*", ""); n[o] = (n[o] or 0) + 1 end end
    local s = ""; for k, v in pairs(n) do s = s .. " " .. k .. "=" .. v end
    say("t=" .. t .. " factory deployed=" .. tostring(IsValid(muf) and IsDeployed(muf)) .. " units:" .. (s == "" and " none" or s))
  end
end
