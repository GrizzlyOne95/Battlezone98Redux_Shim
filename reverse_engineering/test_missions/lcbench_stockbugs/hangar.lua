-- lcbench overlay: builds a US hangar 70 m ahead and destroys it after 5 s (#1859).
local h; local t = 0.0; local done = false
function Start()
  local p = GetPosition(GetPlayerHandle()); local f = GetFront(GetPlayerHandle())
  h = BuildObject("abhang", 2, SetVector(p.x + f.x * 70, p.y, p.z + f.z * 70)); print("[HANG] built " .. tostring(IsValid(h)))
end
function Update(dt)
  t = t + dt
  if not done and t > 5 then done = true; Damage(h, 1000000); print("[HANG] destroyed") end
end
