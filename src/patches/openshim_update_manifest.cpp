#include "openshim_update_manifest.h"

#include <algorithm>
#include <cctype>
#include <exception>
#include <regex>

namespace BZROpenShim
{
    namespace
    {
        bool IsSha256(const std::string& value)
        {
            return value.size() == 64 &&
                std::all_of(value.begin(), value.end(), [](unsigned char ch)
                {
                    return std::isxdigit(ch) != 0;
                });
        }

        std::string Lower(std::string value)
        {
            std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch)
            {
                return static_cast<char>(std::tolower(ch));
            });
            return value;
        }

        bool ReadUnsigned(const std::string& text,
                          const char* key,
                          uint64_t& value)
        {
            const std::regex expression(
                std::string("(?:^|[\\r\\n])\\s*") + key + R"(\s*=\s*([0-9]+)\s*,?)");
            std::smatch match;
            if (!std::regex_search(text, match, expression))
                return false;

            try
            {
                value = std::stoull(match[1].str());
                return true;
            }
            catch (...)
            {
                return false;
            }
        }

        std::string UnescapeLuaString(const std::string& value)
        {
            std::string decoded;
            decoded.reserve(value.size());
            for (size_t index = 0; index < value.size(); ++index)
            {
                if (value[index] == '\\' && index + 1 < value.size())
                {
                    const char next = value[index + 1];
                    switch (next)
                    {
                    case '\\': decoded.push_back('\\'); ++index; break;
                    case '"': decoded.push_back('"'); ++index; break;
                    case 39: decoded.push_back('\''); ++index; break;
                    case 'n': decoded.push_back('\n'); ++index; break;
                    case 'r': decoded.push_back('\r'); ++index; break;
                    case 't': decoded.push_back('\t'); ++index; break;
                    case 'a': decoded.push_back('\a'); ++index; break;
                    case 'b': decoded.push_back('\b'); ++index; break;
                    case 'f': decoded.push_back('\f'); ++index; break;
                    case 'v': decoded.push_back('\v'); ++index; break;
                    default: decoded.push_back(value[index]); break;
                    }
                }
                else
                {
                    decoded.push_back(value[index]);
                }
            }
            return decoded;
        }

        bool ReadQuoted(const std::string& text,
                        const char* key,
                        std::string& value)
        {
            const std::regex expression(
                std::string("(?:^|[\\r\\n])\\s*") + key + R"MANIFEST(\s*=\s*"([^"]*)"\s*,?)MANIFEST");
            std::smatch match;
            if (!std::regex_search(text, match, expression))
                return false;
            value = UnescapeLuaString(match[1].str());
            return true;
        }

        bool ReadPayload(const std::string& text,
                         const char* name,
                         OpenShimUpdatePayloadManifest& payload)
        {
            const std::string pattern =
                std::string("(?:^|[\\r\\n])\\s*") + name +
                R"MANIFEST(\s*=\s*\{\s*source\s*=\s*"([^"]+)"\s*,\s*destination\s*=\s*"([^"]+)"\s*,\s*sha256\s*=\s*"([0-9A-Fa-f]{64})"\s*,\s*size\s*=\s*([0-9]+)(?:\s*,\s*version\s*=\s*"([^"]+)")?(?:\s*,\s*architecture\s*=\s*"([^"]+)")?(?:\s*,\s*overwrite\s*=\s*(true|false))?\s*\}\s*,?)MANIFEST";
            std::smatch match;
            if (!std::regex_search(text, match, std::regex(pattern)))
                return false;

            payload.source = UnescapeLuaString(match[1].str());
            payload.destination = UnescapeLuaString(match[2].str());
            payload.sha256 = Lower(UnescapeLuaString(match[3].str()));
            try
            {
                payload.size = std::stoull(match[4].str());
            }
            catch (...)
            {
                return false;
            }
            payload.version = match[5].matched ? UnescapeLuaString(match[5].str()) : std::string();
            payload.architecture = match[6].matched ? UnescapeLuaString(match[6].str()) : std::string();
            payload.overwrite = !match[7].matched || match[7].str() == "true";
            return true;
        }

        // A tool entry attests a file the updater runs rather than installs:
        // { source = "...", sha256 = "...", size = N } with no destination.
        bool ReadTool(const std::string& text,
                      const char* name,
                      OpenShimUpdatePayloadManifest& tool)
        {
            const std::string pattern =
                std::string("(?:^|[\\r\\n])\\s*") + name +
                R"MANIFEST(\s*=\s*\{\s*source\s*=\s*"([^"]+)"\s*,\s*sha256\s*=\s*"([0-9A-Fa-f]{64})"\s*,\s*size\s*=\s*([0-9]+)\s*\}\s*,?)MANIFEST";
            std::smatch match;
            if (!std::regex_search(text, match, std::regex(pattern)))
                return false;

            tool.source = UnescapeLuaString(match[1].str());
            tool.destination.clear();
            tool.sha256 = Lower(UnescapeLuaString(match[2].str()));
            try
            {
                tool.size = std::stoull(match[3].str());
            }
            catch (...)
            {
                return false;
            }
            tool.version.clear();
            tool.architecture.clear();
            return true;
        }
    }

    static bool ParseManifestText(const std::string& text,
                                  OpenShimUpdateManifest& manifest,
                                  std::string& error)
    {
        uint64_t formatVersion = 0;
        if (!ReadUnsigned(text, "formatVersion", formatVersion) || formatVersion != 3)
        {
            error = "unsupported or missing manifest formatVersion";
            return false;
        }
        manifest.formatVersion = static_cast<uint32_t>(formatVersion);

        if (!ReadQuoted(text, "version", manifest.version) || manifest.version.empty() ||
            !ReadQuoted(text, "sha256", manifest.sha256) ||
            !ReadUnsigned(text, "size", manifest.size) ||
            !ReadQuoted(text, "architecture", manifest.architecture) ||
            !ReadPayload(text, "winmm", manifest.winmm) ||
            !ReadPayload(text, "loader", manifest.loader) ||
            !ReadPayload(text, "plugin", manifest.plugin) ||
            !ReadPayload(text, "network", manifest.network) ||
            !ReadPayload(text, "patches", manifest.patches) ||
            !ReadPayload(text, "playerConfig", manifest.playerConfig) ||
            !ReadPayload(text, "assetManifest", manifest.assetManifest))
        {
            error = "manifest is missing a required field or payload";
            return false;
        }
        if (!ReadTool(text, "helper", manifest.helper))
        {
            // Packages built before the helper was attested parse fine
            // otherwise; name the real reason so the log line is actionable.
            error = "manifest does not attest bzfile_replace_helper.exe; "
                    "the Workshop package predates this OpenShim";
            return false;
        }

        manifest.sha256 = Lower(manifest.sha256);
        if (!IsSha256(manifest.sha256) || manifest.architecture != "x86" ||
            manifest.winmm.source != "winmm.dll" ||
            manifest.winmm.destination != "winmm.dll" ||
            manifest.loader.source != "bzloader.dll" ||
            manifest.loader.destination != "bzloader.dll" ||
            manifest.plugin.source != "openshim.dll" ||
            manifest.plugin.destination != "plugins\\openshim.dll" ||
            manifest.loader.version != manifest.version ||
            manifest.plugin.version != manifest.version ||
            manifest.loader.architecture != "x86" ||
            manifest.plugin.architecture != "x86" ||
            manifest.winmm.size == 0 || manifest.loader.size == 0 ||
            manifest.plugin.size == 0 || manifest.network.size == 0 || manifest.patches.size == 0 ||
            manifest.network.source != "openshim_net.ini.payload" ||
            manifest.network.destination != "net.ini" ||
            manifest.patches.source != "openshim_patches.json.payload" ||
            manifest.patches.destination != "scripts\\patches.json" ||
            manifest.playerConfig.source != "openshim.ini.payload" ||
            manifest.playerConfig.destination != "openshim.ini" ||
            manifest.playerConfig.overwrite || manifest.playerConfig.size == 0 ||
            manifest.assetManifest.source != "OpenShimAssets.ini.payload" ||
            manifest.assetManifest.destination != "openshim\\OpenShimAssets.ini" ||
            !manifest.assetManifest.overwrite || manifest.assetManifest.size == 0 ||
            manifest.winmm.sha256 != manifest.sha256 ||
            manifest.winmm.size != manifest.size ||
            manifest.winmm.version != manifest.version ||
            manifest.winmm.architecture != "x86" ||
            !IsSha256(manifest.network.sha256) ||
            !IsSha256(manifest.patches.sha256) ||
            manifest.helper.source != "bzfile_replace_helper.exe" ||
            !IsSha256(manifest.helper.sha256) ||
            manifest.helper.size == 0)
        {
            error = "manifest identity or payload metadata is invalid";
            return false;
        }

        // Optional, but a present entry must be exactly the shape CR emits.
        manifest.hasEarlyAddresses = ReadPayload(text, "earlyAddresses", manifest.earlyAddresses);
        if (manifest.hasEarlyAddresses &&
            (manifest.earlyAddresses.source != "openshim_early_addresses.ini.payload" ||
             manifest.earlyAddresses.destination != "openshim\\early_addresses.ini" ||
             !manifest.earlyAddresses.overwrite || manifest.earlyAddresses.size == 0 ||
             !IsSha256(manifest.earlyAddresses.sha256)))
        {
            error = "manifest earlyAddresses payload metadata is invalid";
            return false;
        }

        return true;
    }

    bool ParseOpenShimUpdateManifest(const std::string& text,
                                     OpenShimUpdateManifest& manifest,
                                     std::string& error)
    {
        manifest = {};
        error.clear();
        // std::regex can throw on pathological input (MSVC's matcher is
        // recursive and reports error_stack / error_complexity), and the
        // manifest is untrusted text from a Workshop download.
        try
        {
            return ParseManifestText(text, manifest, error);
        }
        catch (const std::exception&)
        {
            manifest = {};
            error = "manifest could not be parsed";
            return false;
        }
    }

    bool ParseOpenShimVersion(const std::string& text, std::vector<uint32_t>& parts)
    {
        parts.clear();
        size_t begin = 0;
        while (begin < text.size())
        {
            const size_t end = text.find('.', begin);
            const std::string part = text.substr(begin,
                end == std::string::npos ? std::string::npos : end - begin);
            if (part.empty() || part.size() > 9 ||
                !std::all_of(part.begin(), part.end(), [](unsigned char ch)
                    { return std::isdigit(ch) != 0; }))
            {
                parts.clear();
                return false;
            }
            uint32_t value = 0;
            for (const char ch : part)
                value = value * 10 + static_cast<uint32_t>(ch - '0');
            parts.push_back(value);
            if (end == std::string::npos)
                return true;
            begin = end + 1;
        }
        // Empty text, or text ending in a separator ("1.0.").
        parts.clear();
        return false;
    }

    bool CompareOpenShimVersions(const std::string& left,
                                 const std::string& right,
                                 int& order)
    {
        std::vector<uint32_t> leftParts;
        std::vector<uint32_t> rightParts;
        if (!ParseOpenShimVersion(left, leftParts) ||
            !ParseOpenShimVersion(right, rightParts))
            return false;
        const size_t count = (std::max)(leftParts.size(), rightParts.size());
        order = 0;
        for (size_t index = 0; index < count; ++index)
        {
            const uint32_t lhs = index < leftParts.size() ? leftParts[index] : 0;
            const uint32_t rhs = index < rightParts.size() ? rightParts[index] : 0;
            if (lhs < rhs) { order = -1; return true; }
            if (lhs > rhs) { order = 1; return true; }
        }
        return true;
    }
}
