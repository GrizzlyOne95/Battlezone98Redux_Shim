-- MRU deploy-animation live test: builds a bvmru (VDF ANIM 0/1) and an
-- avmru (no ANIM, control) in front of the player; OPENSHIM_TEST_MRU_DEPLOY_CYCLE_S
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
    local at = pos + front * 28
    local b = BuildObject("bvmru", 1, at - right * 6)
    local a = BuildObject("avmru", 1, at + right * 10)
    print("CASTST built bvmru=" .. tostring(b) .. " avmru=" .. tostring(a))
    built = true
end
