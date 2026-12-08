#pragma once

// Lobby OpenShim markers: each OpenShim player publishes its build hash as
// BZRNet player metadata ("openshim" = 8 hex digits), the host also as lobby
// metadata, and the Player Status list marks every row whose player published
// one. Values must be JSON strings (the stock parser reads metadata with
// get<string>), so the hash travels as text. Pure policy; the engine calls
// are in src/patches/lobby_openshim_markers.cpp.

#include <cstddef>
#include <cstdint>

namespace BZROpenShim
{
    namespace LobbyMarker
    {
        // Short ASCII key: stock clients ignore unknown metadata keys.
        constexpr const char* kKey = "openshim";
        constexpr std::size_t kValueChars = 8;

        enum class Status : uint8_t
        {
            None,       // stock player, or nothing published yet
            SameBuild,  // published this build's hash
            OtherBuild, // published another OpenShim build's hash
        };

        // Writes the hash as 8 upper-case hex digits; out needs 9 bytes.
        inline void FormatValue(uint32_t hash, char* out, std::size_t capacity)
        {
            if (!out || capacity == 0)
                return;
            static const char kHex[] = "0123456789ABCDEF";
            std::size_t n = 0;
            for (int shift = 28; shift >= 0 && n + 1 < capacity; shift -= 4)
                out[n++] = kHex[(hash >> shift) & 0xF];
            out[n] = '\0';
        }

        // Exactly 8 hex digits (either case) parse; anything else is not ours.
        inline bool ParseValue(const char* text, std::size_t length, uint32_t& out)
        {
            if (!text || length != kValueChars)
                return false;
            uint32_t value = 0;
            for (std::size_t i = 0; i < length; ++i)
            {
                const char c = text[i];
                uint32_t digit = 0;
                if (c >= '0' && c <= '9')
                    digit = static_cast<uint32_t>(c - '0');
                else if (c >= 'A' && c <= 'F')
                    digit = static_cast<uint32_t>(c - 'A' + 10);
                else if (c >= 'a' && c <= 'f')
                    digit = static_cast<uint32_t>(c - 'a' + 10);
                else
                    return false;
                value = (value << 4) | digit;
            }
            out = value;
            return true;
        }

        inline Status StatusOf(const char* text, std::size_t length, uint32_t localHash)
        {
            uint32_t hash = 0;
            if (!ParseValue(text, length, hash))
                return Status::None;
            return hash == localHash ? Status::SameBuild : Status::OtherBuild;
        }

        // Whether the published value already says `localHash`.
        inline bool IsCurrent(const char* text, std::size_t length, uint32_t localHash)
        {
            return StatusOf(text, length, localHash) == Status::SameBuild;
        }

        // Row mark placed before the player name: '*' same build, '~' another
        // OpenShim build, a space for anyone else so names stay aligned.
        constexpr char MarkFor(Status status)
        {
            return status == Status::SameBuild ? '*' : status == Status::OtherBuild ? '~' : ' ';
        }

        // Re-publish at most this often while the cache still disagrees.
        // SetPlayerData updates the local cache at once, so this rarely fires
        // and the own row shows a mark even if the server drops the key: judge
        // relaying by the other players' rows.
        constexpr uint64_t kRepublishMs = 5000;

        inline bool ShouldPublish(bool current, bool everSent, uint64_t nowMs, uint64_t lastSentMs)
        {
            if (current)
                return false;
            return !everSent || nowMs - lastSentMs >= kRepublishMs;
        }
    }
}
