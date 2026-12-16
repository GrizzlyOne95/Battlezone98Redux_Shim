-- Subtitles live test. Replaces addon\lcbench\lcbench.lua for the run (back it up first). Put a misn0103.txt with one
-- sentence in addon\lcbench to test a text file; add a durations.csv to test the stand-down. Prints [SUBTEST].
local t0, n, m = nil, 0, nil
local function say(s) print(string.format("[SUBTEST] t=%.1f %s", t0 and GetTime() - t0 or 0, s)) end
local steps = {
  {8, function() m = AudioMessage("misn0101.wav"); say("misn0101, 20 s, pages") end},
  {32, function() m = AudioMessage("misn0104.wav"); say("misn0104, 8 s, stopped after 3") end},
  {35, function() StopAudioMessage(m); say("stopped") end},
  {39, function() m = AudioMessage("misn0103.wav"); say("misn0103, 2 s, own text file") end},
  {46, function() say("DONE") end},
}
function Start() end
function Update()
  if not t0 then if not IsValid(GetPlayerHandle()) then return end t0 = GetTime() end
  local s = steps[n + 1]
  if s and GetTime() - t0 >= s[1] then n = n + 1; local ok, e = pcall(s[2]); if not ok then say("ERROR " .. tostring(e)) end end
end
