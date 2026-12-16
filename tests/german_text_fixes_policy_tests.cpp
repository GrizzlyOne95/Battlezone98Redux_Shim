#include "german_text_fixes_policy.h"

#include <cstdio>
#include <cstring>

using namespace BZROpenShim::GermanTextFixes;

static int g_Failures = 0;
static void Check(bool ok, const char* what)
{
    if (!ok)
    {
        std::printf("FAIL: %s\n", what);
        ++g_Failures;
    }
}

int main()
{
    for (size_t i = 0; i < kFixCount; ++i)
    {
        const Fix& fix = kFixes[i];
        Check(fix.section[0] && fix.key[0] && fix.stock[0] && fix.text[0], "no empty field");
        Check(std::strcmp(fix.stock, fix.text) != 0, "every row changes the text");
        Check(Correct(i, fix.stock) == fix.text, "the stock text is corrected");
        Check(Correct(i, fix.text) == nullptr, "corrected text is left alone");
        Check(Correct(i, "a mod's own text") == nullptr, "other text is left alone");
        Check(Correct(i, nullptr) == nullptr, "no text");
        for (size_t j = i + 1; j < kFixCount; ++j)
            Check(std::strcmp(fix.section, kFixes[j].section) != 0 || std::strcmp(fix.key, kFixes[j].key) != 0,
                  "each entry appears once");
    }
    Check(Correct(kFixCount, "x") == nullptr, "index past the end");
    std::printf(g_Failures ? "german_text_fixes_policy_tests: %d failure(s)\n"
                           : "german_text_fixes_policy_tests: all checks passed\n",
                g_Failures);
    return g_Failures ? 1 : 0;
}
