// lua_api_fixes_install.h -- entry point for installing the stock Lua API fixes.
#pragma once

namespace BZROpenShim
{
    namespace LuaApiFixes
    {
        void InstallLuaApiFixesIfPossible();
        bool IsActive();
    }
}
