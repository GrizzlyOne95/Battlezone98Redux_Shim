#pragma once
// machinegun_cannon_params_policy.h
// Pure rule for the MachineGun cannon-parameters hook: when a MachineGun
// weapon takes Cannon::Simulate's firing path instead of its own. No Windows
// or engine calls, so tests/machinegun_cannon_params_policy_tests.cpp runs it
// directly. Engine side: src/patches/machinegun_cannon_params.cpp; evidence:
// Docs/MACHINEGUN_CANNON_PARAMS.md.
//
// Stock (GOG 2.2.301): MachineGunClass derives from CannonClass, so a
// machinegun ODF already parses shotAlternate (WeaponClass +0x78),
// salvoCount/salvoDelay (+0x84/+0x88) and shotVariance/shotPitch
// (+0x8C/+0x90; MachineGunClass ctor 0x0050BFD0 chains the Cannon ODF load
// 0x0048F940), and Regroup gives each alternating weapon its slot
// index/count (weapon +0xB4/+0xB8). MachineGun::Simulate (0x0050B960)
// ignores all of them: it fires every hardpoint on shotDelay, dead ahead.

namespace BZROpenShim
{
    namespace MachineGunCannonParamsPolicy
    {
        // True when the weapon should fire through Cannon::Simulate.
        // shotAlternate only matters with more than one weapon in the group;
        // a salvo needs salvoCount > 1; any non-zero shotVariance or
        // shotPitch opts in too (stock machinegun ODFs set none of these).
        // cycleTime (weapon +0xCC, set by the
        // Cannon constructor) and groupCount must be sane or Cannon::Simulate
        // would divide by zero or never fire; stock MG Simulate runs then.
        inline bool UseCannonPath(bool singlePlayer, bool shotAlternate, int groupCount, int salvoCount,
                                  float cycleTime, float shotVariance = 0.0f, float shotPitch = 0.0f)
        {
            if (!singlePlayer)
                return false;
            if (groupCount < 1 || groupCount > 64 || !(cycleTime > 0.0f))
                return false;
            if (salvoCount < 1 || salvoCount > 256)
                return false;
            // NaN compares unequal to 0 but fails both > and <, so it stays out.
            const bool aimed = shotVariance > 0.0f || shotVariance < 0.0f || shotPitch > 0.0f || shotPitch < 0.0f;
            return (shotAlternate && groupCount > 1) || salvoCount > 1 || aimed;
        }
    }
}
