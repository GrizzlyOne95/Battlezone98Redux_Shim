#include "native_chunk_cache.h"
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>

namespace BZROpenShim::NativeChunks
{
namespace
{
constexpr uintmax_t maxPieceBytes = 64 * 1024 * 1024;
constexpr uintmax_t maxCacheBytes = 128 * 1024 * 1024;
constexpr size_t maxPieces = 4096;
constexpr const char *manifestName = "pieces.cache";
constexpr const char *manifestVersion = "OPENSHIM_NATIVE_CHUNKS_V5";
constexpr const char *legacyManifestVersion = "OPENSHIM_NATIVE_CHUNKS_V4";
// Centres round-trip as their exact IEEE bit patterns, not decimal text.
uint32_t bits(float value)
{
    uint32_t out;
    std::memcpy(&out, &value, sizeof(out));
    return out;
}
float fromBits(uint32_t value)
{
    float out;
    std::memcpy(&out, &value, sizeof(out));
    return out;
}
std::string normalized(std::string name)
{
    for (auto &c : name)
        if (c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
    return name;
}
bool safeName(const std::string &name)
{
    return !name.empty() && name.size() < 80 &&
           name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-") == std::string::npos;
}
bool matches(const std::filesystem::path &file, uintmax_t bytes, uint64_t expectedHash)
{
    std::error_code ec;
    if (!bytes || bytes > maxPieceBytes || !std::filesystem::is_regular_file(file, ec) || ec ||
        std::filesystem::file_size(file, ec) != bytes || ec)
        return false;
    std::ifstream input(file, std::ios::binary);
    if (!input)
        return false;
    std::array<char, 16384> block{};
    uint64_t hash = 14695981039346656037ull;
    uintmax_t read = 0;
    while (input)
    {
        input.read(block.data(), block.size());
        const auto n = input.gcount();
        read += static_cast<uintmax_t>(n);
        if (read > bytes)
            return false;
        for (std::streamsize i = 0; i < n; ++i)
        {
            hash ^= static_cast<uint8_t>(block[static_cast<size_t>(i)]);
            hash *= 1099511628211ull;
        }
    }
    return input.eof() && read == bytes && hash == expectedHash;
}
bool fileMtimeTicks(const std::filesystem::path &file, int64_t &ticks)
{
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &data))
        return false;
    ULARGE_INTEGER ui{};
    ui.LowPart = data.ftLastWriteTime.dwLowDateTime;
    ui.HighPart = data.ftLastWriteTime.dwHighDateTime;
    ticks = static_cast<int64_t>(ui.QuadPart);
    return true;
#else
    std::error_code ec;
    const auto mtime = std::filesystem::last_write_time(file, ec);
    if (ec)
        return false;
    ticks = static_cast<int64_t>(mtime.time_since_epoch().count());
    return true;
#endif
}
bool matchesMetadata(const std::filesystem::path &file, uintmax_t bytes, int64_t expectedMtimeTicks)
{
    if (!bytes || bytes > maxPieceBytes)
        return false;
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &data))
        return false;
    if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
        return false;
    ULARGE_INTEGER size{};
    size.LowPart = data.nFileSizeLow;
    size.HighPart = data.nFileSizeHigh;
    if (static_cast<uintmax_t>(size.QuadPart) != bytes)
        return false;
    ULARGE_INTEGER mtime{};
    mtime.LowPart = data.ftLastWriteTime.dwLowDateTime;
    mtime.HighPart = data.ftLastWriteTime.dwHighDateTime;
    return static_cast<int64_t>(mtime.QuadPart) == expectedMtimeTicks;
#else
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec) || ec ||
        std::filesystem::file_size(file, ec) != bytes || ec)
        return false;
    int64_t actualMtimeTicks = 0;
    return fileMtimeTicks(file, actualMtimeTicks) && actualMtimeTicks == expectedMtimeTicks;
#endif
}
} // namespace
uint64_t Fingerprint(const std::vector<uint8_t> &bytes)
{
    uint64_t hash = 14695981039346656037ull;
    for (auto c : bytes)
    {
        hash ^= c;
        hash *= 1099511628211ull;
    }
    return hash;
}
bool ReadCache(const std::filesystem::path &directory, std::vector<CachedPiece> &pieces, uintmax_t byteBudget,
               uintmax_t *validatedBytes, CacheValidationMode validation)
{
    pieces.clear();
    if (validatedBytes)
        *validatedBytes = 0;
    byteBudget = std::min(byteBudget, maxCacheBytes);
    try
    {
        std::error_code ec;
        const auto path = directory / manifestName;
        if (std::filesystem::file_size(path, ec) > 512 * 1024 || ec)
            return false;
        std::ifstream input(path);
        std::string version;
        size_t count = 0;
        if (!std::getline(input, version))
            return false;
        if (!version.empty() && version.back() == '\r')
            version.pop_back();
        const bool isV5 = (version == manifestVersion);
        const bool isV4 = (version == legacyManifestVersion);
        if ((!isV5 && !isV4) || !(input >> count) || !count || count > maxPieces)
            return false;
        std::vector<CachedPiece> result;
        std::set<std::string> names;
        uintmax_t total = 0;
        std::ostringstream upgradedManifest;
        bool canUpgradeV4 = isV4 && validation == CacheValidationMode::SizeAndMtime;
        if (canUpgradeV4)
            upgradedManifest << manifestVersion << '\n' << count << '\n';
        for (size_t i = 0; i < count; ++i)
        {
            CachedPiece piece;
            uintmax_t bytes = 0;
            uint64_t hash = 0;
            int64_t mtimeTicks = 0;
            uint32_t center[3] = {};
            const bool parsed = isV5
                                    ? static_cast<bool>(input >> piece.name >> piece.triangles >> bytes >> hash >>
                                                        mtimeTicks >> center[0] >> center[1] >> center[2])
                                    : static_cast<bool>(input >> piece.name >> piece.triangles >> bytes >> hash >>
                                                        center[0] >> center[1] >> center[2]);
            if (!parsed || !safeName(piece.name) || !piece.triangles || !names.insert(piece.name).second || !bytes ||
                bytes > maxPieceBytes || bytes > byteBudget - total)
                return false;
            for (int axis = 0; axis < 3; ++axis)
            {
                piece.center[axis] = fromBits(center[axis]);
                if (!std::isfinite(piece.center[axis]) || std::abs(piece.center[axis]) > 100000)
                    return false;
            }
            total += bytes;
            if (validatedBytes)
                *validatedBytes = total;
            const auto pieceFile = directory / (piece.name + ".mesh");
            const bool ok = (isV5 && validation == CacheValidationMode::SizeAndMtime)
                                ? matchesMetadata(pieceFile, bytes, mtimeTicks)
                                : matches(pieceFile, bytes, hash);
            if (!ok)
                return false;
            if (canUpgradeV4)
            {
                int64_t currentMtime = 0;
                if (fileMtimeTicks(pieceFile, currentMtime))
                {
                    upgradedManifest << piece.name << ' ' << piece.triangles << ' ' << bytes << ' ' << hash << ' '
                                     << currentMtime << ' ' << center[0] << ' ' << center[1] << ' ' << center[2]
                                     << '\n';
                }
                else
                {
                    canUpgradeV4 = false;
                }
            }
            result.push_back(std::move(piece));
        }
        input >> std::ws;
        if (!input.eof())
            return false;
        if (canUpgradeV4)
        {
            input.close();
            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            out << upgradedManifest.str();
        }
        pieces = std::move(result);
        if (validatedBytes)
            *validatedBytes = total;
        return true;
    }
    catch (...)
    {
        return false;
    }
}
bool SerializeCache(const std::vector<Piece> &pieces, CacheImage &image)
{
    image = CacheImage{};
    try
    {
        if (pieces.empty() || pieces.size() > maxPieces)
            return false;
        std::set<std::string> names;
        uintmax_t total = 0;
        std::vector<CachedPiece> result;
        std::vector<uint64_t> hashes;
        std::ostringstream manifest;
        manifest << manifestVersion << '\n' << pieces.size() << '\n';
        // Validate every name and bound before touching any cache files.
        for (const auto &piece : pieces)
        {
            const auto name = normalized(piece.name);
            if (!safeName(name) || !names.insert(name).second || !piece.triangles || piece.mesh.empty() ||
                piece.mesh.size() > maxPieceBytes || piece.mesh.size() > maxCacheBytes - total)
                return false;
            for (float axis : piece.center)
                if (!std::isfinite(axis) || std::abs(axis) > 100000)
                    return false;
            total += piece.mesh.size();
            const auto hash = Fingerprint(piece.mesh);
            manifest << name << ' ' << piece.triangles << ' ' << piece.mesh.size() << ' ' << hash << " 0 "
                     << bits(piece.center[0]) << ' ' << bits(piece.center[1]) << ' ' << bits(piece.center[2])
                     << '\n';
            result.push_back({name, piece.triangles, {piece.center[0], piece.center[1], piece.center[2]}});
            hashes.push_back(hash);
        }
        image.manifest = manifest.str();
        image.cached = std::move(result);
        image.hashes = std::move(hashes);
        return true;
    }
    catch (...)
    {
        image = CacheImage{};
        return false;
    }
}
bool WriteCache(const std::filesystem::path &directory, const std::vector<Piece> &pieces,
                std::vector<CachedPiece> &cached)
{
    cached.clear();
    try
    {
        CacheImage image;
        if (!SerializeCache(pieces, image))
            return false;
        std::error_code ec;
        std::filesystem::create_directories(directory, ec);
        if (ec)
            return false;
        std::ostringstream manifest;
        manifest << manifestVersion << '\n' << pieces.size() << '\n';
        for (size_t i = 0; i < pieces.size(); ++i)
        {
            const auto &piece = pieces[i];
            const auto file = directory / (image.cached[i].name + ".mesh");
            if (!matches(file, piece.mesh.size(), image.hashes[i]))
            {
                std::ofstream output(file, std::ios::binary | std::ios::trunc);
                output.write(reinterpret_cast<const char *>(piece.mesh.data()),
                             static_cast<std::streamsize>(piece.mesh.size()));
                output.close();
                if (!output)
                    return false;
            }
            int64_t mtimeTicks = 0;
            if (!fileMtimeTicks(file, mtimeTicks))
                return false;
            manifest << image.cached[i].name << ' ' << image.cached[i].triangles << ' ' << piece.mesh.size() << ' '
                     << image.hashes[i] << ' ' << mtimeTicks << ' ' << bits(image.cached[i].center[0]) << ' '
                     << bits(image.cached[i].center[1]) << ' ' << bits(image.cached[i].center[2]) << '\n';
        }
        // Publish the index last. Interrupted writes never make a partial
        // cache usable: readers also validate each file's size and mtime/content.
        std::ofstream output(directory / manifestName, std::ios::binary | std::ios::trunc);
        output << manifest.str();
        output.close();
        if (!output)
            return false;
        cached = std::move(image.cached);
        return true;
    }
    catch (...)
    {
        return false;
    }
}
namespace
{
constexpr const char *gibManifestName = "gibs.cache";
constexpr const char *gibManifestVersion = "OPENSHIM_SKINNED_GIBS_V1";
std::string hexName(const std::string &name)
{
    static const char digits[] = "0123456789abcdef";
    std::string out;
    for (unsigned char c : name)
    {
        out.push_back(digits[c >> 4]);
        out.push_back(digits[c & 15]);
    }
    return out.empty() ? std::string("-") : out;
}
bool unhexName(const std::string &hex, std::string &out)
{
    out.clear();
    if (hex == "-")
        return true;
    if (hex.size() % 2 || hex.size() > 256)
        return false;
    for (size_t i = 0; i < hex.size(); i += 2)
    {
        int value = 0;
        for (size_t k = 0; k < 2; ++k)
        {
            const char c = hex[i + k];
            value <<= 4;
            if (c >= '0' && c <= '9')
                value |= c - '0';
            else if (c >= 'a' && c <= 'f')
                value |= c - 'a' + 10;
            else
                return false;
        }
        if (value < 0x20 || value > 0x7E)
            return false;
        out.push_back(static_cast<char>(value));
    }
    return true;
}
} // namespace
bool ReadGibCache(const std::filesystem::path &directory, std::vector<CachedGib> &gibs, CacheValidationMode validation)
{
    gibs.clear();
    try
    {
        std::vector<CachedPiece> pieces;
        if (!ReadCache(directory, pieces, maxCacheBytes, nullptr, validation))
            return false;
        std::error_code ec;
        const auto path = directory / gibManifestName;
        if (std::filesystem::file_size(path, ec) > 256 * 1024 || ec)
            return false;
        std::ifstream input(path);
        std::string version;
        size_t count = 0;
        if (!std::getline(input, version) || version != gibManifestVersion || !(input >> count) ||
            count != pieces.size())
            return false;
        std::vector<CachedGib> result;
        for (size_t i = 0; i < count; ++i)
        {
            CachedGib gib;
            std::string name, boneHex;
            uint32_t bone = 0, radius = 0, weapon = 0;
            if (!(input >> name >> bone >> boneHex >> radius >> gib.capTriangles >> weapon) || bone > 0xFFFF ||
                weapon > 1 || name != pieces[i].name || !unhexName(boneHex, gib.boneName))
                return false;
            gib.piece = pieces[i];
            gib.bone = static_cast<uint16_t>(bone);
            gib.radius = fromBits(radius);
            gib.weapon = weapon != 0;
            if (!std::isfinite(gib.radius) || gib.radius < 0 || gib.radius > 100000 ||
                gib.capTriangles > gib.piece.triangles)
                return false;
            result.push_back(std::move(gib));
        }
        input >> std::ws;
        if (!input.eof())
            return false;
        gibs = std::move(result);
        return true;
    }
    catch (...)
    {
        gibs.clear();
        return false;
    }
}
bool WriteGibCache(const std::filesystem::path &directory, const std::vector<GibPiece> &gibs,
                   std::vector<CachedGib> &cached)
{
    cached.clear();
    try
    {
        std::vector<Piece> pieces;
        for (const auto &gib : gibs)
        {
            if (!std::isfinite(gib.radius) || gib.radius < 0 || gib.radius > 100000)
                return false;
            pieces.push_back(gib.piece);
        }
        std::vector<CachedPiece> written;
        // Drop a stale sidecar first: a crash between the two writes must
        // never pair new pieces with old bones.
        std::error_code ec;
        std::filesystem::remove(directory / gibManifestName, ec);
        if (!WriteCache(directory, pieces, written) || written.size() != gibs.size())
            return false;
        std::ostringstream manifest;
        manifest << gibManifestVersion << '\n' << gibs.size() << '\n';
        std::vector<CachedGib> result;
        for (size_t i = 0; i < gibs.size(); ++i)
        {
            const auto &gib = gibs[i];
            manifest << written[i].name << ' ' << gib.bone << ' ' << hexName(gib.boneName) << ' ' << bits(gib.radius)
                     << ' ' << gib.capTriangles << ' ' << (gib.weapon ? 1 : 0) << '\n';
            CachedGib entry;
            entry.piece = written[i];
            entry.bone = gib.bone;
            entry.boneName = gib.boneName;
            entry.radius = gib.radius;
            entry.capTriangles = gib.capTriangles;
            entry.weapon = gib.weapon;
            result.push_back(std::move(entry));
        }
        std::ofstream output(directory / gibManifestName, std::ios::binary | std::ios::trunc);
        output << manifest.str();
        output.close();
        if (!output)
            return false;
        cached = std::move(result);
        return true;
    }
    catch (...)
    {
        cached.clear();
        return false;
    }
}
} // namespace BZROpenShim::NativeChunks
