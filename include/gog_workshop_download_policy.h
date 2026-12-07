#pragma once

// Pure policy and self-contained ZIP/Deflate extraction helpers for GOG
// Steam Workshop auto-download (src/patches/gog_workshop_download.cpp).
// Engine- and OS-independent so host unit tests exercise every rule directly.

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace BZROpenShim
{
    namespace GogWorkshopPolicy
    {
        constexpr uint32_t kSteamAppId = 301650;
        constexpr uint64_t kRetryCooldownMs = 300000;        // 5 minutes, matching stock cWorkshopSteam
        constexpr uint32_t kSteamCmdTimeoutMs = 300000;      // 5 minutes per item
        constexpr size_t kMaxSteamCmdZipBytes = 32 * 1024 * 1024;
        constexpr size_t kMaxExtractedExeBytes = 32 * 1024 * 1024;

        constexpr const wchar_t* kSteamCmdPrimaryHost = L"media.steampowered.com";
        constexpr const wchar_t* kSteamCmdPrimaryPath = L"/installer/steamcmd.zip";
        constexpr const wchar_t* kSteamCmdFallbackHost = L"steamcdn-a.akamaihd.net";
        constexpr const wchar_t* kSteamCmdFallbackPath = L"/client/installer/steamcmd.zip";

        // Strict base-10 positive Workshop published-file ID (1..20 ASCII digits,
        // non-zero). Rejects spaces, signs, path separators, quotes, and shell meta.
        inline bool IsValidWorkshopItemId(std::string_view id)
        {
            if (id.empty() || id.size() > 20)
                return false;
            bool anyNonZero = false;
            for (char c : id)
            {
                if (c < '0' || c > '9')
                    return false;
                if (c != '0')
                    anyNonZero = true;
            }
            if (!anyNonZero)
                return false;
            // Guard uint64_t overflow on 20-digit strings (> 18446744073709551615).
            if (id.size() == 20 && id > "18446744073709551615")
                return false;
            return true;
        }

        inline uint64_t ParseWorkshopItemId(std::string_view id)
        {
            if (!IsValidWorkshopItemId(id))
                return 0;
            uint64_t value = 0;
            for (char c : id)
                value = value * 10u + static_cast<uint64_t>(c - '0');
            return value;
        }

        inline bool ShouldThrottleRetry(uint64_t nowMs, uint64_t lastAttemptMs, uint64_t cooldownMs = kRetryCooldownMs)
        {
            if (lastAttemptMs == 0 || nowMs < lastAttemptMs)
                return false;
            return (nowMs - lastAttemptMs) < cooldownMs;
        }

        // Builds the CreateProcessW command line for anonymous SteamCMD fetch.
        // Returns empty string if any input is invalid.
        inline std::wstring BuildSteamCmdCommandLine(const std::wstring& steamCmdExe,
                                                     const std::wstring& stagingDir,
                                                     std::string_view itemId)
        {
            if (steamCmdExe.empty() || stagingDir.empty() || !IsValidWorkshopItemId(itemId))
                return {};
            std::wstring wideId;
            wideId.reserve(itemId.size());
            for (char c : itemId)
                wideId.push_back(static_cast<wchar_t>(c));

            std::wstring cleanStaging = stagingDir;
            while (cleanStaging.size() > 3 &&
                   (cleanStaging.back() == L'\\' || cleanStaging.back() == L'/'))
            {
                cleanStaging.pop_back();
            }

            std::wstring cmd;
            cmd.reserve(steamCmdExe.size() + cleanStaging.size() + 128);
            cmd += L"\"";
            cmd += steamCmdExe;
            cmd += L"\" +force_install_dir \"";
            cmd += cleanStaging;
            cmd += L"\" +login anonymous +workshop_download_item 301650 ";
            cmd += wideId;
            cmd += L" +quit";
            return cmd;
        }

        namespace Detail
        {
            inline uint16_t ReadLe16(const uint8_t* p)
            {
                return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
            }

            inline uint32_t ReadLe32(const uint8_t* p)
            {
                return static_cast<uint32_t>(p[0]) |
                       (static_cast<uint32_t>(p[1]) << 8) |
                       (static_cast<uint32_t>(p[2]) << 16) |
                       (static_cast<uint32_t>(p[3]) << 24);
            }

            inline uint32_t ComputeCrc32(const uint8_t* data, size_t size)
            {
                uint32_t crc = 0xFFFFFFFFu;
                for (size_t i = 0; i < size; ++i)
                {
                    crc ^= data[i];
                    for (int bit = 0; bit < 8; ++bit)
                        crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
                }
                return ~crc;
            }

            inline bool EqualsAsciiCaseInsensitive(std::string_view a, std::string_view b)
            {
                if (a.size() != b.size())
                    return false;
                for (size_t i = 0; i < a.size(); ++i)
                {
                    if (std::tolower(static_cast<unsigned char>(a[i])) !=
                        std::tolower(static_cast<unsigned char>(b[i])))
                        return false;
                }
                return true;
            }

            struct BitReader
            {
                const uint8_t* data = nullptr;
                size_t size = 0;
                size_t bytePos = 0;
                uint32_t bitBuf = 0;
                int bitCount = 0;

                bool EnsureBits(int count)
                {
                    while (bitCount < count)
                    {
                        if (bytePos >= size)
                            return false;
                        bitBuf |= static_cast<uint32_t>(data[bytePos++]) << bitCount;
                        bitCount += 8;
                    }
                    return true;
                }

                bool ReadBits(int count, uint32_t& out)
                {
                    if (count == 0)
                    {
                        out = 0;
                        return true;
                    }
                    if (!EnsureBits(count))
                        return false;
                    out = bitBuf & ((1u << count) - 1u);
                    bitBuf >>= count;
                    bitCount -= count;
                    return true;
                }

                void AlignToByte()
                {
                    const int drop = bitCount & 7;
                    bitBuf >>= drop;
                    bitCount -= drop;
                }

                bool ReadAlignedBytes(uint8_t* dst, size_t count)
                {
                    AlignToByte();
                    while (count > 0 && bitCount >= 8)
                    {
                        *dst++ = static_cast<uint8_t>(bitBuf & 0xFFu);
                        bitBuf >>= 8;
                        bitCount -= 8;
                        --count;
                    }
                    if (bytePos + count > size)
                        return false;
                    if (count > 0)
                    {
                        std::memcpy(dst, data + bytePos, count);
                        bytePos += count;
                    }
                    return true;
                }
            };

            struct HuffmanTable
            {
                static constexpr int kMaxBits = 15;
                std::array<uint16_t, kMaxBits + 1> count = {};
                std::vector<uint16_t> symbols;

                bool Build(const uint8_t* lengths, size_t numSymbols)
                {
                    count.fill(0);
                    for (size_t i = 0; i < numSymbols; ++i)
                    {
                        if (lengths[i] > kMaxBits)
                            return false;
                        ++count[lengths[i]];
                    }
                    if (count[0] == numSymbols)
                    {
                        symbols.clear();
                        return true;
                    }
                    int left = 1;
                    for (int len = 1; len <= kMaxBits; ++len)
                    {
                        left <<= 1;
                        left -= count[len];
                        if (left < 0)
                            return false;
                    }
                    std::array<uint16_t, kMaxBits + 1> offs = {};
                    for (int len = 1; len < kMaxBits; ++len)
                        offs[len + 1] = static_cast<uint16_t>(offs[len] + count[len]);
                    symbols.assign(numSymbols, 0);
                    for (size_t sym = 0; sym < numSymbols; ++sym)
                    {
                        if (lengths[sym] != 0)
                            symbols[offs[lengths[sym]]++] = static_cast<uint16_t>(sym);
                    }
                    return true;
                }

                bool Decode(BitReader& br, uint16_t& outSymbol) const
                {
                    int code = 0;
                    int first = 0;
                    int index = 0;
                    for (int len = 1; len <= kMaxBits; ++len)
                    {
                        uint32_t bit = 0;
                        if (!br.ReadBits(1, bit))
                            return false;
                        code |= static_cast<int>(bit);
                        const int c = count[len];
                        if (code - c < first)
                        {
                            outSymbol = symbols[static_cast<size_t>(index + (code - first))];
                            return true;
                        }
                        index += c;
                        first = (first + c) << 1;
                        code <<= 1;
                    }
                    return false;
                }
            };

            inline bool InflateBlockHuffman(BitReader& br,
                                            const HuffmanTable& litLen,
                                            const HuffmanTable& dist,
                                            size_t maxOut,
                                            std::vector<uint8_t>& out)
            {
                static constexpr uint16_t kLenBase[29] = {
                    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
                    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
                };
                static constexpr uint8_t kLenExtra[29] = {
                    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
                    3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
                };
                static constexpr uint16_t kDistBase[30] = {
                    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
                    257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
                    8193, 12289, 16385, 24577
                };
                static constexpr uint8_t kDistExtra[30] = {
                    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
                    7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
                };

                for (;;)
                {
                    uint16_t sym = 0;
                    if (!litLen.Decode(br, sym))
                        return false;
                    if (sym < 256)
                    {
                        if (out.size() >= maxOut)
                            return false;
                        out.push_back(static_cast<uint8_t>(sym));
                    }
                    else if (sym == 256)
                    {
                        return true;
                    }
                    else
                    {
                        const size_t lenIdx = static_cast<size_t>(sym - 257);
                        if (lenIdx >= 29)
                            return false;
                        uint32_t extra = 0;
                        if (!br.ReadBits(kLenExtra[lenIdx], extra))
                            return false;
                        const size_t length = static_cast<size_t>(kLenBase[lenIdx]) + extra;

                        uint16_t distSym = 0;
                        if (!dist.Decode(br, distSym) || distSym >= 30)
                            return false;
                        uint32_t distExtra = 0;
                        if (!br.ReadBits(kDistExtra[distSym], distExtra))
                            return false;
                        const size_t distance = static_cast<size_t>(kDistBase[distSym]) + distExtra;
                        if (distance == 0 || distance > out.size() || out.size() + length > maxOut)
                            return false;
                        for (size_t i = 0; i < length; ++i)
                            out.push_back(out[out.size() - distance]);
                    }
                }
            }

            // RFC 1951 raw DEFLATE decompressor.
            inline bool InflateRaw(const uint8_t* src,
                                   size_t srcSize,
                                   size_t maxOut,
                                   std::vector<uint8_t>& out)
            {
                BitReader br;
                br.data = src;
                br.size = srcSize;
                out.clear();

                uint32_t bfinal = 0;
                do
                {
                    uint32_t btype = 0;
                    if (!br.ReadBits(1, bfinal) || !br.ReadBits(2, btype))
                        return false;
                    if (btype == 0)
                    {
                        uint8_t hdr[4] = {};
                        if (!br.ReadAlignedBytes(hdr, 4))
                            return false;
                        const uint16_t len = ReadLe16(hdr);
                        const uint16_t nlen = ReadLe16(hdr + 2);
                        if (static_cast<uint16_t>(len ^ 0xFFFFu) != nlen)
                            return false;
                        if (out.size() + len > maxOut)
                            return false;
                        const size_t oldSize = out.size();
                        out.resize(oldSize + len);
                        if (len > 0 && !br.ReadAlignedBytes(out.data() + oldSize, len))
                            return false;
                    }
                    else if (btype == 1)
                    {
                        uint8_t litLens[288];
                        for (int i = 0; i <= 143; ++i) litLens[i] = 8;
                        for (int i = 144; i <= 255; ++i) litLens[i] = 9;
                        for (int i = 256; i <= 279; ++i) litLens[i] = 7;
                        for (int i = 280; i <= 287; ++i) litLens[i] = 8;
                        uint8_t distLens[32];
                        std::memset(distLens, 5, sizeof(distLens));
                        HuffmanTable litTable, distTable;
                        if (!litTable.Build(litLens, 288) || !distTable.Build(distLens, 32))
                            return false;
                        if (!InflateBlockHuffman(br, litTable, distTable, maxOut, out))
                            return false;
                    }
                    else if (btype == 2)
                    {
                        uint32_t hlit = 0, hdist = 0, hclen = 0;
                        if (!br.ReadBits(5, hlit) || !br.ReadBits(5, hdist) || !br.ReadBits(4, hclen))
                            return false;
                        const size_t numLit = hlit + 257;
                        const size_t numDist = hdist + 1;
                        const size_t numCode = hclen + 4;
                        if (numLit > 286 || numDist > 30)
                            return false;
                        static constexpr uint8_t kCodeOrder[19] = {
                            16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
                        };
                        uint8_t codeLens[19] = {};
                        for (size_t i = 0; i < numCode; ++i)
                        {
                            uint32_t v = 0;
                            if (!br.ReadBits(3, v))
                                return false;
                            codeLens[kCodeOrder[i]] = static_cast<uint8_t>(v);
                        }
                        HuffmanTable codeTable;
                        if (!codeTable.Build(codeLens, 19))
                            return false;
                        std::vector<uint8_t> lengths(numLit + numDist, 0);
                        size_t pos = 0;
                        while (pos < lengths.size())
                        {
                            uint16_t sym = 0;
                            if (!codeTable.Decode(br, sym))
                                return false;
                            if (sym < 16)
                            {
                                lengths[pos++] = static_cast<uint8_t>(sym);
                            }
                            else if (sym == 16)
                            {
                                uint32_t rep = 0;
                                if (pos == 0 || !br.ReadBits(2, rep))
                                    return false;
                                rep += 3;
                                if (pos + rep > lengths.size())
                                    return false;
                                const uint8_t prev = lengths[pos - 1];
                                for (uint32_t i = 0; i < rep; ++i)
                                    lengths[pos++] = prev;
                            }
                            else if (sym == 17)
                            {
                                uint32_t rep = 0;
                                if (!br.ReadBits(3, rep))
                                    return false;
                                rep += 3;
                                if (pos + rep > lengths.size())
                                    return false;
                                pos += rep;
                            }
                            else if (sym == 18)
                            {
                                uint32_t rep = 0;
                                if (!br.ReadBits(7, rep))
                                    return false;
                                rep += 11;
                                if (pos + rep > lengths.size())
                                    return false;
                                pos += rep;
                            }
                            else
                            {
                                return false;
                            }
                        }
                        HuffmanTable litTable, distTable;
                        if (!litTable.Build(lengths.data(), numLit) ||
                            !distTable.Build(lengths.data() + numLit, numDist))
                            return false;
                        if (!InflateBlockHuffman(br, litTable, distTable, maxOut, out))
                            return false;
                    }
                    else
                    {
                        return false;
                    }
                } while (bfinal == 0);
                return true;
            }
        }

        // Extracts a single named entry from a ZIP archive (supports Store=0 and
        // Deflate=8) using the Central Directory and verifies its CRC32.
        inline bool ExtractSingleFileFromZip(const uint8_t* zipData,
                                             size_t zipSize,
                                             std::string_view targetFilename,
                                             std::vector<uint8_t>& outBytes,
                                             std::string& error,
                                             size_t maxOutBytes = kMaxExtractedExeBytes)
        {
            outBytes.clear();
            error.clear();
            if (!zipData || zipSize < 22 || targetFilename.empty())
            {
                error = "zip archive is empty or truncated";
                return false;
            }

            // Locate End of Central Directory (PK\x05\x06) within the last 64 KiB + 22 bytes.
            const size_t minOffset = zipSize > 65557 ? zipSize - 65557 : 0;
            size_t eocd = std::string::npos;
            for (size_t i = zipSize - 22; ; --i)
            {
                if (Detail::ReadLe32(zipData + i) == 0x06054B50u)
                {
                    eocd = i;
                    break;
                }
                if (i == minOffset)
                    break;
            }
            if (eocd == std::string::npos)
            {
                error = "zip end-of-central-directory signature not found";
                return false;
            }

            const uint16_t entryCount = Detail::ReadLe16(zipData + eocd + 10);
            const uint32_t cdSize = Detail::ReadLe32(zipData + eocd + 12);
            const uint32_t cdOffset = Detail::ReadLe32(zipData + eocd + 16);
            if (static_cast<uint64_t>(cdOffset) + cdSize > zipSize)
            {
                error = "zip central directory out of bounds";
                return false;
            }

            size_t pos = cdOffset;
            for (uint16_t i = 0; i < entryCount; ++i)
            {
                if (pos + 46 > cdOffset + cdSize)
                {
                    error = "zip central directory entry truncated";
                    return false;
                }
                if (Detail::ReadLe32(zipData + pos) != 0x02014B50u)
                {
                    error = "invalid zip central directory header";
                    return false;
                }
                const uint16_t method = Detail::ReadLe16(zipData + pos + 10);
                const uint32_t expectedCrc = Detail::ReadLe32(zipData + pos + 16);
                const uint32_t compSize = Detail::ReadLe32(zipData + pos + 20);
                const uint32_t uncompSize = Detail::ReadLe32(zipData + pos + 24);
                const uint16_t nameLen = Detail::ReadLe16(zipData + pos + 28);
                const uint16_t extraLen = Detail::ReadLe16(zipData + pos + 30);
                const uint16_t commentLen = Detail::ReadLe16(zipData + pos + 32);
                const uint32_t localOffset = Detail::ReadLe32(zipData + pos + 42);

                if (pos + 46 + nameLen + extraLen + commentLen > cdOffset + cdSize)
                {
                    error = "zip central directory variable fields out of bounds";
                    return false;
                }
                const std::string_view name(reinterpret_cast<const char*>(zipData + pos + 46), nameLen);
                pos += 46u + nameLen + extraLen + commentLen;

                // Match basename (handles both "steamcmd.exe" and "dir/steamcmd.exe").
                const size_t slash = name.find_last_of("/\\");
                const std::string_view base = slash == std::string_view::npos ? name : name.substr(slash + 1);
                if (!Detail::EqualsAsciiCaseInsensitive(base, targetFilename))
                    continue;

                if (uncompSize > maxOutBytes)
                {
                    error = "zip entry exceeds maximum allowed size";
                    return false;
                }
                if (static_cast<uint64_t>(localOffset) + 30 > zipSize ||
                    Detail::ReadLe32(zipData + localOffset) != 0x04034B50u)
                {
                    error = "zip local file header is invalid";
                    return false;
                }
                const uint16_t localNameLen = Detail::ReadLe16(zipData + localOffset + 26);
                const uint16_t localExtraLen = Detail::ReadLe16(zipData + localOffset + 28);
                const uint64_t dataOffset = static_cast<uint64_t>(localOffset) + 30u + localNameLen + localExtraLen;
                if (dataOffset + compSize > zipSize)
                {
                    error = "zip entry data out of bounds";
                    return false;
                }

                const uint8_t* compData = zipData + dataOffset;
                if (method == 0)
                {
                    if (compSize != uncompSize)
                    {
                        error = "stored zip entry size mismatch";
                        return false;
                    }
                    outBytes.assign(compData, compData + compSize);
                }
                else if (method == 8)
                {
                    outBytes.reserve(uncompSize);
                    if (!Detail::InflateRaw(compData, compSize, maxOutBytes, outBytes))
                    {
                        outBytes.clear();
                        error = "deflate decompression failed";
                        return false;
                    }
                    if (outBytes.size() != uncompSize)
                    {
                        outBytes.clear();
                        error = "decompressed size mismatch";
                        return false;
                    }
                }
                else
                {
                    error = "unsupported zip compression method";
                    return false;
                }

                const uint32_t actualCrc = Detail::ComputeCrc32(outBytes.data(), outBytes.size());
                if (actualCrc != expectedCrc)
                {
                    outBytes.clear();
                    error = "zip entry CRC32 verification failed";
                    return false;
                }
                return true;
            }

            error = "target file not found in zip archive";
            return false;
        }
    }
}
