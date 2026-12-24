// Store-only zip writer behind the Options "Build Troubleshooting Bundle" row:
// the archive must open in Explorer and any unzip tool, and a capped file
// must keep its newest bytes.
#include "troubleshooting_bundle.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#include "test_check.h"

namespace
{
    using BZROpenShim::Crc32Update;
    using BZROpenShim::SanitizeCommandLine;
    using BZROpenShim::SanitizeContext;
    using BZROpenShim::SanitizeLogText;
    using BZROpenShim::StoreZipWriter;

    uint32_t Get32(const std::vector<unsigned char>& b, size_t at)
    {
        return b[at] | (b[at + 1] << 8) | (b[at + 2] << 16) | (static_cast<uint32_t>(b[at + 3]) << 24);
    }
    uint16_t Get16(const std::vector<unsigned char>& b, size_t at)
    {
        return static_cast<uint16_t>(b[at] | (b[at + 1] << 8));
    }

    std::wstring TempPath(const wchar_t* name)
    {
        wchar_t dir[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, dir);
        return std::wstring(dir) + name;
    }

    std::vector<unsigned char> ReadAll(const std::wstring& path)
    {
        std::ifstream in(path, std::ios::binary);
        return std::vector<unsigned char>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }

    void TestCrcMatchesTheZipPolynomial()
    {
        CHECK(Crc32Update(0, "hello", 5) == 0x3610A686u);
        // Chunked updates equal one pass.
        CHECK(Crc32Update(Crc32Update(0, "hel", 3), "lo", 2) == 0x3610A686u);
        CHECK(Crc32Update(0, "", 0) == 0u);
    }

    void TestArchiveLayout()
    {
        const std::wstring source = TempPath(L"openshim_bundle_test_source.txt");
        const std::wstring zipPath = TempPath(L"openshim_bundle_test.zip");
        {
            std::ofstream out(source, std::ios::binary);
            out << "0123456789";
        }

        StoreZipWriter zip;
        OpenShimTest::Require(zip.Open(zipPath), "zip.Open(zipPath)");
        CHECK(zip.AddBytes("summary.txt", "hello", 5));
        uint64_t copied = 0;
        uint64_t total = 0;
        CHECK(zip.AddFile("logs/tail.txt", source, 4, copied, total));
        CHECK(copied == 4 && total == 10);
        CHECK(!zip.AddFile("missing.txt", TempPath(L"openshim_bundle_no_such_file"), 4, copied, total));
        OpenShimTest::Require(zip.Close(), "zip.Close()");

        const std::vector<unsigned char> bytes = ReadAll(zipPath);
        OpenShimTest::Require(bytes.size() > 22, "bytes.size() > 22");
        const size_t eocd = bytes.size() - 22;
        CHECK(Get32(bytes, eocd) == 0x06054B50u);
        CHECK(Get16(bytes, eocd + 10) == 2);
        const size_t directory = Get32(bytes, eocd + 16);
        CHECK(directory + Get32(bytes, eocd + 12) == eocd);

        // First entry: local header patched with the crc and size.
        CHECK(Get32(bytes, 0) == 0x04034B50u);
        CHECK(Get32(bytes, 14) == 0x3610A686u);
        CHECK(Get32(bytes, 18) == 5 && Get32(bytes, 22) == 5);
        CHECK(std::memcmp(&bytes[30], "summary.txt", 11) == 0);
        CHECK(std::memcmp(&bytes[41], "hello", 5) == 0);

        // Second entry keeps the last four bytes of the source.
        const size_t second = 46;
        CHECK(Get32(bytes, second) == 0x04034B50u);
        CHECK(Get32(bytes, second + 18) == 4);
        CHECK(Get32(bytes, second + 14) == Crc32Update(0, "6789", 4));
        CHECK(std::memcmp(&bytes[second + 30 + 13], "6789", 4) == 0);

        // Central directory points back at both local headers.
        CHECK(Get32(bytes, directory) == 0x02014B50u);
        CHECK(Get32(bytes, directory + 42) == 0);
        const size_t nextCentral = directory + 46 + 11;
        CHECK(Get32(bytes, nextCentral) == 0x02014B50u);
        CHECK(Get32(bytes, nextCentral + 42) == second);
        CHECK(Get32(bytes, nextCentral + 16) == Crc32Update(0, "6789", 4));

        DeleteFileW(source.c_str());
        DeleteFileW(zipPath.c_str());
    }

    void TestSanitizeNetworkAndVersions()
    {
        SanitizeContext ctx;
        const std::string line =
            "[2026-12-02T08:22:12.002Z] OpenShim 1.0.0.83 v1.0.0.82 sendto remote=91.222.185.219:514 "
            "local=127.0.0.1:52075 peer=[fe80::1]:52075 v6=2001:db8::1 mac=00:1A:2B:3C:4D:5E";
        const std::string out = SanitizeLogText(line, ctx);
        CHECK(out.find("91.222.185.219") == std::string::npos);
        CHECK(out.find("127.0.0.1") == std::string::npos);
        CHECK(out.find("fe80::1") == std::string::npos);
        CHECK(out.find("2001:db8::1") == std::string::npos);
        CHECK(out.find("00:1A:2B:3C:4D:5E") == std::string::npos);
        CHECK(out.find("[REDACTED_IP]:514") != std::string::npos);
        CHECK(out.find("[REDACTED_IP]:52075") != std::string::npos);
        CHECK(out.find("[REDACTED_IPV6]:52075") != std::string::npos);
        CHECK(out.find("[REDACTED_MAC]") != std::string::npos);
        // Timestamps and version strings stay readable.
        CHECK(out.find("08:22:12.002Z") != std::string::npos);
        CHECK(out.find("OpenShim 1.0.0.83") != std::string::npos);
        CHECK(out.find("v1.0.0.82") != std::string::npos);
    }

    // #1441 follow-up: the IPv6 rule must redact an address glued to a
    // "label:" and the uncompressed eight-group form, and must leave C++
    // ::-qualified names alone even when hex letters sit next to the "::".
    void TestSanitizeIpv6Boundaries()
    {
        SanitizeContext ctx;
        struct Case
        {
            const char* in;
            const char* want;
        };
        static const Case kCases[] = {
            { "ConfigFile::load failed", "ConfigFile::load failed" },
            { "GameObject::Arena", "GameObject::Arena" },
            { "std::bad_alloc thrown", "std::bad_alloc thrown" },
            { "Node::Add(x)", "Node::Add(x)" },
            { "Face::Add(x)", "Face::Add(x)" },
            { "error:Face::Add", "error:Face::Add" },
            { "Decode::f8(x)", "Decode::f8(x)" },
            { "addr:2001:db8::1", "addr:[REDACTED_IPV6]" },
            { "peer:2001:db8::5 joined", "peer:[REDACTED_IPV6] joined" },
            { "remote:fe80::1", "remote:[REDACTED_IPV6]" },
            { "IPv6 Address:fe80::1c2d", "IPv6 Address:[REDACTED_IPV6]" },
            { "host: 2001:db8::1", "host: [REDACTED_IPV6]" },
            { "ip=::1", "ip=[REDACTED_IPV6]" },
            { "from ::ffff:192.168.1.5 port", "from [REDACTED_IPV6] port" },
            { "addr=2600:1700:abcd:1234:5d3f:9a1c:22b0:77e1 ok", "addr=[REDACTED_IPV6] ok" },
            { "addr:2600:1700:abcd:1234:5d3f:9a1c:22b0:77e1 ok", "addr:[REDACTED_IPV6] ok" },
            { "file.cpp:12: note", "file.cpp:12: note" },
            { "time 08:22:12.002Z", "time 08:22:12.002Z" },
        };
        for (const Case& c : kCases)
        {
            const std::string out = SanitizeLogText(c.in, ctx);
            if (out != c.want)
                std::printf("ipv6 boundary case \"%s\" gave \"%s\"\n", c.in, out.c_str());
            CHECK(out == c.want);
        }
    }

    void TestSanitizeTokensPathsIdsAndNames()
    {
        SanitizeContext ctx;
        ctx.username = "ian";
        ctx.computerName = "WORKSTATION-99";
        ctx.extraNames = { "GrizzlyOne" };

        const std::string text =
            "path=C:\\Users\\Alice\\Games\\BZR unix=/home/bob/.local/share "
            "Authorization: Bearer tok_secret_abc \"api_key\": \"k123\" password=hunter2 "
            "email=alice@example.com steam=76561198012345678 gogid=987654 "
            "nickname=PilotBob campaign=misn03 user=ian host=WORKSTATION-99 "
            "GrizzlyOne joined name='patch_ok'";
        const std::string out = SanitizeLogText(text, ctx);
        CHECK(out.find("Alice") == std::string::npos);
        CHECK(out.find("/home/bob") == std::string::npos);
        CHECK(out.find("tok_secret_abc") == std::string::npos);
        CHECK(out.find("k123") == std::string::npos);
        CHECK(out.find("hunter2") == std::string::npos);
        CHECK(out.find("alice@example.com") == std::string::npos);
        CHECK(out.find("76561198012345678") == std::string::npos);
        CHECK(out.find("987654") == std::string::npos);
        CHECK(out.find("PilotBob") == std::string::npos);
        CHECK(out.find("WORKSTATION-99") == std::string::npos);
        CHECK(out.find("GrizzlyOne") == std::string::npos);
        CHECK(out.find("C:\\Users\\[USER]\\Games\\BZR") != std::string::npos);
        CHECK(out.find("/home/[USER]/.local/share") != std::string::npos);
        // Word-bounded replacement must not corrupt "campaign" when username is "ian",
        // and general logs keep patch name='patch_ok'.
        CHECK(out.find("campaign=misn03") != std::string::npos);
        CHECK(out.find("name='patch_ok'") != std::string::npos);

        // INI mode redacts bare name=/host= keys too.
        const std::string iniOut = SanitizeLogText("name=PilotBob\nSteamTunnelHost=relay.example.net\n", ctx, true);
        CHECK(iniOut.find("PilotBob") == std::string::npos);
        CHECK(iniOut.find("relay.example.net") == std::string::npos);
    }

    void TestSanitizeCommandLine()
    {
        SanitizeContext ctx;
        ctx.username = "Alice";
        const std::string cmd =
            "\"C:\\Users\\Alice\\BZR\\battlezone98redux.exe\" -connect 68.183.35.188:1338 "
            "-password \"my secret\" --token=abc123 -name PilotBob -windowed";
        const std::string out = SanitizeCommandLine(cmd, ctx);
        CHECK(out.find("Alice") == std::string::npos);
        CHECK(out.find("68.183.35.188") == std::string::npos);
        CHECK(out.find("my secret") == std::string::npos);
        CHECK(out.find("abc123") == std::string::npos);
        CHECK(out.find("PilotBob") == std::string::npos);
        CHECK(out.find("-windowed") != std::string::npos);
    }

    // A Windows account or player name with a space: neither word may stay.
    void TestSanitizeNamesWithSpaces()
    {
        SanitizeContext ctx;
        ctx.username = "John Smith";
        ctx.extraNames = { "Red Baron" };
        const std::string text =
            "path=C:\\Users\\John Smith\\Games\\BZR json=\"C:\\\\Users\\\\john smith\\\\x\" "
            "nickname=Red Baron, player: Red Baron joined; user=John Smith end";
        for (const bool ini : { false, true })
        {
            const std::string out = SanitizeLogText(text, ctx, ini);
            CHECK(out.find("John") == std::string::npos && out.find("john") == std::string::npos);
            CHECK(out.find("Smith") == std::string::npos && out.find("smith") == std::string::npos);
            CHECK(out.find("Red") == std::string::npos && out.find("Baron") == std::string::npos);
            CHECK(out.find("\\Games\\BZR") != std::string::npos);
        }
        const std::string cmd = SanitizeCommandLine("game.exe -name Red Baron -windowed", ctx);
        CHECK(cmd.find("Baron") == std::string::npos);
        CHECK(cmd.find("-windowed") != std::string::npos);
    }

    void TestAddSanitizedFileWritesValidZip()
    {
        const std::wstring source = TempPath(L"openshim_bundle_sanitize_src.log");
        const std::wstring zipPath = TempPath(L"openshim_bundle_sanitize.zip");
        {
            std::ofstream out(source, std::ios::binary);
            out << "old line 192.168.1.10\n";
            out << "remote=91.222.185.219:514 token=secret999\n";
        }

        SanitizeContext ctx;
        StoreZipWriter zip;
        OpenShimTest::Require(zip.Open(zipPath), "zip.Open(zipPath)");
        uint64_t copied = 0;
        uint64_t total = 0;
        CHECK(zip.AddSanitizedFile("logs/net.log", source, 1024, ctx, copied, total, false));
        CHECK(copied == total);
        OpenShimTest::Require(zip.Close(), "zip.Close()");

        const std::vector<unsigned char> bytes = ReadAll(zipPath);
        const std::string asText(bytes.begin(), bytes.end());
        CHECK(asText.find("192.168.1.10") == std::string::npos);
        CHECK(asText.find("91.222.185.219") == std::string::npos);
        CHECK(asText.find("secret999") == std::string::npos);
        CHECK(asText.find("[REDACTED_IP]:514") != std::string::npos);
        CHECK(asText.find("[REDACTED_TOKEN]") != std::string::npos);

        // Verify local header CRC and size match the sanitized payload.
        const uint32_t entrySize = Get32(bytes, 18);
        const uint32_t entryCrc = Get32(bytes, 14);
        const size_t nameLen = Get16(bytes, 26);
        OpenShimTest::Require(bytes.size() > 30 + nameLen + entrySize, "zip payload bounds");
        CHECK(entryCrc == Crc32Update(0, &bytes[30 + nameLen], entrySize));

        DeleteFileW(source.c_str());
        DeleteFileW(zipPath.c_str());
    }
}

int main()
{
    TestCrcMatchesTheZipPolynomial();
    TestArchiveLayout();
    TestSanitizeNetworkAndVersions();
    TestSanitizeIpv6Boundaries();
    TestSanitizeTokensPathsIdsAndNames();
    TestSanitizeCommandLine();
    TestSanitizeNamesWithSpaces();
    TestAddSanitizedFileWritesValidZip();
    if (OpenShimTest::FailureCount() == 0)
        std::printf("troubleshooting_bundle_tests: all passed\n");
    return OpenShimTest::ExitCode();
}
