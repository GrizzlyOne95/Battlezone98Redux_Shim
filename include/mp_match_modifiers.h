#pragma once
// mp_match_modifiers.h -- host-set multiplayer scrap and damage multipliers
// (GitHub #1107). See src/patches/mp_match_modifiers.cpp and
// Docs/MP_MATCH_MODIFIERS.md. Stock values (scrap x2, damage x7/6) unless the
// host picks others AND every remote player confirms (OpenShim handshake) the
// same active values; latched per match.

namespace BZROpenShim { namespace MatchModifiers {

    // Code sites and lobby hooks. Fails closed: any row that does not verify
    // leaves every site stock and the buttons unbuilt.
    void InstallMatchModifiersIfPossible();

    // Lobby buttons (stock-screen observer). Retried from
    // RetryDeferredRuntimeHooks until the shared UI bindings resolve.
    void InstallMatchModifiersUiIfPossible();

    // Game thread, once per frame: announces this machine's values and runs
    // the per-match latch.
    void Tick();

    // Used by the four DamageAlloc entry adapters in hud_feedback.cpp.
    // WantsDamageEntry: the code sites are installed, so the adapters should
    // be. DamageEntryScale (game thread): factor for DAMAGE::value at the
    // outermost DamageAlloc call; 1.0f unless a custom value is latched.
    bool WantsDamageEntry();
    float DamageEntryScale();

    // Called by the shared lobby-data hooks (mp_any_nation.cpp).
    void OnLobbyScreenBuilt();
    void OnLobbyPublish(void* svc);
    void OnLobbyRead(void* svc, void* info);

}} // namespace BZROpenShim::MatchModifiers
