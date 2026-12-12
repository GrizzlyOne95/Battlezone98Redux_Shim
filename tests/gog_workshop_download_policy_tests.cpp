// Release builds define NDEBUG, which would compile every assert() out.
#undef NDEBUG

#include "gog_workshop_download_policy.h"

#include <cassert>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

using namespace BZROpenShim::GogWorkshopPolicy;

namespace
{
    void AppendLe16(std::vector<uint8_t>& buf, uint16_t v)
    {
        buf.push_back(static_cast<uint8_t>(v & 0xFFu));
        buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    }

    void AppendLe32(std::vector<uint8_t>& buf, uint32_t v)
    {
        buf.push_back(static_cast<uint8_t>(v & 0xFFu));
        buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
        buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
        buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
    }

    // Builds a valid single-file ZIP archive around arbitrary compressed payload bytes.
    std::vector<uint8_t> BuildSingleFileZip(const std::string& filename,
                                            uint16_t method,
                                            const std::vector<uint8_t>& payload,
                                            uint32_t uncompressedSize,
                                            uint32_t crc32)
    {
        std::vector<uint8_t> zip;
        const uint32_t localOffset = 0;

        // Local file header
        AppendLe32(zip, 0x04034B50u);
        AppendLe16(zip, 20);
        AppendLe16(zip, 0);
        AppendLe16(zip, method);
        AppendLe16(zip, 0);
        AppendLe16(zip, 0);
        AppendLe32(zip, crc32);
        AppendLe32(zip, static_cast<uint32_t>(payload.size()));
        AppendLe32(zip, uncompressedSize);
        AppendLe16(zip, static_cast<uint16_t>(filename.size()));
        AppendLe16(zip, 0);
        zip.insert(zip.end(), filename.begin(), filename.end());
        zip.insert(zip.end(), payload.begin(), payload.end());

        // Central directory header
        const uint32_t cdOffset = static_cast<uint32_t>(zip.size());
        AppendLe32(zip, 0x02014B50u);
        AppendLe16(zip, 20);
        AppendLe16(zip, 20);
        AppendLe16(zip, 0);
        AppendLe16(zip, method);
        AppendLe16(zip, 0);
        AppendLe16(zip, 0);
        AppendLe32(zip, crc32);
        AppendLe32(zip, static_cast<uint32_t>(payload.size()));
        AppendLe32(zip, uncompressedSize);
        AppendLe16(zip, static_cast<uint16_t>(filename.size()));
        AppendLe16(zip, 0);
        AppendLe16(zip, 0);
        AppendLe16(zip, 0);
        AppendLe16(zip, 0);
        AppendLe32(zip, 0);
        AppendLe32(zip, localOffset);
        zip.insert(zip.end(), filename.begin(), filename.end());
        const uint32_t cdSize = static_cast<uint32_t>(zip.size()) - cdOffset;

        // End of central directory
        AppendLe32(zip, 0x06054B50u);
        AppendLe16(zip, 0);
        AppendLe16(zip, 0);
        AppendLe16(zip, 1);
        AppendLe16(zip, 1);
        AppendLe32(zip, cdSize);
        AppendLe32(zip, cdOffset);
        AppendLe16(zip, 0);
        return zip;
    }

    void TestWorkshopIdValidation()
    {
        assert(IsValidWorkshopItemId("3686673790"));
        assert(ParseWorkshopItemId("3686673790") == 3686673790ull);
        assert(IsValidWorkshopItemId("1"));
        assert(IsValidWorkshopItemId("18446744073709551615"));

        assert(!IsValidWorkshopItemId(""));
        assert(!IsValidWorkshopItemId("0"));
        assert(!IsValidWorkshopItemId("0000"));
        assert(!IsValidWorkshopItemId("-123"));
        assert(!IsValidWorkshopItemId("123 456"));
        assert(!IsValidWorkshopItemId("123\\..\\foo"));
        assert(!IsValidWorkshopItemId("123\" +quit"));
        assert(!IsValidWorkshopItemId("18446744073709551616")); // overflow uint64_t
        assert(!IsValidWorkshopItemId("123456789012345678901")); // 21 digits
        assert(ParseWorkshopItemId("bad") == 0);
    }

    void TestCommandLineAndCooldown()
    {
        const std::wstring cmd = BuildSteamCmdCommandLine(
            L"C:\\Games\\BZR\\openshim\\tools\\steamcmd\\steamcmd.exe",
            L"C:\\Games\\BZR\\openshim\\tools\\steamcmd\\staging\\",
            "3686673790");
        assert(cmd ==
               L"\"C:\\Games\\BZR\\openshim\\tools\\steamcmd\\steamcmd.exe\" "
               L"+force_install_dir \"C:\\Games\\BZR\\openshim\\tools\\steamcmd\\staging\" "
               L"+login anonymous +workshop_download_item 301650 3686673790 +quit");

        assert(BuildSteamCmdCommandLine(L"", L"C:\\stage", "123").empty());
        assert(BuildSteamCmdCommandLine(L"C:\\steamcmd.exe", L"C:\\stage", "bad;id").empty());

        assert(!ShouldThrottleRetry(1000, 0, 300000));
        assert(ShouldThrottleRetry(1000, 500, 300000));
        assert(!ShouldThrottleRetry(300500, 500, 300000));
    }

    void TestZipStoredAndDeflateExtraction()
    {
        // 1. Stored (method 0)
        const std::string text = "MZ-fake-steamcmd-payload-1234567890";
        const std::vector<uint8_t> raw(text.begin(), text.end());
        const uint32_t crc = Detail::ComputeCrc32(raw.data(), raw.size());
        const auto storedZip = BuildSingleFileZip("STEAMCMD.EXE", 0, raw, static_cast<uint32_t>(raw.size()), crc);

        std::vector<uint8_t> out;
        std::string err;
        assert(ExtractSingleFileFromZip(storedZip.data(), storedZip.size(), "steamcmd.exe", out, err));
        assert(out == raw);

        // Corrupt CRC must fail closed.
        const auto badCrcZip = BuildSingleFileZip("steamcmd.exe", 0, raw, static_cast<uint32_t>(raw.size()), crc ^ 1u);
        assert(!ExtractSingleFileFromZip(badCrcZip.data(), badCrcZip.size(), "steamcmd.exe", out, err));
        assert(out.empty());

        // 2. Deflate (method 8, fixed Huffman) for "hello hello hello!"
        // Raw RFC 1951 deflate stream produced by zlib.compressobj(wbits=-15).compress(b"hello hello hello!") + flush()
        const std::string hello = "hello hello hello!";
        const std::vector<uint8_t> expectedHello(hello.begin(), hello.end());
        const uint32_t helloCrc = Detail::ComputeCrc32(expectedHello.data(), expectedHello.size());
        const std::vector<uint8_t> deflatedHello = {
            0xCB, 0x48, 0xCD, 0xC9, 0xC9, 0x57, 0xC8, 0x40, 0x90, 0x8A, 0x00
        };
        const auto deflateZip = BuildSingleFileZip(
            "bin/steamcmd.exe", 8, deflatedHello, static_cast<uint32_t>(expectedHello.size()), helloCrc);
        assert(ExtractSingleFileFromZip(deflateZip.data(), deflateZip.size(), "steamcmd.exe", out, err));
        assert(out == expectedHello);

        // Missing target filename must fail.
        assert(!ExtractSingleFileFromZip(deflateZip.data(), deflateZip.size(), "other.exe", out, err));
    }
}

int main()
{
    TestWorkshopIdValidation();
    TestCommandLineAndCooldown();
    TestZipStoredAndDeflateExtraction();
    std::cout << "gog_workshop_download_policy_tests: PASS\n";
    return 0;
}
