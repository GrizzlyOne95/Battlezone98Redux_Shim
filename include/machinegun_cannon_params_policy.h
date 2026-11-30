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
// ignores shotAlternate and salvo: it fires every hardpoint on shotDelay.
// It does apply shotVariance/shotPitch to each shot (FUN_0050b960.c lines
// 131-139), so those already work on stock machineguns.
//
// Dry fire: an optional weapon ODF key, dryFireSound (in [WeaponClass], or
// [MachineGunClass]), plays once per trigger press while the weapon has
// less ammo than one shot costs. Stock plays nothing then.

namespace BZROpenShim
{
    namespace MachineGunCannonParamsPolicy
    {
        // True when the weapon should fire through Cannon::Simulate.
        // shotAlternate only matters with more than one weapon in the group;
        // a salvo needs salvoCount > 1 (stock machinegun ODFs set neither).
        // shotVariance/shotPitch are not a trigger: stock MG Simulate already
        // applies them per shot. cycleTime (weapon +0xCC, set by the
        // Cannon constructor) and groupCount must be sane or Cannon::Simulate
        // would divide by zero or never fire; stock MG Simulate runs then.
        inline bool UseCannonPath(bool singlePlayer, bool shotAlternate, int groupCount, int salvoCount,
                                  float cycleTime)
        {
            if (!singlePlayer)
                return false;
            if (groupCount < 1 || groupCount > 64 || !(cycleTime > 0.0f))
                return false;
            if (salvoCount < 1 || salvoCount > 256)
                return false;
            return (shotAlternate && groupCount > 1) || salvoCount > 1;
        }

        // Sound names live in a char[16] like the class fire sound (WeaponClass
        // +0x58), so at most 15 characters.
        constexpr int kSoundNameChars = 16;

        // dryFireSound = "click.wav": quotes and surrounding blanks optional.
        // False (out empty) when the value is empty, holds a blank inside the
        // name, or is longer than 15 characters.
        inline bool ParseSoundName(const char* raw, char (&out)[kSoundNameChars])
        {
            out[0] = 0;
            if (!raw)
                return false;
            while (*raw == ' ' || *raw == '\t' || *raw == '"')
                ++raw;
            int n = 0;
            while (raw[n] && raw[n] != '"' && raw[n] != ' ' && raw[n] != '\t' && raw[n] != '\r' && raw[n] != '\n')
            {
                if (n >= kSoundNameChars - 1)
                {
                    out[0] = 0;
                    return false;
                }
                out[n] = raw[n];
                ++n;
            }
            out[n] = 0;
            for (const char* rest = raw + n; *rest; ++rest)
                if (*rest != '"' && *rest != ' ' && *rest != '\t' && *rest != '\r' && *rest != '\n')
                {
                    out[0] = 0;
                    return false;
                }
            return n > 0;
        }

        // One tick of the dry-fire rule. heldDry carries "trigger held while
        // dry" from the last tick. True on the tick the click plays: the first
        // tick of a press without enough ammo for one shot (ammoCost > 0), or
        // the tick ammo runs out with the trigger still held.
        inline bool DryFireClick(bool singlePlayer, bool hasSound, bool trigger, int ammo, int ammoCost,
                                 bool& heldDry)
        {
            const bool dry = singlePlayer && hasSound && trigger && ammoCost > 0 && ammo < ammoCost;
            const bool click = dry && !heldDry;
            heldDry = dry;
            return click;
        }
    }
}
