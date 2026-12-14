#pragma once
// Menu Narration ([General] MenuNarration, off by default; issue #1480).
//
// Reads the focused OpenShim Options item aloud through the Windows speech
// voice (SAPI). The Options screens call Speak from the UI thread; the voice
// runs on its own worker thread so a slow or missing speech engine can never
// stall a frame. With the key off nothing here starts: no thread, no COM.
//
// Fails closed: when Windows has no usable voice (a bare Wine or Proton
// prefix, a stripped-down Windows install) the worker logs one line and
// stands down, and Speak becomes a no-op for the rest of the run.
//
// Internal API. Not part of the plugin SDK.

#include <string>

namespace BZROpenShim::MenuNarration
{
    // Re-reads [General] MenuNarration. Turning it off stops speech at once.
    void ReloadConfig();
    bool Enabled();

    // Speaks `ansiText`, replacing whatever is being said. The text is the
    // single-byte ANSI the Options screens draw; `codePage` is 1252, or 1251
    // for the Russian table. No-op when off or when no voice is available.
    void Speak(const std::string& ansiText, unsigned codePage);

    // Stops whatever is being said (the Options screen closed).
    void Silence();

    // Plugin shutdown: stops the worker with a bounded wait.
    void Shutdown();
}
