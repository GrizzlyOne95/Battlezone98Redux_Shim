#pragma once

#include <string>

namespace BZROpenShim
{
    // Why the lobby server refused this game's login, when it said: community
    // servers add "reason" to OnAuthorization success:false (the stock client
    // just reconnects every 5 s without telling the player). Cleared by the
    // next successful login. Display-only; thread-safe.
    bool GetBzrNetAuthRefusalReason(std::string& reason);

    // Installs observational BZRNet protocol instrumentation after the existing
    // network optimizer has installed its Winsock hooks. The instrumentation
    // chains through any existing IAT target and does not replace server logic.
    void InitializeBzrNetInstrumentation();
    void ShutdownBzrNetInstrumentation();
}
