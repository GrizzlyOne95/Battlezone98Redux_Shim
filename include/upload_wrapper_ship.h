#pragma once

namespace BZROpenShim
{
    // Leaves this build's Linux log-upload wrapper in the game folder's
    // openshim/tools/upload when the wrapper that launched the game is older
    // (see upload_wrapper_ship_policy.h). Does nothing for a game that was not
    // launched through a wrapper. Safe to call once at plugin start.
    void ShipUploadWrapper();
}
