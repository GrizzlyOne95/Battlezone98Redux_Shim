// lua_api_guards.h -- engine-independent rules for the stock Lua argument
// guards (src/patches/lua_api_guards.cpp).
//
// Stock Redux hands many script arguments to native code unchecked. Each row
// below names one Lua function, the arguments that must hold before the stock
// binding may run. A call that breaks one raises a Lua error, as a wrong-type
// argument does in stock, so the script stops at the bad line instead of the
// game running on with corrupt state. A call whose arguments are fine always
// reaches the stock binding unchanged, and so does a call stock already
// rejects itself (wrong type, stale handle).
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

        // Work around the stock call besides checking arguments.
        enum class Extra : uint8_t
        {
            None,
            PadName,    // argument 1 is read as exactly 8 bytes
            CutSound,   // argument 1 is copied into a 16-byte field with no limit
            CutMessage, // argument 1 is printed into 1024 bytes, unterminated when full
            CutName,    // argument 2 is saved in a 32-byte field with no NUL room
            CutLabel,   // argument 2 is saved in a 40-byte field via unbounded strcpy
            TimerStart, // the script now owns the cockpit timer
            TimerCountdown, // owns it too, unless the countdown is 0 seconds (argument 1)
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
            { "AddScrap", { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "SetScrap", { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "GetScrap", { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "AddMaxScrap", { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "SetMaxScrap", { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "GetMaxScrap", { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "AddPilot", { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "SetPilot", { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "GetPilot", { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "AddMaxPilot", { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "SetMaxPilot", { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "GetMaxPilot", { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "GetPlayerHandle", { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "GetRecyclerHandle", { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "GetFactoryHandle", { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "GetArmoryHandle", { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "GetConstructorHandle", { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "GetTeamSlot", { { Check::Below, 1, kTeamSlotCount }, OPENSHIM_LUA_TEAM(2) }, Extra::None },
            { "Ally", { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_TEAM(2) }, Extra::None },
            { "UnAlly", { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_TEAM(2) }, Extra::None },
            // Per-team AI state arrays, indexed the same way; the setters write.
            { "SetAIControl", { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "GetAIControl", { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "GetAIP", { OPENSHIM_LUA_TEAM(1), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "SetAIP", { OPENSHIM_LUA_TEAM(2), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            // Looks the team up in the same table. BuildObject does not need this: the
            // object constructor masks its team to 0-15.
            { "SetTeamNum", { OPENSHIM_LUA_TEAM(2), OPENSHIM_LUA_NO_CHECK }, Extra::None },
            // Tests bit (slot & 31), so slot 32 passes as slot 0 and reads far past the list.
            { "GetWeaponClass", { { Check::Below, 2, kWeaponSlotCount }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            // These read or write class-specific fields of whatever object they get.
            { "GetCargo", { { Check::ClassSig, 1, kSigTug }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "ActivatePortal", { { Check::ClassSig, 1, kSigPortal }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "DeactivatePortal", { { Check::ClassSig, 1, kSigPortal }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "IsPortalActive", { { Check::ClassSig, 1, kSigPortal }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "isPortalActive", { { Check::ClassSig, 1, kSigPortal }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            // A null string reaches a string compare.
            { "IsIn", { { Check::String, 2, 0 }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "IsAtEndOfPath", { { Check::String, 2, 0 }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "IsInsideArea", { { Check::String, 1, 0 }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "GetWindingNumber", { { Check::String, 1, 0 }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "CameraPathPath", { { Check::String, 1, 0 }, { Check::String, 4, 0 } }, Extra::None },
            { "SetName", { { Check::String, 2, 0 }, OPENSHIM_LUA_NO_CHECK }, Extra::CutName },
            { "SetObjectiveName", { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::CutName },
            { "SetLabel", { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::CutLabel },
            { "Send", { { Check::String, 2, 0 }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            // Unlike CameraPathDir and CameraPathPath, stock follows a missing path.
            { "CameraPath", { { Check::PathExists, 1, 0 }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            // Given a place, stock compares teams with the local player object.
            { "GetNearestEnemy", { { Check::LocalUser, 1, 0 }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            { "GetNearestFriend", { { Check::LocalUser, 1, 0 }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            // Reads 8 name bytes, so a shorter name carries what follows it.
            { "MakeExplosion", { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::PadName },
            // Writes past the 24-byte AI of a powerup.
            { "SetIndependence", { { Check::NotPowerup, 1, 0 }, OPENSHIM_LUA_NO_CHECK }, Extra::None },
            // Read-only. IsValid, IsAlive and IsCraft stay stock: scripts use them in
            // DeleteObject to tell a killed object from a removed one.
            { "GetOdf", { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::ReadDeleted },
            { "GetBase", { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::ReadDeleted },
            { "GetLabel", { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::ReadDeleted },
            { "GetClassLabel", { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::ReadDeleted },
            { "GetClassSig", { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::ReadDeleted },
            { "GetNation", { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::ReadDeleted },
            { "GetPilotClass", { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::ReadDeleted },
            { "GetTeamNum", { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::ReadDeleted },
            { "GetPosition", { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::ReadDeleted },
            { "GetTransform", { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::ReadDeleted },
            { "GetVelocity", { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::ReadDeleted },
            { "GetWhoShotMe", { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::ReadDeleted },
            // A cut name finds no file, and the game goes on as for any missing sound:
            // AudioMessage still returns a message that a script can wait for.
            { "StartSound", { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::CutSound },
            { "StopSound", { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::CutSound },
            { "AudioMessage", { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::CutSound },
            { "DisplayMessage", { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::CutMessage },
            // See CockpitTimerOwner.
            { "StartCockpitTimer", { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::TimerCountdown },
            { "StartCockpitTimerUp", { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::TimerStart },
            { "HideCockpitTimer", { OPENSHIM_LUA_NO_CHECK, OPENSHIM_LUA_NO_CHECK }, Extra::TimerHide },
        };
#undef OPENSHIM_LUA_TEAM
#undef OPENSHIM_LUA_NO_CHECK
        // Longest string argument in bytes, or 0 for no limit.
        constexpr std::size_t MaxTextLength(Extra extra)
        {
            return extra == Extra::CutSound   ? 15
                 : extra == Extra::CutName    ? 31
                 : extra == Extra::CutLabel   ? 39
                 : extra == Extra::CutMessage ? 1023
                                              : 0;
        }

        // 1-based Lua argument index for the text trimmed by MaxTextLength.
        constexpr int TextArgIndex(Extra extra)
        {
            return (extra == Extra::CutName || extra == Extra::CutLabel) ? 2 : 1;
        }

        // Largest byte prefix <= maxBytes of text[0..length) that does not split
        // a multi-byte UTF-8 sequence. Invalid/non-UTF-8 bytes keep maxBytes so
        // legacy single-byte strings are not emptied.
        inline std::size_t Utf8FitLength(const char* text, std::size_t length, std::size_t maxBytes)
        {
            if (!text || length == 0 || maxBytes == 0)
                return 0;
            if (length <= maxBytes)
                return length;
            std::size_t cut = maxBytes;
            std::size_t back = 0;
            while (cut > 0 && back < 3 && (static_cast<uint8_t>(text[cut - 1]) & 0xC0u) == 0x80u)
            {
                --cut;
                ++back;
            }
            if (cut == 0)
                return maxBytes;
            const uint8_t lead = static_cast<uint8_t>(text[cut - 1]);
            std::size_t seqLen = 1;
            if ((lead & 0x80u) == 0x00u)
                seqLen = 1;
            else if ((lead & 0xE0u) == 0xC0u)
                seqLen = 2;
            else if ((lead & 0xF0u) == 0xE0u)
                seqLen = 3;
            else if ((lead & 0xF8u) == 0xF0u)
                seqLen = 4;
            else
                return maxBytes;
            const std::size_t start = cut - 1;
            if (start + seqLen <= maxBytes)
                return maxBytes;
            return start;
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

        // The first failed check, or null when stock may run.
        inline const ArgCheck* FirstFailedCheck(const GuardRow& row, void* L, const Engine& engine)
        {
            for (const ArgCheck& c : row.checks)
                if (!Passes(c, L, engine))
                    return &c;
            return nullptr;
        }

        // The argument number of the first failed check, or 0 when stock may run.
        inline int FirstBadArgument(const GuardRow& row, void* L, const Engine& engine)
        {
            const ArgCheck* c = FirstFailedCheck(row, L, engine);
            return c ? c->arg : 0;
        }

        // No local player object is a game state, not a script bug: the script
        // gets nil, which is "nothing found". Every other failed check raises.
        constexpr bool RaisesError(Check check) { return check != Check::LocalUser; }

        // The parenthesised part of "bad argument #N to 'Name' (...)".
        constexpr const char* RejectReason(const ArgCheck& c)
        {
            return c.check == Check::Below    ? (c.limit == kTeamCount       ? "team number must be 0-15"
                                                 : c.limit == kTeamSlotCount   ? "team slot must be 0-90"
                                                 : c.limit == kWeaponSlotCount ? "weapon slot must be 0-4"
                                                                               : "number out of range")
                 : c.check == Check::String     ? "string expected"
                 : c.check == Check::PathExists ? "no path of that name"
                 : c.check == Check::ClassSig   ? (c.limit == kSigTug ? "object is not a tug" : "object is not a portal")
                 : c.check == Check::NotPowerup ? "object is a powerup"
                                                : "not usable";
        }

        // The stock multiplayer missions use the cockpit timer as a match clock:
        // once a second, while it is shown, they restart it at the game time.
        // That also replaced a timer the mission script had started or stopped.
        // The clock write is skipped from a script's start until its hide or
        // the next mission, whether or not that one has a script.
        // A 0-second countdown is not a timer of the script's own: BZP's mission
        // scripts call StartCockpitTimer(0) at start only to show the timer and
        // leave the match clock to run it, so that call leaves ownership as it is.
        class CockpitTimerOwner
        {
        public:
            // seconds: argument 1 of the call; read only for TimerCountdown.
            void Apply(Extra extra, int seconds = 0)
            {
                if (extra == Extra::TimerStart || (extra == Extra::TimerCountdown && seconds > 0))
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
        // matrix (7, subtype 0), so every later value shifts by one. A patched
        // sender raises a Lua error instead; a patched receiver reads such a
        // value from a stock sender as `false`.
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
