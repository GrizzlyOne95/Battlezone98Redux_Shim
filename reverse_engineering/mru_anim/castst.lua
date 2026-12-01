-- MRU deploy-animation live test: builds a bvmru (VDF ANIM 0/1) and an
-- avmru close in front of the player (frame captures judge the fold); OPENSHIM_TEST_MRU_DEPLOY_CYCLE_S
-- deploys and packs them on a timer.
local built = false

function Start()
end

function Update()
    if built then return end
    local player = GetPlayerHandle()
    if not player then return end
    local pos = GetPosition(player)
    local front = GetFront(player)
    local right = SetVector(front.z, 0, -front.x)
    local at = pos + front * 14
    local b = BuildObject("bvmru", 1, at - right * 5)
    local a = BuildObject("avmru", 1, at + right * 5)
    print("CASTST built bvmru=" .. tostring(b) .. " avmru=" .. tostring(a))
    built = true
end
