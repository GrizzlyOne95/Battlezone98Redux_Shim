-- Subtitles during a cutscene camera. Same setup as subtitles.lua. Prints [SUBTEST].
local t0, n, cam = nil, 0, false
local function say(s) print(string.format("[SUBTEST] t=%.1f %s", t0 and GetTime() - t0 or 0, s)) end
local steps = {
  {8, function() say("CameraReady=" .. tostring(CameraReady())); cam = true end},
  {10, function() AudioMessage("misn0101.wav"); say("line during cutscene camera") end},
  {20, function() cam = false; say("CameraFinish=" .. tostring(CameraFinish())) end},
  {27, function() say("DONE") end},
}
function Start() end
function Update()
  if not t0 then if not IsValid(GetPlayerHandle()) then return end t0 = GetTime() end
  if cam then CameraObject(GetPlayerHandle(), 0, 1500, -3000, GetPlayerHandle()) end
  local s = steps[n + 1]
  if s and GetTime() - t0 >= s[1] then n = n + 1; local ok, e = pcall(s[2]); if not ok then say("ERROR " .. tostring(e)) end end
end
