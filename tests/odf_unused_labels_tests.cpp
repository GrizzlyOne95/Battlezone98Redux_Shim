// odf_unused_labels_tests.cpp
// Unit tests for ODF unused-label modder diagnostic policy (#1522).

#include "odf_unused_labels_policy.h"

#include <cstdio>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace
{
    int g_Failed = 0;

    void Check(bool cond, const char* expr, int line)
    {
        if (!cond)
        {
            std::fprintf(stderr, "FAIL (line %d): %s\n", line, expr);
            ++g_Failed;
        }
    }

#define CHECK(expr) Check((expr), #expr, __LINE__)

    using namespace BZROpenShim::OdfUnusedLabels;

    void TestParseOdfDocument()
    {
        const std::string odf =
            "// Header comment\r\n"
            "orphanKey = ignored\r\n"
            "[GameObjectClass]\r\n"
            "classLabel = \"avtank\" // trailing comment\r\n"
            "unitName = \"Grizzly // Tank\"\r\n"
            "unitName = \"DuplicateIgnored\"\r\n"
            "\r\n"
            "[OrdnanceClass]\r\n"
            "bounceRatio = 0.5\r\n"
            "bounceSound = \"x.wav\"\r\n";

        const auto doc = ParseOdfDocument(odf);
        CHECK(doc.entries.size() == 4);
        CHECK(doc.entries[0].section == "GameObjectClass");
        CHECK(doc.entries[0].label == "classLabel");
        CHECK(doc.entries[0].lineNumber == 4);
        CHECK(doc.entries[1].label == "unitName");
        CHECK(doc.entries[2].section == "OrdnanceClass");
        CHECK(doc.entries[2].label == "bounceRatio");
        CHECK(doc.entries[3].label == "bounceSound");

        CHECK(doc.parentOdfNames.size() == 1);
        CHECK(doc.parentOdfNames[0] == "avtank.odf");
    }

    void TestUnusedAndWrongSectionDetection()
    {
        const std::string odf =
            "[GameObjectClass]\n"
            "classLabel = \"bouncebomb\"\n"
            "[OrdnanceClass]\n"
            "bounceRatio = 0.7\n"
            "bounceSound = \"hit.wav\"\n"
            "[BounceBombClass]\n"
            "soundBounce = \"ok.wav\"\n";

        const auto doc = ParseOdfDocument(odf);
        auto sectionNames = BuildKnownSectionNameMap();

        std::unordered_set<uint64_t> requestedPairs;
        std::unordered_map<uint32_t, std::vector<uint32_t>> requestedByKey;
        auto record = [&](const char* sec, const char* key) {
            const uint32_t sh = HashParameterName(sec);
            const uint32_t kh = HashParameterName(key);
            requestedPairs.insert(PackSectionKey(sh, kh));
            requestedByKey[kh].push_back(sh);
        };

        record("GameObjectClass", "classLabel");
        record("OrdnanceClass", "lifeSpan");
        record("BounceBombClass", "bounceRatio"); // engine looked under BounceBombClass, not OrdnanceClass!
        record("BounceBombClass", "soundBounce");

        const auto findings = FindUnusedOdfLabels(doc, requestedPairs, requestedByKey, sectionNames);
        CHECK(findings.size() == 2);

        // First unused: bounceRatio under OrdnanceClass, requested under BounceBombClass
        CHECK(findings[0].section == "OrdnanceClass");
        CHECK(findings[0].label == "bounceRatio");
        CHECK(findings[0].requestedUnderOtherSections.size() == 1);
        CHECK(findings[0].requestedUnderOtherSections[0] == "[BounceBombClass]");
        CHECK(FormatUnusedOdfLabelFinding("test.odf", findings[0]) ==
              "test.odf:4 [OrdnanceClass] bounceRatio was never read under [OrdnanceClass] (requested under [BounceBombClass])");

        // Second unused: misspelt bounceSound under OrdnanceClass, never requested anywhere
        CHECK(findings[1].section == "OrdnanceClass");
        CHECK(findings[1].label == "bounceSound");
        CHECK(findings[1].requestedUnderOtherSections.empty());
        CHECK(FormatUnusedOdfLabelFinding("test.odf", findings[1]) ==
              "test.odf:5 [OrdnanceClass] bounceSound was never read under [OrdnanceClass]");
    }

    void TestInheritanceSuppression()
    {
        const std::string childOdf =
            "[GameObjectClass]\n"
            "classLabel = \"avtank\"\n"
            "[HoverCraftClass]\n"
            "velocForward = 25.0\n";

        const auto doc = ParseOdfDocument(childOdf);
        auto sectionNames = BuildKnownSectionNameMap();

        // Suppose velocForward was requested on the parent ODF (merged into requestedPairs).
        std::unordered_set<uint64_t> requestedPairs;
        std::unordered_map<uint32_t, std::vector<uint32_t>> requestedByKey;
        requestedPairs.insert(PackSectionKey(HashParameterName("GameObjectClass"), HashParameterName("classLabel")));
        requestedPairs.insert(PackSectionKey(HashParameterName("HoverCraftClass"), HashParameterName("velocForward")));

        const auto findings = FindUnusedOdfLabels(doc, requestedPairs, requestedByKey, sectionNames);
        CHECK(findings.empty());
    }

    void TestUnqueriedSectionSuppression()
    {
        // Build-menu preview peeks at [GameObjectClass] only; [HoverCraftClass]
        // never runs unless the craft is spawned. Keys inside an unqueried
        // section are skipped unless that exact key was requested elsewhere.
        const std::string odf =
            "[GameObjectClass]\n"
            "classLabel = \"wingman\"\n"
            "unitName = \"Scout\"\n"
            "[HoverCraftClass]\n"
            "velocForward = 30.0\n"
            "accelThrust = 20.0\n"
            "[WeaponClass]\n"
            "unitName = \"Misplaced\"\n";

        const auto doc = ParseOdfDocument(odf);
        auto sectionNames = BuildKnownSectionNameMap();

        std::unordered_set<uint64_t> requestedPairs;
        std::unordered_map<uint32_t, std::vector<uint32_t>> requestedByKey;
        auto record = [&](const char* sec, const char* key) {
            const uint32_t sh = HashParameterName(sec);
            const uint32_t kh = HashParameterName(key);
            requestedPairs.insert(PackSectionKey(sh, kh));
            requestedByKey[kh].push_back(sh);
        };

        record("GameObjectClass", "classLabel");
        record("GameObjectClass", "unitName");

        const auto findings = FindUnusedOdfLabels(doc, requestedPairs, requestedByKey, sectionNames);
        CHECK(findings.size() == 1);
        CHECK(findings[0].section == "WeaponClass");
        CHECK(findings[0].label == "unitName");
        CHECK(findings[0].requestedUnderOtherSections.size() == 1);
        CHECK(findings[0].requestedUnderOtherSections[0] == "[GameObjectClass]");
    }

    void TestRepeatedLabelCounting()
    {
        auto finding = [](const char* section, const char* label) {
            OdfUnusedLabelFinding f;
            f.section = section;
            f.label = label;
            return f;
        };
        // Twice in one ODF counts once; case does not matter, as in the engine.
        const auto counts = CountOdfsPerUnusedLabel({
            { finding("Core", "textureBlend"), finding("Spark", "textureBlend") },
            { finding("Core", "TextureBlend"), finding("GameObjectClass", "scrapCosst") },
            {},
        });
        CHECK(counts.size() == 2);
        CHECK(counts.at(HashParameterName("textureBlend")) == 2);
        CHECK(counts.at(HashParameterName("scrapCosst")) == 1);
    }
} // namespace

int main()
{
    TestParseOdfDocument();
    TestUnusedAndWrongSectionDetection();
    TestInheritanceSuppression();
    TestUnqueriedSectionSuppression();
    TestRepeatedLabelCounting();

    if (g_Failed != 0)
    {
        std::fprintf(stderr, "odf_unused_labels_tests: %d failure(s)\n", g_Failed);
        return 1;
    }
    std::printf("odf_unused_labels_tests: PASS\n");
    return 0;
}
