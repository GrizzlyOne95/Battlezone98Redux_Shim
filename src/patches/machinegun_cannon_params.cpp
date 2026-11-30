// machinegun_cannon_params.cpp
// BZR Open Shim - MachineGun cannon parameters: a machinegun ODF that sets
// shotAlternate = 1 (with more than one weapon in the group) or
// salvoCount > 1 fires through Cannon::Simulate's firing logic, and keeps
// the machinegun's looping fire sound. Any machinegun ODF may also set
// dryFireSound, played once per trigger press without enough ammo.
//
// Stock (GOG 2.2.301): MachineGun : Cannon (the MachineGun ctor 0x0050B8D0
// chains the Cannon ctor 0x0048EDA0), and MachineGunClass : CannonClass, so
// a machinegun weapon already carries every Cannon field: shotAlternate
// (class +0x78), salvoCount/salvoDelay (class +0x84/+0x88), shotVariance/
// shotPitch (class +0x8C/+0x90; MachineGunClass ctor 0x0050BFD0 chains the
// Cannon ODF load 0x0048F940), the Regroup slot
// index/count (weapon +0xB4/+0xB8) and the cycle time (weapon +0xCC, set by
// the Cannon ctor). MachineGun::Simulate (0x0050B960) ignores alternate and
// salvo (it applies shotVariance/shotPitch per shot itself, FUN_0050b960.c
// lines 131-139, so those are not a trigger): it fires every hardpoint each
// shotDelay, with a looping sound (flags 0x1001) held in
// weapon +0xE0 while the trigger is down. Cannon::Simulate (0x0048EFE0)
// honours them and plays a one-shot sound (flags 0x1000) on each tick a
// salvo shot is due (FUN_0048efe0.c lines 63-73).
//
// Hook: MachineGun vtable (0x0087D4D0) slot 6 (+0x18, Simulate). When the
// rule in include/machinegun_cannon_params_policy.h says so, the wrapper
//   1. parks the shot timer (weapon +0xC0) at -1e9 and runs the stock
//      MachineGun::Simulate, which then only starts/stops the loop sound
//      (its fire loop needs timer > 0) and clears the trigger byte;
//   2. restores the timer and the trigger byte (+0xD8);
//   3. runs Cannon::Simulate with the class fire-sound name (class +0x58)
//      blanked for the call, so it never plays a one-shot: only the loop
//      sounds while firing, and the salvo tail after release is silent.
// Every save is restored in a __finally.
// Otherwise the stock MachineGun::Simulate runs untouched. The aim gate
// 0x00611840 both functions call is a pure check, so running it twice per
// tick is harmless. Single player only; multiplayer runs stock.
//
// Dry fire (any machinegun, both paths): before either Simulate runs, the
// wrapper reads the trigger, the ammo (FUN_00417c80: [weapon+0xD4]+0x210
// xor 0x33333333, the call at 0x0050B9D4 passes ecx = [weapon+0xD4]) and the
// shot cost ([weapon+0x0C]+0x4C, FUN_0050b960.c line 44). On the first tick
// of a press without enough ammo it plays the ODF's dryFireSound through
// PlayGlobalSound with Cannon's one-shot setup (control flags 0x1000,
// priority 0x41 for the player's own unit; FUN_0048efe0.c lines 66-73).
//
// Limits: Cannon::Simulate advances at most one alternate slot per tick (as
// stock cannons do), and the 'gtec' muzzle flash MachineGun::Simulate adds
// for the gtechno sound is not drawn on the cannon path.
//
// Kill switch: OPENSHIM_DISABLE_MG_CANNON_PARAMS=1.
// Evidence and live checklist: Docs/MACHINEGUN_CANNON_PARAMS.md.

#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "com_vtable_patch.h"
#include "hook_engine.h"
#include "machinegun_cannon_params_policy.h"
#include "patcher.h"
#include "shim_log.h"
#include "tracked_vehicle_physics.h"

#include <windows.h>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <unordered_set>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            namespace Policy = MachineGunCannonParamsPolicy;
            namespace TP = TrackedPhysics;

            constexpr size_t kSimulateSlot = 6;

            // Weapon fields (GOG 2.2.301; see the header comment).
            constexpr size_t kWeaponClass = 0x08;
            constexpr size_t kWeaponOrdnance = 0x0C;
            constexpr size_t kWeaponSoundOwner = 0x10;
            constexpr size_t kWeaponObj76 = 0x18;
            constexpr size_t kWeaponGroupCount = 0xB8;
            constexpr size_t kWeaponShotTimer = 0xC0;
            constexpr size_t kWeaponCycleTime = 0xCC;
            constexpr size_t kWeaponAmmoHolder = 0xD4;
            constexpr size_t kWeaponTrigger = 0xD8;

            // WeaponClass fields.
            constexpr size_t kClassOdfName = 0x18; // 8 characters, no extension
            constexpr size_t kClassFireSound = 0x58;
            constexpr size_t kClassShotAlternate = 0x78;
            constexpr size_t kClassSalvoCount = 0x84;

            constexpr size_t kOrdnanceAmmoCost = 0x4C;
            constexpr size_t kHolderAmmo = 0x210;
            constexpr uint32_t kAmmoXor = 0x33333333u;
            constexpr size_t kObj76Flags = 0x14;
            constexpr uint32_t kObj76UserFlag = 0x10;

            // Sound blocks (as tracked_vehicle_class.cpp; Cannon's one-shot).
            constexpr size_t kSoundControlBytes = 0x2C;
            constexpr size_t kSoundPrepBytes = 0x1C;
            constexpr size_t kSoundControlFlags = 0x10;
            constexpr uint32_t kSoundOneShotFlags = 0x1000;
            constexpr size_t kSoundPrepPriority = 0x04;
            constexpr uint32_t kSoundPriorityUser = 0x41;

            constexpr float kParkedTimer = -1.0e9f;
            constexpr size_t kMaxHeldDry = 256;
            constexpr size_t kMaxLoggedOdfs = 32;
            constexpr int kMaxDryClickLogs = 16;

            using FnSimulate = void(__thiscall*)(void* self, float dt);
            using FnOpenScope = void*(__thiscall*)(void*, const char*);
            using FnRawGet = const char*(__thiscall*)(void*, uint32_t, uint32_t);
            using FnPopScope = void(__thiscall*)(void*);
            using FnSoundInit = void(__cdecl*)(void* block);
            using FnSoundPlay = void*(__cdecl*)(const char* name, void* owner, void* control, void* prep);

            bool g_Installed = false;
            uint32_t g_MachineGunVtable = 0;
            uint32_t g_CannonSimulate = 0;
            void* g_SimulateNext = nullptr;

            // Dry fire: null when a resolve missed (dry fire then stays off).
            FnOpenScope g_OpenScope = nullptr;
            FnRawGet g_RawGet = nullptr;
            FnPopScope g_PopScope = nullptr;
            FnSoundInit g_SoundInitControl = nullptr;
            FnSoundInit g_SoundInitPrep = nullptr;
            FnSoundPlay g_SoundPlay = nullptr;

            // Sim thread only, so no locks. Keyed by class pointer and checked
            // against the packed ODF name: Redux reads an ODF from the folder
            // of the mission being played; a freed class whose address is
            // reused by another ODF is read again. A failed read is cached as
            // "no sound" too, so a held dry trigger never re-opens the ODF
            // every tick.
            struct DryFireClass
            {
                uint64_t packed = 0;
                char sound[Policy::kSoundNameChars] = {};
            };
            constexpr size_t kMaxDryFireClasses = 256;
            std::unordered_map<const void*, DryFireClass> g_DryFireClasses;
            std::unordered_set<uint64_t> g_LoggedReadFails;
            // Weapons whose trigger was held while dry last tick.
            std::unordered_set<const void*> g_HeldDry;
            // Last click per unit (weapon +0x18): every weapon of a group
            // runs its own Simulate, so a 4-gun turret would click 4 times.
            constexpr ULONGLONG kOwnerClickGapMs = 100;
            std::unordered_map<const void*, ULONGLONG> g_LastOwnerClick;
            std::unordered_set<uint64_t> g_LoggedCannonOdfs;
            int g_DryClickLogs = 0;

            void OdfText(uint64_t packed, char (&out)[9])
            {
                std::memcpy(out, &packed, sizeof(packed));
                out[8] = 0;
            }

            // Reads what the rule needs. False when a read faults.
            bool ReadState(const uint8_t* weapon, uint8_t*& cls, bool& alternate, int& groupCount,
                           int& salvoCount, float& cycle)
            {
                __try
                {
                    cls = *reinterpret_cast<uint8_t* const*>(weapon + kWeaponClass);
                    if (!cls)
                        return false;
                    alternate = cls[kClassShotAlternate] != 0;
                    salvoCount = *reinterpret_cast<const int*>(cls + kClassSalvoCount);
                    groupCount = *reinterpret_cast<const int*>(weapon + kWeaponGroupCount);
                    cycle = *reinterpret_cast<const float*>(weapon + kWeaponCycleTime);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
                return true;
            }

            bool ReadOdfName(const uint8_t* cls, uint64_t& packed)
            {
                __try
                {
                    std::memcpy(&packed, cls + kClassOdfName, sizeof(packed));
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
                return packed != 0;
            }

            // Logs one line per weapon ODF that switches path, so a live run
            // shows which ODFs opted in.
            void NoteCannonPath(const uint8_t* cls, bool alternate, int groupCount, int salvoCount)
            {
                uint64_t packed = 0;
                if (!ReadOdfName(cls, packed) || g_LoggedCannonOdfs.size() >= kMaxLoggedOdfs ||
                    !g_LoggedCannonOdfs.insert(packed).second)
                    return;
                char odf[9];
                OdfText(packed, odf);
                Log(L"[MG_CANNON] %hs fires as a cannon (shotAlternate %d, group %d, salvoCount %d)\n", odf,
                    alternate ? 1 : 0, groupCount, salvoCount);
            }

            // ---- dry fire -------------------------------------------------

            struct DryFireRead
            {
                bool trigger = false;
                int ammo = 0;
                int ammoCost = 0;
                void* soundOwner = nullptr;
                // weapon +0x18: the unit (its +0x14 flags carry the user bit);
                // +0x10 is per weapon, so it cannot dedupe a group.
                const void* unit = nullptr;
                bool user = false;
            };

            bool ReadDryFireState(const uint8_t* weapon, DryFireRead& out)
            {
                __try
                {
                    out.trigger = weapon[kWeaponTrigger] != 0;
                    const uint8_t* ordnance = *reinterpret_cast<const uint8_t* const*>(weapon + kWeaponOrdnance);
                    const uint8_t* holder = *reinterpret_cast<const uint8_t* const*>(weapon + kWeaponAmmoHolder);
                    if (!ordnance || !holder)
                        return false;
                    out.ammoCost = *reinterpret_cast<const int*>(ordnance + kOrdnanceAmmoCost);
                    out.ammo = static_cast<int>(*reinterpret_cast<const uint32_t*>(holder + kHolderAmmo) ^ kAmmoXor);
                    out.soundOwner = *reinterpret_cast<void* const*>(weapon + kWeaponSoundOwner);
                    const uint8_t* obj76 = *reinterpret_cast<const uint8_t* const*>(weapon + kWeaponObj76);
                    out.unit = obj76;
                    out.user = obj76 &&(*reinterpret_cast<const uint32_t*>(obj76 + kObj76Flags) & kObj76UserFlag) != 0;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
                return true;
            }

            bool ReadTriggerOnly(const uint8_t* weapon, bool& trigger)
            {
                __try
                {
                    trigger = weapon[kWeaponTrigger] != 0;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
                return true;
            }

            void CopyRaw(const char* value, char (&out)[32])
            {
                out[0] = 0;
                if (!value)
                    return;
                for (size_t i = 0; i + 1 < sizeof(out); ++i)
                {
                    out[i] = value[i];
                    if (!value[i])
                        return;
                }
                out[sizeof(out) - 1] = 0;
            }

            // [WeaponClass] dryFireSound, else [MachineGunClass] dryFireSound.
            // As walker_free_head.cpp ReadWalkerKeys: outside BuildClass the
            // scope open loads the ODF (once per ODF: the result is cached).
            bool ReadDryFireKey(const char* odfFile, char (&raw)[32])
            {
                raw[0] = 0;
                void* scope = nullptr;
                __try
                {
                    g_OpenScope(&scope, odfFile);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
                if (!scope)
                    return false;
                bool ok = true;
                __try
                {
                    constexpr uint32_t key = TP::OdfHash("dryFireSound");
                    CopyRaw(g_RawGet(&scope, TP::OdfHash("WeaponClass"), key), raw);
                    if (!raw[0])
                        CopyRaw(g_RawGet(&scope, TP::OdfHash("MachineGunClass"), key), raw);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    ok = false;
                }
                __try
                {
                    g_PopScope(&scope);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    ok = false;
                }
                return ok;
            }

            // The class's dryFireSound, or empty. Reads the ODF on the first
            // dry press of each class.
            DryFireClass DryFireClassFor(const void* cls, uint64_t packed)
            {
                const auto found = g_DryFireClasses.find(cls);
                if (found != g_DryFireClasses.end() && found->second.packed == packed)
                    return found->second;
                DryFireClass data{};
                data.packed = packed;
                char odf[9];
                OdfText(packed, odf);
                char odfFile[16] = {};
                std::snprintf(odfFile, sizeof(odfFile), "%.8s.odf", odf);
                char raw[32];
                if (!ReadDryFireKey(odfFile, raw))
                {
                    if (g_LoggedReadFails.size() < kMaxLoggedOdfs && g_LoggedReadFails.insert(packed).second)
                        Log(L"[MG_CANNON] %hs: ODF could not be read; no dry-fire sound for this class\n", odf);
                }
                else if (raw[0] && !Policy::ParseSoundName(raw, data.sound))
                    Log(L"[MG_CANNON] %hs: dryFireSound \"%hs\" is not a sound name of 1-15 characters; ignored\n",
                        odf, raw);
                else if (data.sound[0])
                    Log(L"[MG_CANNON] %hs: dryFireSound \"%hs\"\n", odf, data.sound);
                if (g_DryFireClasses.size() >= kMaxDryFireClasses)
                    g_DryFireClasses.clear();
                g_DryFireClasses[cls] = data;
                return data;
            }

            // 0 = faulted, 1 = PlayGlobalSound returned null, 2 = sound started.
            int PlayDryClick(const char* name, void* owner, bool user)
            {
                __try
                {
                    alignas(8) uint8_t control[kSoundControlBytes] = {};
                    alignas(8) uint8_t prep[kSoundPrepBytes] = {};
                    g_SoundInitControl(control);
                    *reinterpret_cast<uint32_t*>(control + kSoundControlFlags) = kSoundOneShotFlags;
                    g_SoundInitPrep(prep);
                    if (user)
                        *reinterpret_cast<uint32_t*>(prep + kSoundPrepPriority) = kSoundPriorityUser;
                    return g_SoundPlay(name, owner, control, prep) ? 2 : 1;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return 0;
                }
            }

            // Runs before either Simulate (MachineGun::Simulate clears the
            // trigger byte).
            void DryFireTick(const uint8_t* weapon, const uint8_t* cls, bool singlePlayer)
            {
                if (!g_SoundPlay || !singlePlayer)
                    return;
                bool heldDry = g_HeldDry.count(weapon) != 0;
                bool trigger = false;
                // Cheap exit for the common case: trigger up, no press to end.
                if (!heldDry && (!ReadTriggerOnly(weapon, trigger) || !trigger))
                    return;
                DryFireRead state{};
                uint64_t packed = 0;
                DryFireClass data{};
                const char* sound = nullptr;
                // Only a dry press needs the key, so a press with ammo never
                // reads the ODF.
                if (ReadDryFireState(weapon, state) && state.trigger && state.ammoCost > 0 &&
                    state.ammo < state.ammoCost && ReadOdfName(cls, packed))
                {
                    data = DryFireClassFor(cls, packed);
                    if (data.sound[0])
                        sound = data.sound;
                }
                const bool click =
                    Policy::DryFireClick(true, sound != nullptr, state.trigger, state.ammo, state.ammoCost, heldDry);
                if (heldDry)
                {
                    if (g_HeldDry.size() >= kMaxHeldDry)
                        g_HeldDry.clear(); // weapons freed while held; a press may click twice
                    g_HeldDry.insert(weapon);
                }
                else
                {
                    g_HeldDry.erase(weapon);
                }
                if (!click)
                    return;
                // One click per unit: the first weapon of the group plays it.
                const ULONGLONG now = GetTickCount64();
                if (state.unit)
                {
                    const auto last = g_LastOwnerClick.find(state.unit);
                    if (last != g_LastOwnerClick.end() && now - last->second < kOwnerClickGapMs)
                        return;
                    if (g_LastOwnerClick.size() >= kMaxHeldDry)
                        g_LastOwnerClick.clear();
                    g_LastOwnerClick[state.unit] = now;
                }
                const int played = PlayDryClick(sound, state.soundOwner, state.user);
                if (g_DryClickLogs < kMaxDryClickLogs)
                {
                    ++g_DryClickLogs;
                    char odf[9];
                    OdfText(packed, odf);
                    static const wchar_t* const kResult[] = { L"faulted", L"sound returned no handle", L"played" };
                    Log(L"[MG_CANNON] %hs dry fire: ammo %d < cost %d, unit %p, %hs %ls%ls\n", odf, state.ammo,
                        state.ammoCost, state.unit, sound, kResult[played],
                        g_DryClickLogs == kMaxDryClickLogs ? L" (further clicks not logged)" : L"");
                }
            }

            // MachineGun vtable slot 6 (thiscall this, float dt; RET 4).
            // __fastcall gives the same contract: ecx = this, edx unused.
            void __fastcall SimulateHook(void* self, void* /*edx*/, float dt)
            {
                const FnSimulate stock = reinterpret_cast<FnSimulate>(g_SimulateNext);
                uint8_t* const weapon = static_cast<uint8_t*>(self);
                uint8_t* cls = nullptr;
                bool alternate = false;
                int groupCount = 0;
                int salvoCount = 0;
                float cycle = 0.0f;
                if (!weapon || !ReadState(weapon, cls, alternate, groupCount, salvoCount, cycle))
                {
                    stock(self, dt);
                    return;
                }
                const bool singlePlayer = IsSinglePlayerSession();
                DryFireTick(weapon, cls, singlePlayer);
                if (!Policy::UseCannonPath(singlePlayer, alternate, groupCount, salvoCount, cycle))
                {
                    stock(self, dt);
                    return;
                }
                NoteCannonPath(cls, alternate, groupCount, salvoCount);

                float& timer = *reinterpret_cast<float*>(weapon + kWeaponShotTimer);
                uint8_t& trigger = weapon[kWeaponTrigger];
                char& soundLead = reinterpret_cast<char&>(cls[kClassFireSound]);

                // 1-2: loop sound only, then put the firing state back.
                const float savedTimer = timer;
                const uint8_t savedTrigger = trigger;
                timer = kParkedTimer;
                __try
                {
                    stock(self, dt);
                }
                __finally
                {
                    timer = savedTimer;
                    trigger = savedTrigger;
                }

                // 3: Cannon firing with its one-shot blanked: the loop is the
                // only fire sound. The sim is single-threaded and the loop
                // start above already ran, so blanking the shared class byte
                // for this call is invisible to other weapons of the class.
                const char savedLead = soundLead;
                soundLead = '\0';
                __try
                {
                    reinterpret_cast<FnSimulate>(static_cast<uintptr_t>(g_CannonSimulate))(self, dt);
                }
                __finally
                {
                    soundLead = savedLead;
                }
            }

            bool InThisModule(const void* address)
            {
                HMODULE owner = nullptr;
                HMODULE self = nullptr;
                const DWORD flags = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                    GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;
                if (!address ||
                    !GetModuleHandleExW(flags, static_cast<LPCWSTR>(address), &owner) ||
                    !GetModuleHandleExW(flags, reinterpret_cast<LPCWSTR>(&InThisModule), &self))
                    return false;
                return owner == self;
            }

            // Dry fire is optional: a missed resolve leaves it off and the
            // cannon path still installs.
            void BindDryFire()
            {
                // Literal names at each call: patch_registration_tests checks them.
                const char* const names[] = {
                    "ParameterDB::OpenScope", "WeaponPresentation::RawGet", "WeaponPresentation::PopScope",
                    "Sound::InitControl", "Sound::InitPrep", "PlayGlobalSound",
                };
                const uintptr_t addr[] = {
                    HookEngine::ResolveNamedAddress("ParameterDB::OpenScope"),
                    HookEngine::ResolveNamedAddress("WeaponPresentation::RawGet"),
                    HookEngine::ResolveNamedAddress("WeaponPresentation::PopScope"),
                    HookEngine::ResolveNamedAddress("Sound::InitControl"),
                    HookEngine::ResolveNamedAddress("Sound::InitPrep"),
                    HookEngine::ResolveNamedAddress("PlayGlobalSound"),
                };
                static_assert(_countof(names) == _countof(addr), "one name per address");
                for (size_t i = 0; i < _countof(addr); ++i)
                    if (!addr[i])
                    {
                        Log(L"[MG_CANNON] %hs did not resolve; dryFireSound is off\n", names[i]);
                        return;
                    }
                g_OpenScope = reinterpret_cast<FnOpenScope>(addr[0]);
                g_RawGet = reinterpret_cast<FnRawGet>(addr[1]);
                g_PopScope = reinterpret_cast<FnPopScope>(addr[2]);
                g_SoundInitControl = reinterpret_cast<FnSoundInit>(addr[3]);
                g_SoundInitPrep = reinterpret_cast<FnSoundInit>(addr[4]);
                g_SoundPlay = reinterpret_cast<FnSoundPlay>(addr[5]);
            }
        }

        void InstallMachineGunCannonParamsIfPossible()
        {
            if (g_Installed)
                return;
            if (EnvFlagEnabled("OPENSHIM_DISABLE_MG_CANNON_PARAMS"))
            {
                Log(L"[MG_CANNON] disabled by environment\n");
                return;
            }
            uint32_t simulateAddr = 0;
            const HookEngine::EngineRow rows[] = {
                { "MachineGunVtable", &g_MachineGunVtable },
                { "MachineGunSimulate", &simulateAddr },
                { "CannonSimulate", &g_CannonSimulate },
            };
            if (!HookEngine::BindEngineRows("MachineGun cannon params", rows))
                return;
            if (!VtableTypeNameMatches(g_MachineGunVtable, ".?AVMachineGun@@"))
            {
                Log(L"[MG_CANNON] vtable 0x%08X is not MachineGun's; not installed\n", g_MachineGunVtable);
                return;
            }
            const uintptr_t slot = g_MachineGunVtable + kSimulateSlot * sizeof(void*);
            void* current = nullptr;
            __try
            {
                current = *reinterpret_cast<void**>(slot);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                current = nullptr;
            }
            // Chain onto another OpenShim wrapper if one got there first;
            // anything else fails closed.
            if (current != reinterpret_cast<void*>(static_cast<uintptr_t>(simulateAddr)) && !InThisModule(current))
            {
                Log(L"[MG_CANNON] Simulate slot 0x%08X holds 0x%08X, neither 0x%08X nor an OpenShim wrapper; "
                    L"not installed\n",
                    static_cast<uint32_t>(slot), static_cast<uint32_t>(reinterpret_cast<uintptr_t>(current)),
                    simulateAddr);
                return;
            }
            BindDryFire();
            void* vtableHolder = &g_MachineGunVtable;
            const ComVtablePatch::Result patched = ComVtablePatch::PatchEntry(
                vtableHolder, kSimulateSlot, reinterpret_cast<void*>(&SimulateHook), g_SimulateNext,
                ComVtablePatch::OnForeignWrapper::Refuse);
            if (!ComVtablePatch::Succeeded(patched) || !g_SimulateNext)
            {
                Log(L"[MG_CANNON] Simulate slot 0x%08X not patched (%d); not installed\n",
                    static_cast<uint32_t>(slot), static_cast<int>(patched));
                return;
            }
            g_Installed = true;
            Log(L"[MG_CANNON] installed (machinegun ODFs with shotAlternate or salvoCount > 1 fire "
                L"through Cannon::Simulate with the loop sound; dryFireSound %ls; single player only)\n",
                g_SoundPlay ? L"on" : L"off");
        }
    }
}
