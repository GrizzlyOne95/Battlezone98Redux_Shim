// Unit tests for the DXBC cache key and entry header.
#include "dxbc_cache_policy.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace BZROpenShim::DxbcCachePolicy;

static int g_Failures = 0;

static void Check(bool condition, const char* what)
{
    if (!condition)
    {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_Failures;
    }
}

static uint64_t Key(const std::string& src, const char* entry, const char* target,
                    uint32_t f1, uint32_t f2)
{
    return ComputeKey(src.data(), src.size(), entry, target, f1, f2);
}

// A minimal valid DXBC payload: fourcc + total size at offset 24.
static std::vector<unsigned char> FakeDxbc(size_t n, unsigned char fill)
{
    std::vector<unsigned char> b(n, fill);
    std::memcpy(b.data(), "DXBC", 4);
    const uint32_t total = static_cast<uint32_t>(n);
    std::memcpy(b.data() + 24, &total, 4);
    return b;
}

static void AppendU32(std::vector<unsigned char>& v, uint32_t x)
{
    const auto* p = reinterpret_cast<const unsigned char*>(&x);
    v.insert(v.end(), p, p + 4);
}

static std::vector<unsigned char> Pack(const std::vector<std::pair<uint64_t, std::vector<unsigned char>>>& entries)
{
    std::vector<unsigned char> v(kSeedMagic, kSeedMagic + 8);
    AppendU32(v, kSeedVersion);
    AppendU32(v, static_cast<uint32_t>(entries.size()));
    for (const auto& e : entries)
    {
        const EntryHeader h = MakeHeader(e.first, 100, e.second.data(), e.second.size());
        AppendU32(v, static_cast<uint32_t>(sizeof(h) + e.second.size()));
        const auto* hp = reinterpret_cast<const unsigned char*>(&h);
        v.insert(v.end(), hp, hp + sizeof(h));
        v.insert(v.end(), e.second.begin(), e.second.end());
    }
    return v;
}

static void TestPortableText()
{
    const auto text = [](const std::string& dir) {
        return "#line 1 \"" + dir + "ui-sm4.hlsl\"\nfloat4 a;\n\n#line 7 \"" + dir + "lib\\\\common.hlsl\"\r\nfloat b = 1/2;";
    };
    const auto portable = [](const std::string& s) { return PortableText(s.data(), s.size()); };
    const std::string want = "#line 1 \"ui-sm4.hlsl\"\nfloat4 a;\n\n#line 7 \"common.hlsl\"\r\nfloat b = 1/2;";
    Check(portable(text("C:\\\\Program Files (x86)\\\\Steam\\\\steamapps\\\\common\\\\Battlezone 98 Redux\\\\")) == want, "Steam folder removed");
    Check(portable(text("C:\\\\GOG Galaxy\\\\Games\\\\Battlezone 98 Redux\\\\")) == want, "GOG folder gives the same text");
    Check(portable(text("Z:/home/deck/")) == want, "forward slashes");
    Check(portable(want) == want, "no folder, no change");

    for (const std::string& same : { std::string(), std::string("#line 3\nx"), std::string("#line 1 \"\"\nx"),
                                     std::string("float a; // \"c:\\x\"\n"), std::string("#line 1 \"unterminated"),
                                     std::string("a\0b\n", 4) })
        Check(portable(same) == same, "text without a folder name is unchanged");
    Check(portable("#line 1 \"a\\x.hlsl\"\nA") != portable("#line 1 \"a\\x.hlsl\"\nB"), "code still counts");
    Check(portable("#line 1 \"a\\x.hlsl\"\nA") != portable("#line 1 \"a\\y.hlsl\"\nA"), "file name still counts");
}

static void TestSeedPack()
{
    const auto a = FakeDxbc(40, 1), b = FakeDxbc(64, 2);
    std::vector<unsigned char> pack = Pack({ { 5, a }, { 9, b } });
    std::vector<SeedRecord> index;
    Check(IndexSeedPack(pack.data(), pack.size(), index) && index.size() == 2, "seed pack indexes");
    const SeedRecord* r = FindSeed(index, 9);
    size_t off = 0, size = 0;
    Check(r && ValidateEntry(pack.data() + r->offset, r->size, 9, 100, &off, &size) && size == b.size() &&
              std::memcmp(pack.data() + r->offset + off, b.data(), b.size()) == 0,
          "seed lookup returns its blob");
    Check(!FindSeed(index, 7) && !FindSeed(index, 1) && !FindSeed(index, 10), "absent keys miss");
    Check(!ValidateEntry(pack.data() + r->offset, r->size, 9, 99, &off, &size), "preprocessed length still checked");

    Check(IndexSeedPack(Pack({}).data(), 16, index) && index.empty(), "empty pack");
    std::vector<unsigned char> bad = Pack({ { 9, b }, { 5, a } });
    Check(!IndexSeedPack(bad.data(), bad.size(), index) && index.empty(), "unsorted rejected");
    bad = Pack({ { 5, a }, { 5, b } });
    Check(!IndexSeedPack(bad.data(), bad.size(), index), "duplicate rejected");
    bad = pack;
    bad.push_back(0);
    Check(!IndexSeedPack(bad.data(), bad.size(), index), "trailing byte rejected");
    Check(!IndexSeedPack(pack.data(), pack.size() - 1, index), "truncated rejected");
    bad = pack;
    bad[0] = 'X';
    Check(!IndexSeedPack(bad.data(), bad.size(), index), "bad magic rejected");
    bad = pack;
    bad[8] = 2;
    Check(!IndexSeedPack(bad.data(), bad.size(), index), "other version rejected");
    bad = pack;
    bad[12] = 0xFF; bad[13] = 0xFF; bad[14] = 0xFF; bad[15] = 0xFF;
    Check(!IndexSeedPack(bad.data(), bad.size(), index), "absurd count rejected");
    Check(!IndexSeedPack(nullptr, 0, index), "null pack");
}

// Invalidation is per shader: the key covers one program's expanded source
// (its own text plus whatever it #includes, with defines applied), so editing
// one file re-keys only the programs that expand it. A shared include re-keys
// every includer; an unrelated program keeps its key and its seed-pack entry.
static void TestPerShaderInvalidation()
{
    const std::string include_v1 = "float3 react(float3 c) { return c; }\n";
    const std::string include_v2 = "float3 react(float3 c) { return c * 0.5; }\n";
    const std::string terrain = "float4 terrain_fragment() : COLOR { return 1; }\n";
    const std::string sky = "float4 sky_fragment() : COLOR { return 0; }\n";

    const uint64_t terrainV1 = Key(include_v1 + terrain, "terrain_fragment", "ps_4_0", 0, 0);
    const uint64_t terrainV2 = Key(include_v2 + terrain, "terrain_fragment", "ps_4_0", 0, 0);
    const uint64_t skyBefore = Key(sky, "sky_fragment", "ps_4_0", 0, 0);
    const uint64_t skyAfter = Key(sky, "sky_fragment", "ps_4_0", 0, 0);
    Check(terrainV1 != terrainV2, "edited include re-keys its includer");
    Check(skyBefore == skyAfter, "program not expanding the edit keeps its key");

    // A variant whose #if branch dropped the edited code preprocesses to the
    // same text, so it keeps its key too.
    const uint64_t variantA = Key(terrain, "terrain_fragment", "ps_4_0", 0, 0);
    Check(variantA == Key(terrain, "terrain_fragment", "ps_4_0", 0, 0), "inactive branch edit keeps key");

    // Seed entry for the unchanged program still hits; the edited one misses.
    const auto blob = FakeDxbc(48, 3);
    const uint64_t lo = skyBefore < terrainV1 ? skyBefore : terrainV1;
    const uint64_t hi = skyBefore < terrainV1 ? terrainV1 : skyBefore;
    std::vector<unsigned char> pack = Pack({ { lo, blob }, { hi, blob } });
    std::vector<SeedRecord> index;
    Check(IndexSeedPack(pack.data(), pack.size(), index), "seed pack for invalidation test");
    Check(FindSeed(index, skyAfter) != nullptr, "unchanged program still hits the seed");
    Check(FindSeed(index, terrainV2) == nullptr, "edited program misses the seed");
}

int main()
{
    TestPerShaderInvalidation();
    const uint64_t base = Key("float4 main() { return 0; }", "main", "ps_3_0", 1, 2);
    Check(base == Key("float4 main() { return 0; }", "main", "ps_3_0", 1, 2), "same inputs same key");
    Check(base != Key("float4 main() { return 1; }", "main", "ps_3_0", 1, 2), "source differs");
    Check(base != Key("float4 main() { return 0; }", "main2", "ps_3_0", 1, 2), "entry differs");
    Check(base != Key("float4 main() { return 0; }", "main", "ps_4_0", 1, 2), "target differs");
    Check(base != Key("float4 main() { return 0; }", "main", "ps_3_0", 3, 2), "flags1 differs");
    Check(base != Key("float4 main() { return 0; }", "main", "ps_3_0", 1, 4), "flags2 differs");
    Check(Key("ab", "c", "d", 0, 0) != Key("a", "bc", "d", 0, 0), "field boundaries matter");
    Check(Key("x", nullptr, "t", 0, 0) != Key("x", "", "t", 0, 0), "null entry differs from empty");

    char hex[17];
    HexName(0x0123456789abcdefull, hex);
    Check(std::strcmp(hex, "0123456789abcdef") == 0, "hex name");

    std::string blob(64, 'x');
    std::memcpy(&blob[0], "DXBC", 4);
    const uint32_t total = static_cast<uint32_t>(blob.size());
    std::memcpy(&blob[24], &total, sizeof(total));
    const size_t pre = 27;
    std::vector<unsigned char> file(sizeof(EntryHeader) + blob.size());
    const EntryHeader h = MakeHeader(base, pre, blob.data(), blob.size());
    std::memcpy(file.data(), &h, sizeof(h));
    std::memcpy(file.data() + sizeof(h), blob.data(), blob.size());

    size_t off = 0, size = 0;
    Check(ValidateEntry(file.data(), file.size(), base, pre, &off, &size), "round trip valid");
    Check(off == sizeof(EntryHeader) && size == blob.size(), "round trip offsets");
    Check(!ValidateEntry(file.data(), file.size(), base + 1, pre, &off, &size), "wrong key rejected");
    Check(!ValidateEntry(file.data(), file.size(), base, pre + 1, &off, &size), "wrong preprocessed length rejected");
    Check(!ValidateEntry(file.data(), file.size() - 1, base, pre, &off, &size), "truncated blob rejected");
    Check(!ValidateEntry(file.data(), sizeof(EntryHeader) - 1, base, pre, &off, &size), "truncated header rejected");
    Check(!ValidateEntry(file.data(), 0, base, pre, &off, &size), "empty rejected");
    Check(!ValidateEntry(nullptr, 100, base, pre, &off, &size), "null rejected");

    auto corrupt = file;
    corrupt[0] ^= 0xFF;
    Check(!ValidateEntry(corrupt.data(), corrupt.size(), base, pre, &off, &size), "bad magic rejected");
    corrupt = file;
    corrupt[4] ^= 0xFF;
    Check(!ValidateEntry(corrupt.data(), corrupt.size(), base, pre, &off, &size), "bad version rejected");
    auto grown = file;
    grown.push_back(0);
    Check(!ValidateEntry(grown.data(), grown.size(), base, pre, &off, &size), "trailing bytes rejected");

    corrupt = file;
    corrupt[sizeof(EntryHeader) + 40] ^= 0x01;
    Check(!ValidateEntry(corrupt.data(), corrupt.size(), base, pre, &off, &size), "corrupt payload rejected");

    // Bad fourcc / bad size field, each with a hash that matches the payload.
    for (int variant = 0; variant < 2; ++variant)
    {
        std::string bad = blob;
        if (variant == 0)
            bad[0] = 'X';
        else
            bad[24] ^= 0x01;
        std::vector<unsigned char> f(sizeof(EntryHeader) + bad.size());
        const EntryHeader bh = MakeHeader(base, pre, bad.data(), bad.size());
        std::memcpy(f.data(), &bh, sizeof(bh));
        std::memcpy(f.data() + sizeof(bh), bad.data(), bad.size());
        Check(!ValidateEntry(f.data(), f.size(), base, pre, &off, &size),
              variant == 0 ? "bad fourcc rejected" : "bad dxbc size field rejected");
    }

    TestSeedPack();
    TestPortableText();

    if (g_Failures == 0)
        std::puts("dxbc_cache_policy_tests: all passed");
    return g_Failures ? 1 : 0;
}
