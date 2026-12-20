#include "upload_wrapper_ship.h"

#include "openshim_layout.h"
#include "shim_log.h"
#include "upload_wrapper_resources.h"
#include "upload_wrapper_ship_policy.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <filesystem>
#include <string>

namespace BZROpenShim
{
    namespace
    {
        constexpr char kComponent[] = "wrap";

        bool ReadEmbeddedWrapper(std::string& out)
        {
            HMODULE module = nullptr;
            if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                    reinterpret_cast<LPCSTR>(&ShipUploadWrapper), &module))
                return false;
            HRSRC resource = FindResourceA(module, MAKEINTRESOURCEA(IDR_OPENSHIM_UPLOAD_WRAPPER_SH), RT_RCDATA);
            HGLOBAL loaded = resource ? LoadResource(module, resource) : nullptr;
            const void* data = loaded ? LockResource(loaded) : nullptr;
            const DWORD size = resource ? SizeofResource(module, resource) : 0;
            if (!data || size == 0)
                return false;
            out.assign(static_cast<const char*>(data), size);
            return true;
        }
    }

    void ShipUploadWrapper()
    {
        using namespace UploadWrapperShip;

        // Set by the wrapper itself (upload/openshim_wrap.sh, Main). Wine
        // passes the Unix environment through, which is also how the
        // wrapper's openshim.env overrides reach this process.
        char launched[128] = {};
        const DWORD length = GetEnvironmentVariableA(kLaunchedVersionEnv, launched, sizeof(launched));
        if (length == 0 || length >= sizeof(launched))
            return;

        std::string script;
        if (!ReadEmbeddedWrapper(script))
        {
            LogShimA(LogLevel::Warn, kComponent, "[WRAP] launched by uploader wrapper %s, but this build carries no copy",
                     launched);
            return;
        }

        const std::string embeddedVersion = VersionOfScript(script);
        switch (Decide(launched, script))
        {
        case Decision::NotWrapped:
            LogShimA(LogLevel::Info, kComponent, "[WRAP] ignoring unrecognised uploader wrapper version '%s'",
                     launched);
            return;
        case Decision::BadEmbedded:
            LogShimA(LogLevel::Warn, kComponent,
                     "[WRAP] this build's uploader wrapper copy is unusable (version '%s'); nothing written",
                     embeddedVersion.c_str());
            return;
        case Decision::Current:
            LogShimA(LogLevel::Info, kComponent, "[WRAP] uploader wrapper %s is current (this build carries %s)",
                     launched, embeddedVersion.c_str());
            return;
        case Decision::Ship:
            break;
        }

        const std::filesystem::path& gameRoot = Layout::GameRoot();
        if (gameRoot.empty())
            return;
        const std::filesystem::path target = gameRoot / kShippedRelativePath;
        std::string existing;
        if (Layout::Detail::ReadAll(target, existing) && existing == script)
        {
            LogShimA(LogLevel::Info, kComponent,
                     "[WRAP] stale uploader wrapper %s; %s is already in openshim\\tools\\upload for it "
                     "(the wrapper takes it when the game exits)",
                     launched, embeddedVersion.c_str());
            return;
        }

        Layout::Detail::EnsureDirectory(target.parent_path());
        DWORD error = 0;
        if (Layout::Detail::WriteAllReplace(target, script, &error))
            LogShimA(LogLevel::Info, kComponent,
                     "[WRAP] stale uploader wrapper %s; wrote %s to openshim\\tools\\upload, "
                     "the wrapper replaces itself with it when the game exits",
                     launched, embeddedVersion.c_str());
        else
            LogShimA(LogLevel::Warn, kComponent,
                     "[WRAP] stale uploader wrapper %s; could not write %s to openshim\\tools\\upload (error %lu). "
                     "Re-run install_linux.sh to update it",
                     launched, embeddedVersion.c_str(), error);
    }
}
