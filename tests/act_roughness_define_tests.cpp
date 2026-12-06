// Unit tests for the [DX11Enhanced] ActRoughness compile-time define.
#include "act_roughness_define.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace BZROpenShim::ActRoughnessDefine;

namespace
{
    struct Macro
    {
        const char* Name;
        const char* Definition;
    };

    int g_Failures = 0;

    void Check(bool condition, const char* what)
    {
        if (!condition)
        {
            std::fprintf(stderr, "FAIL: %s\n", what);
            ++g_Failures;
        }
    }

    size_t Count(const Macro* m)
    {
        size_t n = 0;
        while (m && m[n].Name)
            ++n;
        return n;
    }

    bool Has(const Macro* m, const char* name, const char* value)
    {
        for (; m && m->Name; ++m)
            if (std::strcmp(m->Name, name) == 0)
                return std::strcmp(m->Definition, value) == 0;
        return false;
    }
}

int main()
{
    const std::string base = "#if OSE_ACT_ROUGHNESS\nfloat x;\n#endif\n";
    const std::string other = "float4 main() : SV_Target { return 0; }";
    const Macro callerDefines[] = { { "ACT_MAP_ENABLED", "1" }, { "IBL_ENABLED", "1" }, { nullptr, nullptr } };
    std::vector<Macro> storage;

    // A shader that never mentions the macro keeps the caller's exact list.
    Check(WithMacro(callerDefines, other.data(), other.size(), storage) == callerDefines,
          "unrelated shader keeps the caller's define list");
    Check(WithMacro<Macro>(nullptr, other.data(), other.size(), storage) == nullptr,
          "unrelated shader with no defines stays null");

    // The base shader gets the caller's defines plus the macro, terminated.
    const Macro* out = WithMacro(callerDefines, base.data(), base.size(), storage);
    Check(out != callerDefines, "base shader gets a new define list");
    Check(Count(out) == 3, "caller's two defines plus one");
    Check(Has(out, "ACT_MAP_ENABLED", "1") && Has(out, "IBL_ENABLED", "1"), "caller's defines kept");
    Check(Has(out, kMacroName, "1"), "OSE_ACT_ROUGHNESS=1 appended");

    // No caller defines at all.
    out = WithMacro<Macro>(nullptr, base.data(), base.size(), storage);
    Check(Count(out) == 1 && Has(out, kMacroName, "1"), "null define list becomes just the macro");

    // A program that sets the macro itself keeps its own value.
    const Macro own[] = { { "OSE_ACT_ROUGHNESS", "0" }, { nullptr, nullptr } };
    Check(WithMacro(own, base.data(), base.size(), storage) == own, "explicit program value wins");

    // The scan respects the given size and a null source.
    Check(!SourceMentionsMacro(base.data(), 8), "match past size is ignored");
    Check(!SourceMentionsMacro(nullptr, 100), "null source mentions nothing");
    Check(SourceMentionsMacro("xxOSE_ACT_ROUGHNESS", 19), "match at the very end");

    if (g_Failures == 0)
        std::printf("act_roughness_define_tests: all passed\n");
    return g_Failures == 0 ? 0 : 1;
}
