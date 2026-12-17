-- [Fixes] AsciiSavePrecision. Start the game with /asciisave, press Ctrl+Home (save) then Ctrl+End (load).
-- Replace addon\lcbench\lcbench.lua for the run (back it up first). With 1 every value comes back unchanged;
-- with 0 the text save keeps six digits, so 999999.875 comes back as 1000000.
local vals = { 999999.875, 1234.56787109375, 0.1234567, -98765.4296875 }
local said
function Save() print("[ASCTEST] saved"); return unpack(vals) end
function Load(...)
  for i, v in ipairs({ ... }) do print(string.format("[ASCTEST] value %d: was %.9g, loaded %.9g, off by %.3g", i, vals[i], v, v - vals[i])) end
  print("[ASCTEST] loaded")
end
function Update() if not said and IsValid(GetPlayerHandle()) then said = true; print("[ASCTEST] ready") end end
