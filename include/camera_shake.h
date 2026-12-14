// camera_shake.h
// BZR Open Shim - camera shake comfort setting ([Display] CameraShake, #1477).
#pragma once

namespace BZROpenShim::CameraShake
{
    // Reads the key and, when it asks for Reduced or Off, redirects the two
    // draw calls of the frame. Fails closed on any byte mismatch. Stock (the
    // default) installs nothing.
    void Initialize();
    // Re-reads the key (options menu apply); installs on first non-stock use.
    void ReloadConfig();
}
