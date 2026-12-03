// troubleshooting_bundle.h
// BZR Open Shim - the Options "Build Troubleshooting Bundle" action.
//
// Packs the logs, settings and newest crash dump a bug report needs into one
// zip beside the game logs, so a player can send a single file. Game-folder
// files come from a fixed allowlist, so the chat log, ban and mute lists and
// the community key secret never enter it; summary.txt, settings files, and
// text logs in logs\ are sanitized of IP addresses, tokens, user paths,
// platform IDs, and player/user names before entering the archive.
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT

#pragma once

#include <cstdint>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

namespace BZROpenShim
{
    uint32_t Crc32Update(uint32_t crc, const void* data, size_t length);

    struct SanitizeContext
    {
        std::string username;
        std::string computerName;
        std::vector<std::string> extraNames;
    };

    // Builds a SanitizeContext from the current OS user, computer name, and
    // configured player/host names in the game folder (when available).
    SanitizeContext BuildDefaultSanitizeContext(const std::wstring& gameRoot = {});

    // Redacts IP addresses, tokens, secrets, user paths, emails, Steam IDs,
    // and known user/player/computer names from a line or text block.
    // When redactIniIdentityKeys is true, bare name/player/host/server/ip/address
    // keys (as used in net.ini / multi.ini) are also redacted.
    std::string SanitizeLogText(const std::string& text, const SanitizeContext& context,
                                bool redactIniIdentityKeys = false);

    // Redacts sensitive command-line flag values (e.g. -connect, -password,
    // -token, -name) in addition to general SanitizeLogText rules.
    std::string SanitizeCommandLine(const std::string& commandLine, const SanitizeContext& context);

    // Minimal zip writer: stored (uncompressed) entries, no zip64, so the
    // whole archive must stay under 4 GB. Each entry's header is patched
    // after its data is streamed, so no data descriptors are needed.
    class StoreZipWriter
    {
    public:
        StoreZipWriter() = default;
        StoreZipWriter(const StoreZipWriter&) = delete;
        StoreZipWriter& operator=(const StoreZipWriter&) = delete;
        ~StoreZipWriter();

        bool Open(const std::wstring& path);
        bool AddBytes(const std::string& name, const void* data, size_t length);
        // Copies at most maxBytes from the END of source (a runaway log keeps
        // its newest lines). Returns false when the source cannot be opened.
        // copiedBytes/sourceBytes report what happened.
        bool AddFile(const std::string& name, const std::wstring& source, uint64_t maxBytes,
                     uint64_t& copiedBytes, uint64_t& sourceBytes);
        // Same as AddFile, but streams line-by-line through SanitizeLogText so
        // sensitive fields never enter the archive.
        bool AddSanitizedFile(const std::string& name, const std::wstring& source, uint64_t maxBytes,
                              const SanitizeContext& context, uint64_t& copiedBytes, uint64_t& sourceBytes,
                              bool redactIniIdentityKeys = false);
        bool Close();
        uint64_t BytesWritten() const { return m_offset; }
        bool Failed() const { return m_failed; }

    private:
        struct Entry
        {
            std::string name;
            uint32_t crc = 0;
            uint32_t size = 0;
            uint32_t offset = 0;
        };

        bool Write(const void* data, size_t length);
        bool BeginEntry(const std::string& name, Entry& entry);
        bool FinishEntry(Entry& entry);

        HANDLE m_file = INVALID_HANDLE_VALUE;
        uint64_t m_offset = 0;
        uint16_t m_dosTime = 0;
        uint16_t m_dosDate = 0;
        bool m_failed = false;
        std::vector<Entry> m_entries;
    };

    struct TroubleshootingBundleResult
    {
        bool ok = false;
        std::wstring zipPath;
        size_t fileCount = 0;
        uint64_t zipBytes = 0;
        std::string error;
    };

    // Builds logs\OpenShim_Troubleshooting_<stamp>.zip next to the game exe.
    // Synchronous: copies up to a few hundred MB on the calling thread.
    TroubleshootingBundleResult BuildTroubleshootingBundle();

    // True under Wine/Proton (ntdll exports wine_get_version).
    bool RunningUnderWine();

    // Under Wine/Proton, the host (Linux) path of a Windows path, for showing
    // the player where the file really is; empty on Windows or on failure.
    std::string HostPathForDisplay(const std::wstring& path);

    // Opens Explorer with the bundle selected. Does nothing under Wine/Proton,
    // where Explorer is a window inside the prefix, not the player's file manager.
    void RevealTroubleshootingBundle(const std::wstring& zipPath);
}
