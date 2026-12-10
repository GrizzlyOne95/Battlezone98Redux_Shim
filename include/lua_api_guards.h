// lua_api_guards.h -- engine-independent rules for the stock Lua argument
// guards (src/patches/lua_api_guards.cpp).
//
// Stock Redux hands many script arguments to native code unchecked. Each row
// below names one Lua function, the arguments that must hold before the stock
// binding may run, and what the script gets back when they do not. A call whose
// arguments are fine always reaches the stock binding unchanged, and so does a
// call stock already rejects itself (wrong type, stale handle).
//
// Free of Windows and engine dependencies so tests/lua_api_guards_tests.cpp can
// drive it with fakes.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace BZROpenShim
{
    namespace LuaApiGuards
    {
        constexpr int kTeamCount = 16;      // Team* table, filled by the engine's 16-pass loop
        constexpr int kTeamSlotCount = 91;  // Team::slots, cleared by the same constructor loop
        constexpr int kWeaponSlotCount = 5;
        constexpr uint32_t kSigPortal = 0x504F5254u; // 'PORT'
        constexpr uint32_t kSigTug = 0x54554700u;    // 'TUG\0'
        constexpr std::size_t kExplosionNameLength = 8;

        // Lua 5.1 type tags.
        constexpr int kLuaNil = 0;
        constexpr int kLuaLightUserdata = 2; // an object handle
        constexpr int kLuaNumber = 3;
        constexpr int kLuaString = 4;
        constexpr int kLuaUserdata = 7;

        enum class Check : uint8_t
        {
            None,
            Below,      // 0 <= integer < limit
            String,     // convertible to a string (stock dereferences null otherwise)
            PathExists, // names an existing path
            ClassSig,   // a live object of class signature `limit`
            NotPowerup, // a live object of any kind but a powerup
            LocalUser,  // a place (not a handle) needs a local player object to compare with
        };

        // What the script gets when a check fails.
        enum class Result : uint8_t { Nothing, Nil, Zero, False, True };

        // Work around the stock call besides checking arguments.
        enum class Extra : uint8_t
        {
            None,
            PadName,    // argument 1 is read as exactly 8 bytes
            CutSound,   // argument 1 is copied into a 16-byte field with no limit
            CutMessage, // argument 1 is printed into 1024 bytes, unterminated when full
            TimerStart, // the script now owns the cockpit timer
            TimerHide,  // the script gave it up
            ReadDeleted, // works on the object a DeleteObject callback is about
        };

        struct ArgCheck
        {
            Check check;
            int arg;
            uint32_t limit;
        };

        struct GuardRow
        {
            const char* name;
            Result onReject;
            ArgCheck checks[2];
            Extra extra;
        };

        struct Engine
        {
            int (*type)(void* L, int index);
            int (*toInteger)(void* L, int index);
            const char* (*toString)(void* L, int index);
            bool (*pathExists)(const char* name);
            uint32_t (*classSig)(void* L, int index); // 0 when the handle names no live object
            bool (*hasLocalUser)();
            bool (*isPowerup)(void* L, int index);
        };

#define OPENSHIM_LUA_TEAM(arg) { Check::Below, arg, kTeamCount }
#define OPENSHIM_LUA_NO_CHECK { Check::None, 0, 0 }
        constexpr GuardRow kGuards[] = {
            // Team::Get indexes a 16-entry pointer table with no bounds check.
            { "AddScrap", Result::Zero, { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "SetScrap", Result::Zero, { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "GetScrap", Result::Zero, { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "AddMaxScrap", Result::Zero, { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "SetMaxScrap", Result::Zero, { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "GetMaxScrap", Result::Zero, { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "AddPilot", Result::Zero, { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "SetPilot", Result::Zero, { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "GetPilot", Result::Zero, { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "AddMaxPilot", Result::Zero, { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "SetMaxPilot", Result::Zero, { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "GetMaxPilot", Result::Zero, { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "GetPlayerHandle", Result::Nil, { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "GetRecyclerHandle", Result::Nil, { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "GetFactoryHandle", Result::Nil, { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "GetArmoryHandle", Result::Nil, { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "GetConstructorHandle", Result::Nil, { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "GetTeamSlot", Result::Nil, { { Check::Below, 1, kTeamSlotCount }, OPENSHIM_LUA_TEAM(2) }, Extra::None },
            { "Ally", Result::Nothing, { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_TEAM(2) }, Extra::None },
            { "UnAlly", Result::Nothing, { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_TEAM(2) }, Extra::None },
            // Per-team AI state arrays, indexed the same way; the setters write.
            { "SetAIControl", Result::Nothing, { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "GetAIControl", Result::False, { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "GetAIP", Result::Nothing, { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "SetAIP", Result::Nothing, { OPENSHIM_LUA_TEAM(2), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            // Looks the team up in the same table. BuildObject does not need this: the
            // object constructor masks its team to 0-15.
            { "SetTeamNum", Result::Nothing, { OPENSHIM_LUA_TEAM(2), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            // Tests bit (slot & 31), so slot 32 passes as slot 0 and reads far past the list.
            { "GetWeaponClass", Result::Nothing, { { Check::Below, 2, kWeaponSlotCount }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            // These read or write class-specific fields of whatever object they get.
            { "GetCargo", Result::Nil, { { Check::ClassSig, 1, kSigTug }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "ActivatePortal", Result::Nothing, { { Check::ClassSig, 1, kSigPortal }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "DeactivatePortal", Result::Nothing, { { Check::ClassSig, 1, kSigPortal }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "IsPortalActive", Result::False, { { Check::ClassSig, 1, kSigPortal }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "isPortalActive", Result::False, { { Check::ClassSig, 1, kSigPortal }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            // A null string reaches a string compare. The results are what stock
            // answers for a path that does not exist.
            { "IsIn", Result::False, { { Check::String, 2, 0 }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "IsAtEndOfPath", Result::False, { { Check::String, 2, 0 }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "IsInsideArea", Result::False, { { Check::String, 1, 0 }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "GetWindingNumber", Result::Zero, { { Check::String, 1, 0 }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "CameraPathPath", Result::True, { { Check::String, 1, 0 }, { Check::String, 4, 0 } }, Extra::None },
            { "SetName", Result::Nothing, { { Check::String, 2, 0 }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "Send", Result::False, { { Check::String, 2, 0 }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            // Unlike CameraPathDir and CameraPathPath, stock follows a missing path.
            { "CameraPath", Result::True, { { Check::PathExists, 1, 0 }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            // Given a place, stock compares teams with the local player object.
            { "GetNearestEnemy", Result::Nil, { { Check::LocalUser, 1, 0 }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "GetNearestFriend", Result::Nil, { { Check::LocalUser, 1, 0 }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            // Reads 8 name bytes, so a shorter name carries what follows it.
            { "MakeExplosion", Result::Nothing, { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::PadName },
            // Writes past the 24-byte AI of a powerup.
            { "SetIndependence", Result::Nothing, { { Check::NotPowerup, 1, 0 }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            // Read-only. IsValid, IsAlive and IsCraft stay stock: scripts use them in
            // DeleteObject to tell a killed object from a removed one.
            { "GetOdf", Result::Nothing, { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::ReadDeleted },
            { "GetBase", Result::Nothing, { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::ReadDeleted },
            { "GetLabel", Result::Nothing, { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::ReadDeleted },
            { "GetClassLabel", Result::Nothing, { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::ReadDeleted },
            { "GetClassSig", Result::Nothing, { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::ReadDeleted },
            { "GetNation", Result::Nothing, { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::ReadDeleted },
            { "GetPilotClass", Result::Nothing, { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::ReadDeleted },
            { "GetTeamNum", Result::Nothing, { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::ReadDeleted },
            { "GetPosition", Result::Nothing, { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::ReadDeleted },
            { "GetTransform", Result::Nothing, { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::ReadDeleted },
            { "GetVelocity", Result::Nothing, { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::ReadDeleted },
            { "GetWhoShotMe", Result::Nothing, { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::ReadDeleted },
            // A cut name finds no file, and the game goes on as for any missing sound:
            // AudioMessage still returns a message that a script can wait for.
            { "StartSound", Result::Nothing, { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::CutSound },
            { "StopSound", Result::Nothing, { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::CutSound },
            { "AudioMessage", Result::Nothing, { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::CutSound },
            { "DisplayMessage", Result::Nothing, { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::CutMessage },
            // See CockpitTimerOwner.
            { "StartCockpitTimer", Result::Nothing, { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::TimerStart },
            { "StartCockpitTimerUp", Result::Nothing, { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::TimerStart },
            { "HideCockpitTimer", Result::Nothing, { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::TimerHide },
        };
#undef OPENSHIM_LUA_TEAM
#undef OPENSHIM_LUA_NO_CHECK
        // Longest first argument, or 0 for no limit.
        constexpr std::size_t MaxTextLength(Extra extra)
        {
            return extra == Extra::CutSound ? 15 : extra == Extra::CutMessage ? 1023 : 0;
        }

        constexpr std::size_t kGuardCount = sizeof(kGuards) / sizeof(kGuards[0]);

        inline bool Passes(const ArgCheck& c, void* L, const Engine& engine)
        {
            switch (c.check)
            {
            case Check::None:
                return true;
            case Check::Below:
            {
                // A missing or non-numeric argument reads 0: stock's own default or error.
                const int value = engine.toInteger(L, c.arg);
                return value >= 0 && static_cast<uint32_t>(value) < c.limit;
            }
            case Check::String:
                return engine.toString(L, c.arg) != nullptr;
            case Check::PathExists:
            {
                const char* name = engine.toString(L, c.arg);
                return !name || engine.pathExists(name);
            }
            case Check::ClassSig:
            {
                const uint32_t sig = engine.classSig(L, c.arg);
                return sig == 0 || sig == c.limit;
            }
            case Check::NotPowerup:
                return !engine.isPowerup(L, c.arg);
            case Check::LocalUser:
            {
                const int type = engine.type(L, c.arg);
                const bool place = type == kLuaNumber || type == kLuaString || type == kLuaUserdata;
                return !place || engine.hasLocalUser();
            }
            }
            return true;
        }

        // The argument number of the first failed check, or 0 when stock may run.
        inline int FirstBadArgument(const GuardRow& row, void* L, const Engine& engine)
        {
            for (const ArgCheck& c : row.checks)
                if (!Passes(c, L, engine))
                    return c.arg;
            return 0;
        }

        // The stock multiplayer missions use the cockpit timer as a match clock:
        // once a second, while it is shown, they restart it at the game time.
        // That also replaced a timer the mission script had started or stopped.
        // The clock write is skipped from a script's start until its hide or
        // the next mission, whether or not that one has a script.
        class CockpitTimerOwner
        {
        public:
            void Apply(Extra extra)
            {
                if (extra == Extra::TimerStart)
                    script_ = true;
                else if (extra == Extra::TimerHide)
                    script_ = false;
            }
            void OnMissionStart() { script_ = false; }
            bool ClockMayWrite() const { return !script_; }

        private:
            bool script_ = false;
        };

        // An AIP list entry is 16 name bytes followed by the plan pointer, and
        // stock copies the name with strcpy: longer names ran into the pointer
        // and the next entry. This stands in for that inline copy and keeps 15
        // characters. The plan itself is still loaded by its full name.
        constexpr uint8_t kAipNameCopy[40] = {
            0x8B, 0x45, 0xE8,       //       mov eax, [ebp-18h]  ; source
            0x8B, 0x55, 0xEC,       //       mov edx, [ebp-14h]  ; entry name
            0xB1, 0x0F,             //       mov cl, 15
            0x8A, 0x28,             // next: mov ch, [eax]
            0x88, 0x2A,             //       mov [edx], ch
            0x40,                   //       inc eax
            0x42,                   //       inc edx
            0x84, 0xED,             //       test ch, ch
            0x74, 0x07,             //       je done
            0xFE, 0xC9,             //       dec cl
            0x75, 0xF2,             //       jne next
            0xC6, 0x02, 0x00,       //       mov byte ptr [edx], 0
            0x90, 0x90, 0x90, 0x90, 0x90, // done:
            0x90, 0x90, 0x90, 0x90, 0x90,
            0x90, 0x90, 0x90, 0x90, 0x90,
        };

        // Lua Send writes `type << 5` for every value, but the receiver pushes
        // nothing for a function (6) or a userdata that is neither vector nor
        // matrix (7, subtype 0), so every later value shifts by one. `false`
        // has no payload, is legal as a table key, and every stock receiver
        // reads it.
        constexpr uint8_t kPackedFalse = 1u << 5;
        inline bool IsUnreadablePackedValue(uint8_t tag, std::size_t bytesWritten)
        {
            return bytesWritten == 1 && (tag == (6u << 5) || tag == (7u << 5));
        }

        // The receiver reads a Send message with no end check inside a value, so
        // a wrong length (a stock sender wraps 256+) runs it past the buffer.
        // This walks the message first, consuming exactly what the receiver does.
        constexpr int kMaxMessageDepth = 100;          // the receiver recurses per nested table
        constexpr std::size_t kMaxMessageValues = 4096; // Send's buffer holds under 1152; Lua's stack limit is 8000

        // maxExtension: 255, or 127 where the receiver reads that byte as signed.
        inline bool SkipPackedValue(const uint8_t*& p, const uint8_t* end, int maxExtension, int depth, bool isKey)
        {
            if (p >= end || depth > kMaxMessageDepth)
                return false;
            const int type = *p >> 5;
            std::size_t low = *p & 0x1F;
            ++p;
            std::size_t payload = 0;
            switch (type)
            {
            case 2: payload = low ? 4 : 0; break;                                   // handle
            case 3: payload = low == 1 || low == 2 || low == 4 || low == 8 ? low : 0; break; // number
            case 7: payload = low == 1 ? 12 : low == 2 ? 14 : 0; break;             // vector, matrix
            case 4: // string
            case 5: // table
                if (low == 31)
                {
                    if (p >= end || *p > maxExtension)
                        return false;
                    low = *p++;
                }
                if (type == 4)
                {
                    payload = low;
                    break;
                }
                for (; low != 0; --low)
                {
                    if (!SkipPackedValue(p, end, maxExtension, depth + 1, true) ||
                        !SkipPackedValue(p, end, maxExtension, depth + 1, false))
                        return false;
                }
                return true;
            default: break; // nil, boolean, function: the tag only
            }
            if (static_cast<std::size_t>(end - p) < payload)
                return false;
            if (isKey && type == 3 && low == 8)
            {
                // Lua raises an error for a NaN key, outside any protected call.
                uint64_t bits = 0;
                std::memcpy(&bits, p, sizeof(bits));
                if ((bits & 0x7FFFFFFFFFFFFFFFull) > 0x7FF0000000000000ull)
                    return false;
            }
            p += payload;
            return true;
        }

        // The message starts with '#' and the type character.
        inline bool IsWellFormedMessage(const uint8_t* message, std::size_t length, int maxExtension)
        {
            if (!message || length < 2)
                return false;
            const uint8_t* p = message + 2;
            const uint8_t* end = message + length;
            for (std::size_t values = 0; p < end; ++values)
            {
                if (values == kMaxMessageValues || !SkipPackedValue(p, end, maxExtension, 0, false))
                    return false;
            }
            return true;
        }
    }
}
