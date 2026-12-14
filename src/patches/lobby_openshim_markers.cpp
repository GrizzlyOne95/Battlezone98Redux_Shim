// lobby_openshim_markers.cpp -- marks OpenShim players in the pre-game
// lobby's Player Status list ([Network] LobbyOpenShimMarkers, default off).
//
// The waiting room has no Net:: session, so the in-game version handshake
// cannot run there. Instead each OpenShim player publishes its build hash as
// BZRNet player metadata through the lobby's own setters, and the host also
// as lobby data (for a later browser tag). Stock clients copy unknown keys
// into their metadata maps and never read them. See
// include/lobby_openshim_marker.h for the value format.
//
// Engine side (GOG exe, static analysis; pinned by the BzrNetLobby* rows in
// scripts/patches.json, each the address the live vtable slot must hold):
//
//   vtable +0x1C SetPlayerData(lobbyId*, key*, value*)          ret 0xC
//   vtable +0x20 SetLobbyData(lobbyId*, key*, value*)           ret 0xC
//   vtable +0x28 GetPlayerData(lobbyId*, userId*, key*) -> str* ret 0xC
//   vtable +0x2C GetLobbyData(lobbyId*, key*) -> str*           ret 8
//   GetMyID copies the local user id from a global; that global is the
//   local UserId*. lobby + 0x28 is the current lobby id, cUser + 0x08 a
//   member's user id.
//
// Live behaviour is UNVERIFIED: whether Rebellion's server relays an unknown
// player/lobby key is what the two-client test is for, hence default off.

#include "lobby_openshim_markers.h"

#include "lobby_openshim_marker.h"
#include "os_version_handshake_policy.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "patcher.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <cstring>

namespace BZROpenShim
{
    namespace
    {
        constexpr size_t kLobbyIdOffset = 0x28;
        constexpr size_t kUserIdOffset = 0x08;
        constexpr size_t kSetPlayerDataSlot = 0x1C / 4;
        constexpr size_t kSetLobbyDataSlot = 0x20 / 4;
        constexpr size_t kGetPlayerDataSlot = 0x28 / 4;
        constexpr size_t kGetLobbyDataSlot = 0x2C / 4;

        using FnIsOwner = bool(__thiscall*)(void* lobby);
        using FnSetData = void(__thiscall*)(void* lobby, const void* lobbyId, const void* key, const void* value);
        using FnGetPlayerData = const void*(__thiscall*)(void* lobby, const void* lobbyId, const void* userId,
                                                         const void* key);
        using FnGetLobbyData = const void*(__thiscall*)(void* lobby, const void* lobbyId, const void* key);

        struct Bindings
        {
            uint32_t lobbyGlobal = 0;  // &[live lobby], from GetBzrNetLobby's operand
            uint32_t lobbyVtable = 0;
            uint32_t localUserId = 0;  // from GetMyID's push operand
            FnIsOwner isOwner = nullptr;
            uint32_t setPlayerData = 0;
            uint32_t setLobbyData = 0;
            uint32_t getPlayerData = 0;
            uint32_t getLobbyData = 0;
        };

        // MSVC 2013 std::string as the engine lays it out: 16-byte SSO
        // buffer, size at +0x10, capacity at +0x14. Our keys and values fit
        // the buffer, so the engine never frees or reallocates them.
        struct EngineShortString
        {
            char text[16];
            uint32_t size;
            uint32_t capacity;
        };
        static_assert(sizeof(EngineShortString) == 24, "engine std::string is 24 bytes");

        EngineShortString MakeShortString(const char* text)
        {
            EngineShortString s = {};
            const size_t n = std::strlen(text);
            const size_t used = n < 15 ? n : 15;
            std::memcpy(s.text, text, used);
            s.size = static_cast<uint32_t>(used);
            s.capacity = 15;
            return s;
        }

        bool g_Enabled = false;
        bool g_ConfigRead = false;
        uint32_t g_LocalHash = 0;
        char g_LocalValue[LobbyMarker::kValueChars + 1] = {};
        bool g_PlayerSent = false;
        uint64_t g_PlayerSentMs = 0;
        bool g_LobbySent = false;
        uint64_t g_LobbySentMs = 0;

        bool Enabled()
        {
            if (!g_ConfigRead)
            {
                g_ConfigRead = true;
                bool on = false;
                g_Enabled = TryGetUserConfigBool("Network", "LobbyOpenShimMarkers", on) && on;
                if (g_Enabled)
                {
                    g_LocalHash = OsVersionHandshake::HashVersionString(GetOpenShimBuildVersionTag());
                    LobbyMarker::FormatValue(g_LocalHash, g_LocalValue, sizeof(g_LocalValue));
                    Log(L"[LOBBY] OpenShim markers on (value %hs)\n", g_LocalValue);
                }
            }
            return g_Enabled;
        }

        // Binds once; a failure is retried on the next row (the rows can read
        // as Mismatch while SteamStub is still unpacking).
        bool Bind(Bindings& out)
        {
            static Bindings bound;
            static bool ok = false;
            if (ok)
            {
                out = bound;
                return true;
            }
            uint32_t getLobby = 0, vtable = 0, isOwner = 0, getMyId = 0;
            uint32_t setPlayer = 0, setLobby = 0, getPlayer = 0, getLobbyData = 0;
            const HookEngine::EngineRow rows[] = {
                { "BzrNetGetLobby", &getLobby },
                { "BzrNetLobbyVtable", &vtable },
                { "NetGameLobbyIsOwner", &isOwner },
                { "BzrNetLobbyGetMyId", &getMyId },
                { "BzrNetLobbySetPlayerData", &setPlayer },
                { "BzrNetLobbySetLobbyData", &setLobby },
                { "BzrNetLobbyGetPlayerData", &getPlayer },
                { "BzrNetLobbyGetLobbyData", &getLobbyData },
            };
            if (!HookEngine::BindEngineRows("Lobby OpenShim markers", rows))
                return false;
            bound.lobbyGlobal = *reinterpret_cast<const uint32_t*>(static_cast<uintptr_t>(getLobby) + 4);
            bound.lobbyVtable = vtable;
            bound.localUserId = *reinterpret_cast<const uint32_t*>(static_cast<uintptr_t>(getMyId) + 8);
            bound.isOwner = reinterpret_cast<FnIsOwner>(static_cast<uintptr_t>(isOwner));
            bound.setPlayerData = setPlayer;
            bound.setLobbyData = setLobby;
            bound.getPlayerData = getPlayer;
            bound.getLobbyData = getLobbyData;
            ok = true;
            out = bound;
            return true;
        }

        // ---- guarded engine access (no unwindable objects: C2712) ----------

        // The live lobby when it is BZRNet and every slot we call holds the
        // pinned address; null otherwise.
        void* LiveLobby(const Bindings& b)
        {
            __try
            {
                void* const lobby = *reinterpret_cast<void* const*>(static_cast<uintptr_t>(b.lobbyGlobal));
                if (!lobby)
                    return nullptr;
                const uint32_t* const vptr = *reinterpret_cast<const uint32_t* const*>(lobby);
                if (reinterpret_cast<uintptr_t>(vptr) != b.lobbyVtable ||
                    vptr[kSetPlayerDataSlot] != b.setPlayerData ||
                    vptr[kSetLobbyDataSlot] != b.setLobbyData ||
                    vptr[kGetPlayerDataSlot] != b.getPlayerData ||
                    vptr[kGetLobbyDataSlot] != b.getLobbyData)
                    return nullptr;
                return lobby;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
            return nullptr;
        }

        // Copies an engine std::string; false when unreadable.
        bool CopyEngineString(const void* str, char* out, size_t capacity, size_t& length)
        {
            length = 0;
            out[0] = '\0';
            if (!str)
                return false;
            __try
            {
                const auto base = reinterpret_cast<uintptr_t>(str);
                const uint32_t size = *reinterpret_cast<const uint32_t*>(base + 0x10);
                const uint32_t reserved = *reinterpret_cast<const uint32_t*>(base + 0x14);
                const char* text = reserved >= 16 ? *reinterpret_cast<const char* const*>(base)
                                                  : reinterpret_cast<const char*>(base);
                const size_t n = size < capacity - 1 ? size : capacity - 1;
                std::memcpy(out, text, n);
                out[n] = '\0';
                length = size;  // the full length: a longer value is not ours
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
            return false;
        }

        const void* CallGetPlayerData(const Bindings& b, void* lobby, const void* userId, const void* key)
        {
            __try
            {
                const void* lobbyId = static_cast<const char*>(lobby) + kLobbyIdOffset;
                return reinterpret_cast<FnGetPlayerData>(static_cast<uintptr_t>(b.getPlayerData))(
                    lobby, lobbyId, userId, key);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
            return nullptr;
        }

        const void* CallGetLobbyData(const Bindings& b, void* lobby, const void* key)
        {
            __try
            {
                const void* lobbyId = static_cast<const char*>(lobby) + kLobbyIdOffset;
                return reinterpret_cast<FnGetLobbyData>(static_cast<uintptr_t>(b.getLobbyData))(
                    lobby, lobbyId, key);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
            return nullptr;
        }

        bool CallSetData(uint32_t fn, void* lobby, const void* key, const void* value)
        {
            __try
            {
                const void* lobbyId = static_cast<const char*>(lobby) + kLobbyIdOffset;
                reinterpret_cast<FnSetData>(static_cast<uintptr_t>(fn))(lobby, lobbyId, key, value);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
            return false;
        }

        bool CallIsOwner(const Bindings& b, void* lobby)
        {
            __try
            {
                return b.isOwner(lobby);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
            return false;
        }

        // ---- publishing ----------------------------------------------------

        bool ValueIsCurrent(const void* str)
        {
            char text[32];
            size_t length = 0;
            return CopyEngineString(str, text, sizeof(text), length) &&
                   LobbyMarker::IsCurrent(text, length, g_LocalHash);
        }

        void PublishIfDue(const Bindings& b, void* lobby, const EngineShortString& key)
        {
            const uint64_t now = GetTickCount64();
            const EngineShortString value = MakeShortString(g_LocalValue);

            const void* mine = CallGetPlayerData(b, lobby, reinterpret_cast<const void*>(
                static_cast<uintptr_t>(b.localUserId)), &key);
            if (LobbyMarker::ShouldPublish(ValueIsCurrent(mine), g_PlayerSent, now, g_PlayerSentMs))
            {
                const bool sent = CallSetData(b.setPlayerData, lobby, &key, &value);
                if (!g_PlayerSent)
                    Log(L"[LOBBY] OpenShim marker: player data %hs\n", sent ? "sent" : "faulted");
                g_PlayerSent = true;
                g_PlayerSentMs = now;
            }

            if (!CallIsOwner(b, lobby))
                return;
            const void* room = CallGetLobbyData(b, lobby, &key);
            if (LobbyMarker::ShouldPublish(ValueIsCurrent(room), g_LobbySent, now, g_LobbySentMs))
            {
                const bool sent = CallSetData(b.setLobbyData, lobby, &key, &value);
                if (!g_LobbySent)
                    Log(L"[LOBBY] OpenShim marker: lobby data %hs\n", sent ? "sent" : "faulted");
                g_LobbySent = true;
                g_LobbySentMs = now;
            }
        }
    }

    bool LobbyOpenShimMarkersEnabled()
    {
        return Enabled();
    }

    char LobbyOpenShimRowMark(const void* user)
    {
        if (!user || !Enabled())
            return ' ';
        Bindings b;
        if (!Bind(b))
            return ' ';
        void* const lobby = LiveLobby(b);
        if (!lobby)
            return ' ';

        const EngineShortString key = MakeShortString(LobbyMarker::kKey);
        PublishIfDue(b, lobby, key);

        const void* userId = static_cast<const char*>(user) + kUserIdOffset;
        char text[32];
        size_t length = 0;
        if (!CopyEngineString(CallGetPlayerData(b, lobby, userId, &key), text, sizeof(text), length))
            return ' ';
        return LobbyMarker::MarkFor(LobbyMarker::StatusOf(text, length, g_LocalHash));
    }
}
