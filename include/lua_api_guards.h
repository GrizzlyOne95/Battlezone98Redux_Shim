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
        constexpr int kMaxAipNameLength = 19; // the 0x14-byte AIP entry, with its terminator
        constexpr uint32_t kSigPortal = 0x504F5254u; // 'PORT'
        constexpr uint32_t kSigTug = 0x54554700u;    // 'TUG\0'
        constexpr std::size_t kExplosionNameLength = 8;

        // Lua 5.1 type tags.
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
            LocalUser,  // a place (not a handle) needs a local player object to compare with
            MaxLength,  // string no longer than `limit`
        };

        // What the script gets when a check fails.
        enum class Result : uint8_t { Nothing, Nil, Zero, False, True };

        // Work around the stock call besides checking arguments.
        enum class Extra : uint8_t
        {
            None,
            PadName,    // argument 1 is read as exactly 8 bytes
            TimerStart, // the script now owns the cockpit timer
            TimerHide,  // the script gave it up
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
            // The name is copied into its list entry with no length limit.
            { "SetAIP", Result::Nothing, { { Check::MaxLength, 1, kMaxAipNameLength }, OPENSHIM_LUA_TEAM(2) }, Extra::None },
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
            // See CockpitTimerOwner.
            { "StartCockpitTimer", Result::Nothing, { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::TimerStart },
            { "StartCockpitTimerUp", Result::Nothing, { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::TimerStart },
            { "HideCockpitTimer", Result::Nothing, { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::TimerHide },
        };
#undef OPENSHIM_LUA_TEAM
#undef OPENSHIM_LUA_NO_CHECK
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
            case Check::LocalUser:
            {
                const int type = engine.type(L, c.arg);
                const bool place = type == kLuaNumber || type == kLuaString || type == kLuaUserdata;
                return !place || engine.hasLocalUser();
            }
            case Check::MaxLength:
            {
                const char* text = engine.toString(L, c.arg);
                return !text || std::strlen(text) <= c.limit;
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
        // the next script load.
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
            void OnScriptLoad() { script_ = false; }
            bool ClockMayWrite() const { return !script_; }

        private:
            bool script_ = false;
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
    }
}
