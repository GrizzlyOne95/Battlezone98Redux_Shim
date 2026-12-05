#pragma once
// mp_lobby_data.h -- shared multiplayer lobby-data hooks and helpers.
// Implemented in src/patches/mp_any_nation.cpp, which owned them first: the
// post-hooks on FUN_0073D020 (host republishes "gameSettings"), FUN_00743F40
// (PopulateLobbyFromData) and FUN_00796880 (lobby screen ctor). Any Nation and
// the match modifiers (mp_match_modifiers.cpp) each keep their own lobby-data
// key next to the positional "gameSettings" string, never inside it.
// Internal API.

namespace BZROpenShim { namespace LobbyData {

    // Binds the rows and installs the three detours once. False (and logged)
    // when any row or prologue does not verify; nothing is then hooked.
    bool EnsureHooks();
    bool HooksReady();

    // This machine owns the lobby of `svc` (net service).
    bool IsHost(void* svc);
    // The lobby id of `svc`'s own lobby when it is a game lobby (it carries
    // "gameSettings"; the lounge chat lobby does not). Null otherwise.
    void* OwnGameLobbyId(void* svc);
    // `info` (PopulateLobbyFromData's lobby) is the game lobby we are in; its
    // lobby id, or null.
    void* CurrentGameLobbyId(void* svc, void* info);

    // Engine lobby get/set through the net service vtable, under SEH. `key`
    // and `value` must be 15 characters or fewer (inline std::string).
    // `present` is false when the key is absent or empty.
    bool ReadKey(void* svc, void* lobbyId, const char* key, char* out, unsigned outLen, bool& present);
    bool WriteKey(void* svc, void* lobbyId, const char* key, const char* value);

    // The live staging screen (cUI_Multiplayer_Create singleton) and its net
    // service; null when no lobby screen is up.
    void* LiveScreen(void** svcOut);

    // Runs FUN_0073D020 through the detour: the stock republish, then every
    // OpenShim key.
    void Republish(void* svc);

}} // namespace BZROpenShim::LobbyData
