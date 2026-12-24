// object_crash_guards.cpp
// BZR Open Shim - stock null reads in unit and weapon code that a script order
// or a missing ODF can reach. Each guard changes only the case that crashed.
//
//   1. A Pickup order whose craft has no path (#1779). The unit goes to the
//      target instead; with no target the order ends.
//   2. A dispenser weapon with no payload class (#1762): the item it drops is
//      from a pack that is not loaded. It does not fire.
//   3. A weaponmine whose weapon class is unknown (#1762), same cause. It works
//      as a mine that has no weapon. Four sites use the weapon: Init builds it
//      and switches it on, Simulate fires it, removal destroys it.
//   4. A weapon whose ordnance class is missing (#1812), same cause. It never
//      fires. Eight weapon classes, the AI fire control, and the ballistic aim
//      that is asked for without firing. The charge gun has its own guard
//      (chargegun_salvo_guard.cpp).
//
// Offsets and entry contracts were read on exact GOG Redux 2.2.301.
#include "object_crash_guards.h"
#include "hook_engine.h"
#include "patcher.h"
#include <Windows.h>
#include <cstddef>
#include <cstring>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            constexpr char kPickupName[] = "Pickup Missing Path Guard";
            constexpr char kDispenserName[] = "Dispenser Missing Payload Guard";
            constexpr char kMineBuildName[] = "Weapon Mine Missing Weapon Build Guard";
            constexpr char kMineArmName[] = "Weapon Mine Missing Weapon Arm Guard";
            constexpr char kMineSimulateName[] = "Weapon Mine Missing Weapon Simulate Guard";
            constexpr char kMineRemoveName[] = "Weapon Mine Missing Weapon Remove Guard";
            constexpr char kWeaponSimulateName[] = "Weapon Missing Ordnance Simulate Guard";
            constexpr char kFireControlName[] = "AI Fire Control Missing Ordnance Guard";
            constexpr char kBallisticAimName[] = "Ballistic Aim Missing Ordnance Guard";
            constexpr long kMaxLogs = 8;

            using FnTaskCall = void(__thiscall*)(void* task);
            using FnGetObj = void*(__cdecl*)(uint32_t handle);
            using FnObjectVirtual = void*(__thiscall*)(void* subObject);
            using FnWeaponReady = bool(__thiscall*)(void* weapon);
            using FnBuildWeapon = void*(__thiscall*)(void* weaponClass, uint32_t arg0, uint32_t arg1);
            using FnIsRemote = bool(__thiscall*)(void* subObject);
            using FnDestroyWeapon = void(__thiscall*)(void* weapon);
            using FnIteratorGet = void**(__thiscall*)(void* iterator);
            using FnWeaponRelease = void(__thiscall*)(void* weapon);
            using FnBallisticAim = bool(__thiscall*)(void* weapon, float* out, const float* target, uint32_t flag);

            FnTaskCall g_PickupChooseTarget = nullptr;
            FnGetObj g_GetObj = nullptr;
            FnWeaponReady g_WeaponReady = nullptr;
            FnBuildWeapon g_BuildWeapon = nullptr;
            void* g_CarrierTrigger = nullptr;
            FnIsRemote g_IsRemote = nullptr;
            FnDestroyWeapon g_DestroyWeapon = nullptr;
            FnIteratorGet g_WeaponIteratorGet = nullptr;
            void* g_FireControlOwner = nullptr;
            FnBallisticAim g_BallisticAim = nullptr;

            volatile long g_PickupLogs = 0;
            volatile long g_DispenserLogs = 0;
            volatile long g_MineLogs = 0;

            template <typename T>
            T& Field(void* base, size_t offset)
            {
                return *reinterpret_cast<T*>(static_cast<uint8_t*>(base) + offset);
            }

            // Virtual `slot` of the GameObject interface at object+0x18:
            // 0 = its GameObjectClass, 3 = its position (three floats).
            void* ObjectVirtual(void* object, size_t slot)
            {
                void* self = static_cast<uint8_t*>(object) + 0x18;
                return (*static_cast<FnObjectVirtual**>(self))[slot](self);
            }

            // Replaces PickupTask's "choose where to go" call (thiscall on the
            // task, nothing returned). State 2 reads the last point of the
            // craft's path (craft+0xB4) with no null check; this does the rest of
            // what stock does there, with the target's position instead.
            void __fastcall PickupTargetGuard(void* task, void*)
            {
                void* craft = Field<void*>(task, 0x28);
                void* path = Field<void*>(craft, 0xB4);
                if (Field<int>(task, 0x20) != 2 ||
                    (path && Field<int>(path, 4) > 0 && Field<void*>(path, 8)))
                {
                    g_PickupChooseTarget(task);
                    return;
                }

                const uint32_t handle = Field<uint32_t>(craft, 0xB0);
                void* target = g_GetObj(handle);
                if (InterlockedIncrement(&g_PickupLogs) <= kMaxLogs)
                    Log(L"[PICKUPGUARD] Pickup order with no path (target 0x%08X); %s\n", handle,
                        target ? L"the unit goes to the target" : L"the order ends");
                if (!target)
                {
                    Field<uint32_t>(task, 0x24) = 0;
                    Field<int>(task, 0x20) = 1; // what stock picks when there is nothing to fetch
                    return;
                }
                const float* position = static_cast<const float*>(ObjectVirtual(target, 3));
                Field<float>(task, 0x2C) = position[0];
                // -1 exactly would tell the next step to follow the missing path.
                Field<float>(task, 0x30) = position[1] == -1.0f ? -0.99f : position[1];
                Field<float>(task, 0x34) = position[2];
                Field<uint32_t>(task, 0x24) = handle;
                constexpr int kScrapKind = 7;
                Field<bool>(task, 0x48) = Field<int>(ObjectVirtual(target, 0), 0x1C) == kScrapKind;
            }

            // Replaces the dispenser's "may this weapon fire" call (thiscall on
            // the weapon). The caller reads the payload class at +0x0C unchecked
            // once this returns true; false takes its stock not-ready exit.
            bool __fastcall DispenserReadyGuard(void* weapon, void*)
            {
                if (Field<void*>(weapon, 0x0C))
                    return g_WeaponReady(weapon);
                if (InterlockedIncrement(&g_DispenserLogs) <= kMaxLogs)
                {
                    char name[32] = {};
                    if (void* weaponClass = Field<void*>(weapon, 0x08))
                        lstrcpynA(name, &Field<char>(weaponClass, 0x38), sizeof(name));
                    Log(L"[WEAPONGUARD] dispenser \"%hs\" has no payload: the ODF it drops is not loaded; "
                        L"it does not fire\n", name);
                }
                return false;
            }

            // Replaces WeaponMine Init's call that builds the weapon from its
            // class (thiscall, two stack arguments, callee cleans them). Init
            // stores the result at mine+0x240 and hands it to the carrier, which
            // takes null as an empty slot.
            void* __fastcall MineBuildGuard(void* weaponClass, void*, uint32_t arg0, uint32_t arg1)
            {
                return weaponClass ? g_BuildWeapon(weaponClass, arg0, arg1) : nullptr;
            }

            void __cdecl LogMineWithoutWeapon(void* mine)
            {
                if (InterlockedIncrement(&g_MineLogs) > kMaxLogs)
                    return;
                char name[9] = {}; // char[8] in the class, not always terminated
                std::memcpy(name, &Field<char>(ObjectVirtual(mine, 0), 0x30), 8);
                Log(L"[WEAPONGUARD] mine \"%hs\" has no weapon: its weaponName ODF is not loaded; "
                    L"it works without one\n", name);
            }

            // Replaces WeaponMine Init's last call before it uses the weapon
            // (0x00612897: thiscall on the carrier, one stack argument, callee
            // cleans it). The caller's [ebp-0x10] is the mine. After this call
            // Init calls through mine+0x240 unchecked and then reaches its
            // epilogue 0x27 bytes past the return address (0x0061289C ->
            // 0x006128C3), which restores everything from ebp. With no weapon,
            // go straight there.
            __declspec(naked) void MineArmGuard()
            {
                __asm
                {
                    mov eax, [ebp - 0x10]
                    cmp dword ptr [eax + 0x240], 0
                    jne stock
                    push eax
                    call LogMineWithoutWeapon
                    add esp, 4
                    pop eax
                    add esp, 4
                    add eax, 0x27
                    jmp eax
                stock:
                    jmp dword ptr [g_CarrierTrigger]
                }
            }

            // Replaces WeaponMine Simulate's "is this a remote object" call
            // (thiscall on mine+0x18). True skips the weapon part and still runs
            // the base simulate.
            bool __fastcall MineSimulateGuard(void* subObject, void*)
            {
                return !Field<void*>(subObject, 0x240 - 0x18) || g_IsRemote(subObject);
            }

            // Replaces the weapon destruction in WeaponMine's removal (thiscall
            // on the weapon, nothing returned).
            void __fastcall MineRemoveGuard(void* weapon, void*)
            {
                if (weapon)
                    g_DestroyWeapon(weapon);
            }

            // Main thread only (simulation and HUD). One line per weapon class,
            // because the simulate guard runs every tick.
            void __cdecl LogWeaponWithoutOrdnance(void* weapon)
            {
                static void* seen[kMaxLogs] = {};
                void* weaponClass = Field<void*>(weapon, 0x08);
                for (void*& entry : seen)
                {
                    if (entry == weaponClass)
                        return;
                    if (entry)
                        continue;
                    entry = weaponClass;
                    char name[32] = {};
                    if (weaponClass)
                        lstrcpynA(name, &Field<char>(weaponClass, 0x38), sizeof(name));
                    Log(L"[WEAPONGUARD] weapon \"%hs\" has no ordnance: the ordnance ODF it names is not loaded; "
                        L"it does not fire\n", name);
                    return;
                }
            }

            // Weapon classes whose Simulate reads the ordnance class at +0x0C
            // unchecked, by the class signature at class+0x0C. Other classes
            // check it themselves or have none by design. A charge gun's is null
            // until it is charged, so it must not be listed here.
            bool SimulateNeedsOrdnance(uint32_t signature)
            {
                switch (signature)
                {
                case 'BGUN': // beam gun
                case 'LNCH': // launcher
                case 'IMGL': // image launcher
                case 'THML': // thermal launcher
                case 'RDRL': // radar launcher (an object class, same slot)
                case 'RDET': // remote detonator
                case 'POPG': // popper gun
                case 'TRGT': // targeting gun
                    return true;
                default:
                    return false;
                }
            }

            // The weapon loop in SimulateAll 0x00611270 passes over a weapon
            // when the word at +0x10 of the object at weapon+0x10 is not zero,
            // and reads nothing else from it first. This one is always passed over.
            struct SkippedOwner
            {
                uint8_t pad[0x10];
                uint16_t skip;
            };
            struct SkippedWeapon
            {
                uint8_t pad[0x10];
                SkippedOwner* owner;
            };
            static_assert(offsetof(SkippedOwner, skip) == 0x10 && offsetof(SkippedWeapon, owner) == 0x10);
            SkippedOwner g_SkippedOwner = { {}, 1 };
            SkippedWeapon g_SkippedWeapon = { {}, &g_SkippedOwner };
            void* g_SkippedWeaponPointer = &g_SkippedWeapon;

            // Replaces the loop's iterator read (thiscall on the iterator,
            // returns Weapon**). Stock Simulate clears the trigger every tick,
            // so a weapon that is passed over still gets its Release (slot 3).
            void** __fastcall WeaponSimulateGuard(void* iterator, void*)
            {
                void** slot = g_WeaponIteratorGet(iterator);
                void* weapon = *slot;
                void* weaponClass = Field<void*>(weapon, 0x08);
                if (!weaponClass)
                    return slot;
                const uint32_t signature = Field<uint32_t>(weaponClass, 0x0C);
                // A targeting gun also fires a lead shot to get its lock, from
                // a second ordnance class (its leaderName or its own ODF).
                const bool missing = !Field<void*>(weapon, 0x0C) ||
                                     (signature == 'TRGT' && !Field<void*>(weapon, 0xC4));
                if (!missing || !SimulateNeedsOrdnance(signature))
                    return slot;
                LogWeaponWithoutOrdnance(weapon);
                (*static_cast<FnWeaponRelease**>(weapon))[3](weapon);
                return &g_SkippedWeaponPointer;
            }

            // Replaces the first call of the AI fire control 0x00604130
            // (0x00604154: thiscall on the owner, no stack arguments, result in
            // eax). The caller's [ebp-0x10C] is the task and task+0xB4 its
            // current weapon. For a radar launcher the function then reads the
            // missile's object class unchecked. With none, leave through the
            // function's own exit, 0x10FA bytes past the return address
            // (0x00604159 -> 0x00605253), which restores everything from ebp.
            __declspec(naked) void AiFireControlGuard()
            {
                __asm
                {
                    mov eax, [ebp - 0x10C]
                    mov eax, [eax + 0xB4]
                    test eax, eax
                    je stock
                    cmp dword ptr [eax + 0x0C], 0
                    jne stock
                    mov eax, [eax + 0x08]
                    test eax, eax
                    je stock
                    cmp dword ptr [eax + 0x0C], 0x5244524C // 'RDRL'
                    jne stock
                    pop eax
                    add eax, 0x10FA
                    jmp eax
                stock:
                    jmp dword ptr [g_FireControlOwner]
                }
            }

            // Replaces the ballistic aim call inside 0x0056B160 (thiscall on the
            // weapon, three stack arguments, callee cleans them; false = the
            // target is out of reach). The HUD asks for a selected weapon too,
            // so this is reached without firing. Callers use *out either way.
            bool __fastcall BallisticAimGuard(void* weapon, void*, float* out, const float* target, uint32_t flag)
            {
                if (Field<void*>(weapon, 0x0C))
                    return g_BallisticAim(weapon, out, target, flag);
                LogWeaponWithoutOrdnance(weapon);
                *out = 0.0f;
                return false;
            }

            struct Guard
            {
                const char* name;
                void* detour;
                void** original;
            };

            const Guard kGuards[] = {
                { kPickupName, reinterpret_cast<void*>(PickupTargetGuard), reinterpret_cast<void**>(&g_PickupChooseTarget) },
                { kDispenserName, reinterpret_cast<void*>(DispenserReadyGuard), reinterpret_cast<void**>(&g_WeaponReady) },
                { kMineBuildName, reinterpret_cast<void*>(MineBuildGuard), reinterpret_cast<void**>(&g_BuildWeapon) },
                { kMineArmName, reinterpret_cast<void*>(MineArmGuard), &g_CarrierTrigger },
                { kMineSimulateName, reinterpret_cast<void*>(MineSimulateGuard), reinterpret_cast<void**>(&g_IsRemote) },
                { kMineRemoveName, reinterpret_cast<void*>(MineRemoveGuard), reinterpret_cast<void**>(&g_DestroyWeapon) },
                { kWeaponSimulateName, reinterpret_cast<void*>(WeaponSimulateGuard), reinterpret_cast<void**>(&g_WeaponIteratorGet) },
                { kFireControlName, reinterpret_cast<void*>(AiFireControlGuard), &g_FireControlOwner },
                { kBallisticAimName, reinterpret_cast<void*>(BallisticAimGuard), reinterpret_cast<void**>(&g_BallisticAim) },
            };

            const Guard* FindGuard(const char* name)
            {
                for (const Guard& guard : kGuards)
                    if (std::strcmp(name, guard.name) == 0)
                        return &guard;
                return nullptr;
            }
        }

        bool IsObjectCrashGuardPatchName(const char* name)
        {
            return FindGuard(name) != nullptr;
        }

        uint32_t PrepareObjectCrashGuard(const char* name, uint32_t site, void* originalTarget)
        {
            const Guard* guard = FindGuard(name);
            if (guard && guard->original == reinterpret_cast<void**>(&g_PickupChooseTarget))
            {
                g_GetObj = reinterpret_cast<FnGetObj>(
                    static_cast<uintptr_t>(HookEngine::EngineAddress("GameObjectHandleGetObj")));
                if (!g_GetObj)
                    guard = nullptr;
            }
            if (!guard || !originalTarget)
            {
                Log(L"[CRASHGUARD] %hs not installed site=0x%08X original=%p; leaving stock call\n",
                    name, site, originalTarget);
                return 0;
            }
            *guard->original = originalTarget;
            return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(guard->detour));
        }
    }
}
