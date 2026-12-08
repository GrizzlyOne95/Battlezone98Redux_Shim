// launcher_salvo.cpp
// BZR Open Shim - Launcher salvo and shot variance: a launcher weapon ODF
// (classLabel launcher / thermallauncher / imagelauncher: Hornet, Shadower)
// may set salvoCount, salvoDelay and shotVariance, as a Cannon does
// (Battlezone 1.5 added the same keys).
//
// Stock (GOG 2.2.301): Launcher::Simulate 0x004F82D0 is slot 6 (+0x18) of
// the Launcher, ImageLauncher and ThermalLauncher vtables. It adds dt to the
// clock (weapon +0xC0). With no lock (+0xE4 == 0), the trigger byte (+0xE0)
// set, or the aim gate 0x00611840 (thiscall weapon, returns al) failing, it
// clamps a positive clock to 0. Otherwise, with a positive clock, when the
// ammo (holder +0xD8; [holder+0x210] xor 0x33333333, FUN_00417c80) is at
// least class +0x34 it plays the class fire sound (+0x58, control flags
// 0x1000), debits [ordnance +0x0C]+0x4C through holder vtable +0x18, builds
// the muzzle matrix 0x0081FE60(out, [w+0x10]+0x20, w+0x28), creates the
// round with the OrdnanceClass factory 0x00586FF0 (ECX = ordnance class,
// matrix, owner [w+0x18]; RET 8) and hands it the lock:
// GetObj 0x004DA060 (cdecl handle -> object or null) then 0x0056A490
// (thiscall round, object; RET 4; stores the object's handle at round
// +0xF0). It then clears the lock, +0xC4 (0.0f), +0xD0, takes shotDelay
// (class +0x84) off the clock, and clears the trigger byte. The class
// loader 0x004F8BC0 reads none of the salvo/variance keys.
//
// Hook: slot 6 of the three vtables. For a class whose ODF opts in
// (salvoCount > 1 or shotVariance > 0, from [WeaponClass] or
// [LauncherClass]/[ThermalLauncherClass]/[ImageLauncherClass]) in single
// player, the wrapper runs the stock logic above itself, with the spread
// Cannon::Simulate applies (0x0048EFE0: R = 0x0081ED60(out, r2 * v, r1 * v),
// r from 0x004464C0, then 0x0081FE60(out, R, muzzle)), and keeps the rest of
// the salvo in a side table: salvoCount - 1 more rounds, salvoDelay apart,
// each paying ammo and getting the same target. A salvo ends when ammo runs
// out, the target handle no longer resolves, or the weapon's class, owner
// or ordnance changed. Everything else (other ODFs, multiplayer) runs stock.
//
// Kill switch: OPENSHIM_DISABLE_LAUNCHER_SALVO=1.
// Keys, limits and live checklist: Docs/LAUNCHER_SALVO.md.

#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "com_vtable_patch.h"
#include "hook_engine.h"
#include "patcher.h"
#include "shim_log.h"
#include "tracked_vehicle_physics.h"

#include <windows.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdarg>
#include <unordered_map>
#include <unordered_set>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            namespace TP = TrackedPhysics;

            constexpr size_t kSimulateSlot = 6;
            constexpr size_t kVtableCount = 3;

            // Launcher weapon fields (GOG 2.2.301; see the header comment).
            constexpr size_t kWeaponClass = 0x08;
            constexpr size_t kWeaponOrdnance = 0x0C;
            constexpr size_t kWeaponSoundOwner = 0x10; // also the muzzle frame: +0x20 matrix
            constexpr size_t kWeaponOwner = 0x18;
            constexpr size_t kWeaponHardpoint = 0x28;
            constexpr size_t kWeaponClock = 0xC0;
            constexpr size_t kWeaponLockTimer = 0xC4;
            constexpr size_t kWeaponLockCount = 0xD0;
            constexpr size_t kWeaponAmmoHolder = 0xD8;
            constexpr size_t kWeaponTrigger = 0xE0;
            constexpr size_t kWeaponLock = 0xE4;
            constexpr size_t kFrameMatrix = 0x20;

            constexpr size_t kClassOdfName = 0x18; // 8 characters, no extension
            constexpr size_t kClassAmmoNeed = 0x34;
            constexpr size_t kClassFireSound = 0x58;
            constexpr size_t kClassShotDelay = 0x84;

            constexpr size_t kOrdnanceAmmoCost = 0x4C;
            constexpr size_t kHolderAmmo = 0x210;
            constexpr uint32_t kAmmoXor = 0x33333333u;
            constexpr size_t kHolderAddAmmoSlot = 6; // vtable +0x18

            constexpr size_t kSoundControlBytes = 0x2C;
            constexpr size_t kSoundPrepBytes = 0x1C;
            constexpr size_t kSoundControlFlags = 0x10;
            constexpr uint32_t kSoundOneShotFlags = 0x1000;

            constexpr size_t kMatrixBytes = 0x40;
            constexpr size_t kMatrixPosition = 0x28; // three doubles
            // Sub-frame back-dating, as the Cannon salvo (0x0048EFE0) does
            // per round: position -= velocity * t, then round +0x10 = t,
            // with t = shot timer - dt. Velocity is the holder's euler
            // (GameObject +0x114, FUN_0045c490) +0x18, three floats.
            constexpr size_t kHolderVelocity = 0x114 + 0x18;
            constexpr size_t kOrdnanceSubframe = 0x10;
            constexpr int kMaxSalvoCount = 32;
            constexpr size_t kMaxClasses = 256;
            constexpr size_t kMaxSalvos = 256;
            constexpr size_t kMaxLoggedOdfs = 32;

            using FnSimulate = void(__thiscall*)(void* self, float dt);
            using FnAimGate = bool(__thiscall*)(void* weapon);
            using FnMatMul = void*(__cdecl*)(void* out, const void* a, const void* b);
            using FnRotation = void*(__cdecl*)(void* out, float pitch, float yaw);
            using FnRandom = float(__cdecl*)();
            using FnFactory = void*(__thiscall*)(void* ordnanceClass, const void* matrix, void* owner);
            using FnGetObj = void*(__cdecl*)(uint32_t handle);
            using FnSetTarget = void(__thiscall*)(void* round, void* target);
            using FnAddAmmo = void(__thiscall*)(void* holder, int delta);
            using FnOpenScope = void*(__thiscall*)(void*, const char*);
            using FnRawGet = const char*(__thiscall*)(void*, uint32_t, uint32_t);
            using FnPopScope = void(__thiscall*)(void*);
            using FnSoundInit = void(__cdecl*)(void* block);
            using FnSoundPlay = void*(__cdecl*)(const char* name, void* owner, void* control, void* prep);

            bool g_Installed = false;
            uint32_t g_Vtables[kVtableCount] = {};
            void* g_SimulateNext[kVtableCount] = {};

            FnAimGate g_AimGate = nullptr;
            FnMatMul g_MatMul = nullptr;
            FnRotation g_Rotation = nullptr;
            FnRandom g_Random = nullptr;
            FnFactory g_Factory = nullptr;
            FnGetObj g_GetObj = nullptr;
            FnSetTarget g_SetTarget = nullptr;
            FnOpenScope g_OpenScope = nullptr;
            FnRawGet g_RawGet = nullptr;
            FnPopScope g_PopScope = nullptr;
            FnSoundInit g_SoundInitControl = nullptr;
            FnSoundInit g_SoundInitPrep = nullptr;
            FnSoundPlay g_SoundPlay = nullptr;

            // Per class, checked against the packed ODF name (a freed class
            // whose address is reused by another ODF is read again). A failed
            // read caches "not opted in". Sim thread only, so no locks.
            struct ClassKeys
            {
                uint64_t packed = 0;
                bool optedIn = false;
                int salvoCount = 1;
                float salvoDelay = 0.0f;
                float shotVariance = 0.0f;
            };
            std::unordered_map<const void*, ClassKeys> g_Classes;

            // Rest of a salvo, keyed by weapon. Only read inside that
            // weapon's own Simulate call; class, owner and ordnance must
            // still match, so a reused address never fires a stale salvo.
            // (No owner-handle check: [w+0x18] is not a GameObject that
            // GameObject::GetHandle reads; it returned 0 live. A salvo lasts
            // under a second and re-checks its target handle every round.)
            struct Salvo
            {
                const void* cls = nullptr;
                const void* owner = nullptr;
                const void* ordnance = nullptr;
                uint32_t target = 0;
                int remaining = 0;
                float timer = 0.0f;
                uint64_t lastCall = 0; // g_LauncherCalls at its last tick
                int tracedTicks = 0;
            };
            std::unordered_map<const void*, Salvo> g_Salvos;
            std::unordered_map<uint64_t, bool> g_LoggedOdfs;

            // ---- diagnostics: first lines only, so a live run shows where a
            // salvo goes without flooding the log.
            constexpr LONG kMaxDiagLines = 64;
            constexpr int kMaxTracedTicks = 4;
            // Staleness is counted in launcher Simulate calls, not wall time,
            // so a paused game (no calls) never drops a salvo. A live weapon
            // ticks once a frame, far inside this many calls by all launchers.
            constexpr uint64_t kStaleSalvoCalls = 4096;
            uint64_t g_LauncherCalls = 0;

            LONG g_DiagLines = 0;

            void Diag(const wchar_t* format, ...)
            {
                if (g_DiagLines >= kMaxDiagLines)
                    return;
                ++g_DiagLines;
                wchar_t line[320];
                va_list args;
                va_start(args, format);
                _vsnwprintf_s(line, _countof(line), _TRUNCATE, format, args);
                va_end(args);
                Log(L"[LAUNCHER_SALVO] %ls%ls\n", line,
                    g_DiagLines == kMaxDiagLines ? L" (further diagnostics not logged)" : L"");
            }

            constexpr int kMaxStockObservations = 8;
            int g_StockObservations = 0;
            constexpr size_t kMaxSeenWeapons = 16;
            std::unordered_set<const void*> g_SeenWeapons;

            enum class FireResult
            {
                Fired,
                TargetGone,
                MissingPart,
                Faulted,
            };

            const wchar_t* FireResultText(FireResult result)
            {
                switch (result)
                {
                case FireResult::Fired: return L"fired";
                case FireResult::TargetGone: return L"target handle no longer resolves";
                case FireResult::MissingPart: return L"no ordnance, ammo holder or muzzle frame";
                default: return L"engine call faulted";
                }
            }

            void OdfText(uint64_t packed, char (&out)[9])
            {
                std::memcpy(out, &packed, sizeof(packed));
                out[8] = 0;
            }

            bool ReadOdfName(const uint8_t* weapon, const uint8_t*& cls, uint64_t& packed)
            {
                __try
                {
                    cls = *reinterpret_cast<const uint8_t* const*>(weapon + kWeaponClass);
                    if (!cls)
                        return false;
                    std::memcpy(&packed, cls + kClassOdfName, sizeof(packed));
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
                return packed != 0;
            }

            // Leading number of a raw ODF value ("3", "0.25", "\"3\" // c").
            bool ParseNumber(const char* raw, double& out)
            {
                if (!raw)
                    return false;
                while (*raw == ' ' || *raw == '\t' || *raw == '"')
                    ++raw;
                char* end = nullptr;
                const double value = std::strtod(raw, &end);
                if (end == raw || !std::isfinite(value))
                    return false;
                out = value;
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

            // First of [WeaponClass], [LauncherClass], [ThermalLauncherClass],
            // [ImageLauncherClass] that has the key.
            void GetKey(void* scope, uint32_t key, char (&raw)[32])
            {
                constexpr uint32_t sections[] = {
                    TP::OdfHash("WeaponClass"), TP::OdfHash("LauncherClass"),
                    TP::OdfHash("ThermalLauncherClass"), TP::OdfHash("ImageLauncherClass"),
                };
                raw[0] = 0;
                for (const uint32_t section : sections)
                {
                    CopyRaw(g_RawGet(&scope, section, key), raw);
                    if (raw[0])
                        return;
                }
            }

            // As machinegun_cannon_params.cpp ReadDryFireKey: outside
            // BuildClass the scope open loads the ODF (once per class).
            bool ReadKeys(const char* odfFile, char (&count)[32], char (&delay)[32], char (&variance)[32])
            {
                count[0] = delay[0] = variance[0] = 0;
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
                    GetKey(scope, TP::OdfHash("salvoCount"), count);
                    GetKey(scope, TP::OdfHash("salvoDelay"), delay);
                    GetKey(scope, TP::OdfHash("shotVariance"), variance);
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

            ClassKeys KeysFor(const void* cls, uint64_t packed)
            {
                const auto found = g_Classes.find(cls);
                if (found != g_Classes.end() && found->second.packed == packed)
                    return found->second;
                ClassKeys keys{};
                keys.packed = packed;
                char odf[9];
                OdfText(packed, odf);
                char odfFile[16] = {};
                std::snprintf(odfFile, sizeof(odfFile), "%.8s.odf", odf);
                char rawCount[32], rawDelay[32], rawVariance[32];
                const bool read = ReadKeys(odfFile, rawCount, rawDelay, rawVariance);
                double value = 0.0;
                if (read && ParseNumber(rawCount, value) && value > 1.0)
                    keys.salvoCount = value > kMaxSalvoCount ? kMaxSalvoCount : static_cast<int>(value);
                if (read && ParseNumber(rawDelay, value) && value > 0.0)
                    keys.salvoDelay = static_cast<float>(value);
                if (read && ParseNumber(rawVariance, value) && value > 0.0)
                    keys.shotVariance = static_cast<float>(value);
                keys.optedIn = keys.salvoCount > 1 || keys.shotVariance > 0.0f;
                // Change-only: one line per ODF the first time, and again
                // only if a re-read gives a different verdict.
                const auto logged = g_LoggedOdfs.find(packed);
                if ((logged == g_LoggedOdfs.end() || logged->second != keys.optedIn) &&
                    (keys.optedIn || !read) && g_LoggedOdfs.size() < kMaxLoggedOdfs)
                {
                    g_LoggedOdfs[packed] = keys.optedIn;
                    if (!read)
                        Log(L"[LAUNCHER_SALVO] %hs: ODF could not be read; runs stock\n", odf);
                    else
                        Log(L"[LAUNCHER_SALVO] %hs opts in: salvoCount %d, salvoDelay %.3f, shotVariance %.4f\n",
                            odf, keys.salvoCount, keys.salvoDelay, keys.shotVariance);
                }
                if (g_Classes.size() >= kMaxClasses)
                    g_Classes.clear();
                g_Classes[cls] = keys;
                return keys;
            }

            // ---- engine calls (all faults caught) -------------------------

            // Ammo as FUN_00417c80 reads it. False when it faults.
            bool ReadAmmo(const uint8_t* weapon, int& ammo)
            {
                __try
                {
                    const uint8_t* holder = *reinterpret_cast<const uint8_t* const*>(weapon + kWeaponAmmoHolder);
                    if (!holder)
                        return false;
                    ammo = static_cast<int>(*reinterpret_cast<const uint32_t*>(holder + kHolderAmmo) ^ kAmmoXor);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
                return true;
            }

            bool ReadLockState(const uint8_t* weapon, uint32_t& lock, uint8_t& trigger)
            {
                __try
                {
                    lock = *reinterpret_cast<const uint32_t*>(weapon + kWeaponLock);
                    trigger = weapon[kWeaponTrigger];
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
                return true;
            }

            void PlayFireSound(uint8_t* weapon, const uint8_t* cls)
            {
                __try
                {
                    if (!cls[kClassFireSound])
                        return;
                    alignas(8) uint8_t control[kSoundControlBytes] = {};
                    alignas(8) uint8_t prep[kSoundPrepBytes] = {};
                    g_SoundInitControl(control);
                    *reinterpret_cast<uint32_t*>(control + kSoundControlFlags) = kSoundOneShotFlags;
                    g_SoundInitPrep(prep);
                    g_SoundPlay(reinterpret_cast<const char*>(cls + kClassFireSound),
                                *reinterpret_cast<void**>(weapon + kWeaponSoundOwner), control, prep);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
            }

            // One round, as stock: debit, muzzle matrix (spread by
            // shotVariance like Cannon), factory, target handoff. With
            // requireTarget the round is not fired when the handle no longer
            // resolves (salvo rounds); the stock first round hands over
            // whatever GetObj returns, null included.
            // backdate: a salvo round fired late within this tick; it starts
            // where the holder was "late" seconds earlier (position only)
            // and the round flies that time on its first update.
            FireResult FireRound(uint8_t* weapon, uint32_t target, float variance, bool requireTarget,
                                 bool backdate = false, float late = 0.0f)
            {
                __try
                {
                    void* target_obj = g_GetObj(target);
                    if (requireTarget && !target_obj)
                        return FireResult::TargetGone;
                    void* const ordnance = *reinterpret_cast<void**>(weapon + kWeaponOrdnance);
                    void* const holder = *reinterpret_cast<void**>(weapon + kWeaponAmmoHolder);
                    const uint8_t* const frame = *reinterpret_cast<const uint8_t* const*>(weapon + kWeaponSoundOwner);
                    if (!ordnance || !holder || !frame)
                        return FireResult::MissingPart;
                    const int cost = *reinterpret_cast<const int*>(static_cast<const uint8_t*>(ordnance) +
                                                                   kOrdnanceAmmoCost);
                    void* const* holderVtable = *reinterpret_cast<void* const* const*>(holder);
                    reinterpret_cast<FnAddAmmo>(holderVtable[kHolderAddAmmoSlot])(holder, -cost);

                    alignas(8) uint8_t muzzle[kMatrixBytes];
                    alignas(8) uint8_t scratch[kMatrixBytes];
                    std::memcpy(muzzle, g_MatMul(scratch, frame + kFrameMatrix, weapon + kWeaponHardpoint),
                                kMatrixBytes);
                    if (variance > 0.0f)
                    {
                        // Cannon order: the first draw is the yaw, the second the pitch.
                        const float yaw = g_Random() * variance;
                        const float pitch = g_Random() * variance;
                        alignas(8) uint8_t spread[kMatrixBytes];
                        std::memcpy(spread, g_Rotation(scratch, pitch, yaw), kMatrixBytes);
                        alignas(8) uint8_t aimed[kMatrixBytes];
                        std::memcpy(aimed, g_MatMul(scratch, spread, muzzle), kMatrixBytes);
                        std::memcpy(muzzle, aimed, kMatrixBytes);
                    }
                    if (backdate)
                    {
                        const float* const v =
                            reinterpret_cast<const float*>(static_cast<const uint8_t*>(holder) + kHolderVelocity);
                        double* const p = reinterpret_cast<double*>(muzzle + kMatrixPosition);
                        for (int i = 0; i < 3; ++i)
                            p[i] -= static_cast<double>(v[i]) * late;
                    }
                    void* const round = g_Factory(ordnance, muzzle, *reinterpret_cast<void**>(weapon + kWeaponOwner));
                    if (round)
                    {
                        if (backdate)
                            *reinterpret_cast<float*>(static_cast<uint8_t*>(round) + kOrdnanceSubframe) = late;
                        g_SetTarget(round, target_obj);
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return FireResult::Faulted;
                }
                return FireResult::Fired;
            }

            bool AimGateOpen(uint8_t* weapon)
            {
                __try
                {
                    return g_AimGate(weapon);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
            }

            struct Snapshot
            {
                const void* owner = nullptr;
                const void* ordnance = nullptr;
                int ammoNeed = 0;
                int ordnanceCost = 0;
                float shotDelay = 0.0f;
            };

            bool ReadSnapshot(const uint8_t* weapon, const uint8_t* cls, Snapshot& out)
            {
                __try
                {
                    out.owner = *reinterpret_cast<void* const*>(weapon + kWeaponOwner);
                    out.ordnance = *reinterpret_cast<void* const*>(weapon + kWeaponOrdnance);
                    out.ammoNeed = *reinterpret_cast<const int*>(cls + kClassAmmoNeed);
                    out.shotDelay = *reinterpret_cast<const float*>(cls + kClassShotDelay);
                    out.ordnanceCost = out.ordnance ? *reinterpret_cast<const int*>(
                                                          static_cast<const uint8_t*>(out.ordnance) + kOrdnanceAmmoCost)
                                                    : 0;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
                return true;
            }

            // ---- salvo ----------------------------------------------------

            void AdvanceSalvo(uint8_t* weapon, const uint8_t* cls, const ClassKeys& keys, const Snapshot& snap,
                              float dt)
            {
                const auto found = g_Salvos.find(weapon);
                if (found == g_Salvos.end())
                    return;
                Salvo& salvo = found->second;
                if (salvo.cls != cls || salvo.owner != snap.owner || !snap.owner || salvo.ordnance != snap.ordnance ||
                    !snap.ordnance)
                {
                    Diag(L"salvo cancel w=%p: weapon changed (class %p->%p, owner %p->%p, ordnance %p->%p)", weapon,
                         salvo.cls, cls, salvo.owner, snap.owner, salvo.ordnance, snap.ordnance);
                    g_Salvos.erase(found);
                    return;
                }
                salvo.timer += dt;
                salvo.lastCall = g_LauncherCalls;
                if (salvo.tracedTicks < kMaxTracedTicks)
                {
                    ++salvo.tracedTicks;
                    Diag(L"salvo tick w=%p dt %.4f timer %.4f left %d", weapon, dt, salvo.timer, salvo.remaining);
                }
                while (salvo.remaining > 0 && salvo.timer >= 0.0f)
                {
                    int ammo = 0;
                    const int need = snap.ammoNeed > snap.ordnanceCost ? snap.ammoNeed : snap.ordnanceCost;
                    if (!ReadAmmo(weapon, ammo) || ammo < need)
                    {
                        Diag(L"salvo cancel w=%p: ammo %d < need %d (class %d, round %d)", weapon, ammo, need,
                             snap.ammoNeed, snap.ordnanceCost);
                        salvo.remaining = 0;
                        break;
                    }
                    // salvo.timer is seconds since this round fell due.
                    const FireResult fired =
                        FireRound(weapon, salvo.target, keys.shotVariance, true, true, salvo.timer - dt);
                    if (fired != FireResult::Fired)
                    {
                        Diag(L"salvo cancel w=%p: %ls (target %08X)", weapon, FireResultText(fired), salvo.target);
                        salvo.remaining = 0;
                        break;
                    }
                    --salvo.remaining;
                    salvo.timer -= keys.salvoDelay;
                    Diag(L"salvo round w=%p fired %.4f s late, ammo was %d, %d left", weapon, salvo.timer + keys.salvoDelay, ammo, salvo.remaining);
                }
                if (salvo.remaining <= 0)
                    g_Salvos.erase(found);
            }

            // Launcher::Simulate as stock (see the header), with spread and
            // the salvo start.
            void SimulateOptedIn(uint8_t* weapon, const uint8_t* cls, const ClassKeys& keys, float dt)
            {
                Snapshot snap{};
                if (!ReadSnapshot(weapon, cls, snap))
                {
                    Diag(L"w=%p: weapon fields unreadable; tick skipped", weapon);
                    return;
                }
                AdvanceSalvo(weapon, cls, keys, snap, dt);

                float& clock = *reinterpret_cast<float*>(weapon + kWeaponClock);
                uint32_t& lock = *reinterpret_cast<uint32_t*>(weapon + kWeaponLock);
                uint8_t& trigger = weapon[kWeaponTrigger];
                clock += dt;
                if (lock == 0 || trigger != 0 || !AimGateOpen(weapon))
                {
                    if (clock > 0.0f)
                        clock = 0.0f;
                }
                else if (clock > 0.0f)
                {
                    int ammo = 0;
                    const uint32_t target = lock;
                    if (ReadAmmo(weapon, ammo) && ammo >= snap.ammoNeed)
                    {
                        PlayFireSound(weapon, cls);
                        const FireResult fired = FireRound(weapon, target, keys.shotVariance, false);
                        if (fired != FireResult::Fired)
                            Diag(L"w=%p first round not fired: %ls", weapon, FireResultText(fired));
                        else if (keys.salvoCount > 1 && snap.ordnance && snap.owner)
                        {
                            if (g_Salvos.size() >= kMaxSalvos)
                                g_Salvos.clear(); // weapons freed mid-salvo
                            Salvo& salvo = g_Salvos[weapon];
                            salvo = Salvo{};
                            salvo.cls = cls;
                            salvo.owner = snap.owner;
                            salvo.ordnance = snap.ordnance;
                            salvo.target = target;
                            salvo.remaining = keys.salvoCount - 1;
                            salvo.timer = -keys.salvoDelay;
                            salvo.lastCall = g_LauncherCalls;
                            Diag(L"salvo start w=%p owner %p target %08X (obj %p), ammo was %d (class need %d, "
                                 L"round %d), %d more every %.3f s",
                                 weapon, snap.owner, target, g_GetObj ? g_GetObj(target) : nullptr, ammo,
                                 snap.ammoNeed, snap.ordnanceCost, salvo.remaining, keys.salvoDelay);
                        }
                    }
                    else
                        Diag(L"w=%p release with lock %08X: ammo %d < class need %d; no round (as stock)", weapon,
                             target, ammo, snap.ammoNeed);
                    lock = 0;
                    *reinterpret_cast<float*>(weapon + kWeaponLockTimer) = 0.0f;
                    *reinterpret_cast<uint32_t*>(weapon + kWeaponLockCount) = 0;
                    clock -= snap.shotDelay;
                }
                trigger = 0;
            }

            // A salvo whose weapon has not ticked for a while: its Simulate
            // stopped being called (weapon freed or hidden). Dropped, logged.
            void DropStaleSalvos()
            {
                for (auto it = g_Salvos.begin(); it != g_Salvos.end();)
                {
                    if (g_LauncherCalls - it->second.lastCall > kStaleSalvoCalls)
                    {
                        Diag(L"salvo cancel w=%p: its Simulate missed %llu launcher calls", it->first,
                             g_LauncherCalls - it->second.lastCall);
                        it = g_Salvos.erase(it);
                    }
                    else
                        ++it;
                }
            }

            bool RunOptedIn(uint8_t* weapon, const uint8_t* cls, const ClassKeys& keys, float dt)
            {
                __try
                {
                    SimulateOptedIn(weapon, cls, keys, dt);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    return false;
                }
                return true;
            }

            void SimulateCommon(size_t index, void* self, float dt)
            {
                const FnSimulate stock = reinterpret_cast<FnSimulate>(g_SimulateNext[index]);
                uint8_t* const weapon = static_cast<uint8_t*>(self);
                const uint8_t* cls = nullptr;
                uint64_t packed = 0;
                ++g_LauncherCalls;
                if (!weapon || !IsSinglePlayerSession() || !ReadOdfName(weapon, cls, packed))
                {
                    if (!g_Salvos.empty())
                        g_Salvos.erase(weapon);
                    stock(self, dt);
                    return;
                }
                if (!g_Salvos.empty())
                    DropStaleSalvos();
                const ClassKeys keys = KeysFor(cls, packed);
                if (!keys.optedIn)
                {
                    if (!g_Salvos.empty())
                        g_Salvos.erase(weapon);
                    if (g_StockObservations >= kMaxStockObservations)
                    {
                        stock(self, dt);
                        return;
                    }
                    // Diagnostics: note the first stock releases, so a run
                    // can compare stock and opted-in launchers.
                    uint32_t lockBefore = 0, lockAfter = 0;
                    uint8_t triggerBefore = 1;
                    int ammoBefore = 0, ammoAfter = 0;
                    ReadLockState(weapon, lockBefore, triggerBefore);
                    ReadAmmo(weapon, ammoBefore);
                    stock(self, dt);
                    uint8_t ignored = 0;
                    ReadLockState(weapon, lockAfter, ignored);
                    ReadAmmo(weapon, ammoAfter);
                    if (lockBefore != 0 && triggerBefore == 0 && lockAfter == 0)
                    {
                        ++g_StockObservations;
                        char odf[9];
                        OdfText(packed, odf);
                        Diag(L"stock %hs w=%p released lock %08X: ammo %d -> %d", odf, weapon, lockBefore, ammoBefore,
                             ammoAfter);
                    }
                    return;
                }
                if (g_SeenWeapons.size() < kMaxSeenWeapons && g_SeenWeapons.insert(weapon).second)
                {
                    char odf[9];
                    OdfText(packed, odf);
                    Diag(L"%hs w=%p first opted-in tick (dt %.4f)", odf, weapon, dt);
                }
                if (!RunOptedIn(weapon, cls, keys, dt))
                {
                    Diag(L"w=%p opted-in tick faulted; salvo dropped", weapon);
                    g_Salvos.erase(weapon);
                }
            }

            template <size_t Index>
            void __fastcall SimulateHook(void* self, void* /*edx*/, float dt)
            {
                SimulateCommon(Index, self, dt);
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

            bool BindResolves()
            {
                // Literal names at each call: patch_registration_tests checks them.
                const char* const names[] = {
                    "ParameterDB::OpenScope", "WeaponPresentation::RawGet", "WeaponPresentation::PopScope",
                    "Sound::InitControl", "Sound::InitPrep", "PlayGlobalSound",
                    "WeaponPresentation::OrdnanceFactory",
                };
                const uintptr_t addr[] = {
                    HookEngine::ResolveNamedAddress("ParameterDB::OpenScope"),
                    HookEngine::ResolveNamedAddress("WeaponPresentation::RawGet"),
                    HookEngine::ResolveNamedAddress("WeaponPresentation::PopScope"),
                    HookEngine::ResolveNamedAddress("Sound::InitControl"),
                    HookEngine::ResolveNamedAddress("Sound::InitPrep"),
                    HookEngine::ResolveNamedAddress("PlayGlobalSound"),
                    HookEngine::ResolveNamedAddress("WeaponPresentation::OrdnanceFactory"),
                };
                static_assert(_countof(names) == _countof(addr), "one name per address");
                for (size_t i = 0; i < _countof(addr); ++i)
                    if (!addr[i])
                    {
                        Log(L"[LAUNCHER_SALVO] %hs did not resolve; not installed\n", names[i]);
                        return false;
                    }
                g_OpenScope = reinterpret_cast<FnOpenScope>(addr[0]);
                g_RawGet = reinterpret_cast<FnRawGet>(addr[1]);
                g_PopScope = reinterpret_cast<FnPopScope>(addr[2]);
                g_SoundInitControl = reinterpret_cast<FnSoundInit>(addr[3]);
                g_SoundInitPrep = reinterpret_cast<FnSoundInit>(addr[4]);
                g_SoundPlay = reinterpret_cast<FnSoundPlay>(addr[5]);
                g_Factory = reinterpret_cast<FnFactory>(addr[6]);
                return true;
            }
        }

        void InstallLauncherSalvoIfPossible()
        {
            if (g_Installed)
                return;
            if (EnvFlagEnabled("OPENSHIM_DISABLE_LAUNCHER_SALVO"))
            {
                Log(L"[LAUNCHER_SALVO] disabled by environment\n");
                return;
            }
            uint32_t simulateAddr = 0, aimGate = 0, matMul = 0, rotation = 0, random = 0, getObj = 0, setTarget = 0;
            const HookEngine::EngineRow rows[] = {
                { "LauncherVtable", &g_Vtables[0] },
                { "ImageLauncherVtable", &g_Vtables[1] },
                { "ThermalLauncherVtable", &g_Vtables[2] },
                { "LauncherSimulate", &simulateAddr },
                { "WeaponAimGate", &aimGate },
                { "PersonAimMatrixMul", &matMul },
                { "CannonSpreadRotation", &rotation },
                { "WeaponSpreadRandom", &random },
                { "GameObjectHandleLookup", &getObj },
                { "OrdnanceSetTarget", &setTarget },
            };
            if (!HookEngine::BindEngineRows("Launcher salvo", rows))
                return;
            const char* const typeNames[kVtableCount] = {
                ".?AVLauncher@@", ".?AVImageLauncher@@", ".?AVThermalLauncher@@",
            };
            for (size_t i = 0; i < kVtableCount; ++i)
            {
                if (!VtableTypeNameMatches(g_Vtables[i], typeNames[i]))
                {
                    Log(L"[LAUNCHER_SALVO] vtable 0x%08X is not %hs's; not installed\n", g_Vtables[i], typeNames[i]);
                    return;
                }
                const uintptr_t slot = g_Vtables[i] + kSimulateSlot * sizeof(void*);
                void* current = nullptr;
                __try
                {
                    current = *reinterpret_cast<void**>(slot);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    current = nullptr;
                }
                // Chain onto another OpenShim wrapper; anything else fails closed.
                if (current != reinterpret_cast<void*>(static_cast<uintptr_t>(simulateAddr)) && !InThisModule(current))
                {
                    Log(L"[LAUNCHER_SALVO] %hs Simulate slot 0x%08X holds 0x%08X, neither 0x%08X nor an OpenShim "
                        L"wrapper; not installed\n",
                        typeNames[i], static_cast<uint32_t>(slot),
                        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(current)), simulateAddr);
                    return;
                }
            }
            if (!BindResolves())
                return;
            g_AimGate = reinterpret_cast<FnAimGate>(static_cast<uintptr_t>(aimGate));
            g_MatMul = reinterpret_cast<FnMatMul>(static_cast<uintptr_t>(matMul));
            g_Rotation = reinterpret_cast<FnRotation>(static_cast<uintptr_t>(rotation));
            g_Random = reinterpret_cast<FnRandom>(static_cast<uintptr_t>(random));
            g_GetObj = reinterpret_cast<FnGetObj>(static_cast<uintptr_t>(getObj));
            g_SetTarget = reinterpret_cast<FnSetTarget>(static_cast<uintptr_t>(setTarget));

            void* const hooks[kVtableCount] = {
                reinterpret_cast<void*>(&SimulateHook<0>),
                reinterpret_cast<void*>(&SimulateHook<1>),
                reinterpret_cast<void*>(&SimulateHook<2>),
            };
            // Each slot stands alone: a slot that does not patch keeps stock.
            int patchedCount = 0;
            for (size_t i = 0; i < kVtableCount; ++i)
            {
                void* vtableHolder = &g_Vtables[i];
                const ComVtablePatch::Result patched = ComVtablePatch::PatchEntry(
                    vtableHolder, kSimulateSlot, hooks[i], g_SimulateNext[i], ComVtablePatch::OnForeignWrapper::Refuse);
                if (ComVtablePatch::Succeeded(patched) && g_SimulateNext[i])
                    ++patchedCount;
                else
                    Log(L"[LAUNCHER_SALVO] %hs Simulate slot not patched (%d)\n", typeNames[i],
                        static_cast<int>(patched));
            }
            if (patchedCount == 0)
                return;
            g_Installed = true;
            Log(L"[LAUNCHER_SALVO] installed (%d of 3 launcher vtables; ODFs with salvoCount > 1 or "
                L"shotVariance > 0 fire salvos with spread; single player only)\n",
                patchedCount);
        }
    }
}
