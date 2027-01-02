-- kills one of everything that has chunks, in front of the player
local L={"avtank","svfigh","cvfigh","bvraz","avrecy","svwalk","abbarr","cbport","sbhqcp","aspilo"}
local i,nextT,h,name,t0,state,c0,worst,n,sum=0,6,nil,nil,0,0,0,0,0,0
local clk=os and os.clock or function() return 0 end
local last
local cam,mark
function Start() print("[PROBE] BEGIN objs "..#L.." clock "..tostring(os~=nil)) end
function AddObject(h) end
function DeleteObject(h) end
function GameKey(k) end
function Save() end
function Load() end
function Update()
 local p=GetPlayerHandle();if p then AddHealth(p,99999) end
 if cam and mark then pcall(CameraObject,cam,0,1400,-3800,mark) end
 local c=clk();if last then local d=(c-last)*1000;if d>worst then worst=d end;n=n+1;sum=sum+d end;last=c
 local t=GetTime();if t<nextT then return end
 if state==0 then
  if name then print(string.format("[PROBE] DEAD %s frames %d mean %.1f ms worst %.1f ms",name,n,sum/math.max(n,1),worst)) end
  i=i+1;name=L[i];if not name then print("[PROBE] SHOTS done");nextT=1e9;return end
  local q=GetPosition(p);local f=GetFront(p);q.x=q.x+f.x*70;q.z=q.z+f.z*70;q.y=GetTerrainHeightAndNormal(q)
  if not cam then cam=BuildObject('apcamr',0,q);mark=cam;print('[PROBE] CAM '..tostring(pcall(CameraReady))) end
  local ok,e=pcall(BuildObject,name,2,q);h=ok and e or nil;if not h then print("[PROBE] NOBUILD "..name) else pcall(SetPerceivedTeam,h,1) end
  state=1;nextT=t+0.5
 else
  print("[PROBE] KILL "..name);if h then Damage(h,1e7) end;state=0;worst=0;n=0;sum=0;nextT=t+4
 end
end
