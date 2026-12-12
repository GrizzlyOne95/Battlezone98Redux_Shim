#pragma once
// Installer for the stock Lua argument guards. See lua_api_guards.h.

namespace BZROpenShim
{
    namespace LuaApiGuards
    {
        // Fail-closed: any row, byte or table mismatch leaves that part of the
        // engine untouched. Safe to call repeatedly.
        void InstallLuaApiGuardsIfPossible();
    }
}
