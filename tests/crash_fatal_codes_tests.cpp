#include "crash_fatal_codes.h"

#include "test_check.h"

namespace
{
    using BZROpenShim::CrashFatalCodes::IsFaultCode;
    using BZROpenShim::CrashFatalCodes::IsProcessEndingCode;

    // The seven codes the first-chance logger always reported.
    void TestFaultCodesUnchanged()
    {
        CHECK(IsFaultCode(0xC0000005u));
        CHECK(IsFaultCode(0xC000001Du));
        CHECK(IsFaultCode(0xC0000096u));
        CHECK(IsFaultCode(0xC00000FDu));
        CHECK(IsFaultCode(0xC0000094u));
        CHECK(IsFaultCode(0xC000008Cu));
        CHECK(IsFaultCode(0x80000002u));
    }

    // Proton dispatches __fastfail as 0xC0000409 through the vectored
    // handlers; it used to be dropped as an unknown code.
    void TestFailFastCodesEndTheProcess()
    {
        CHECK(IsProcessEndingCode(0xC0000409u));
        CHECK(IsProcessEndingCode(0xC0000374u));
        CHECK(IsProcessEndingCode(0xC0000602u));
        CHECK(IsProcessEndingCode(0xC0000420u));
        CHECK(IsProcessEndingCode(0xC0000025u));
        CHECK(IsProcessEndingCode(0xC0000026u));
    }

    void TestListsDoNotOverlap()
    {
        const unsigned codes[] = {0xC0000005u, 0xC000001Du, 0xC0000096u, 0xC00000FDu, 0xC0000094u,
                                  0xC000008Cu, 0x80000002u, 0xC0000409u, 0xC0000374u, 0xC0000602u,
                                  0xC0000420u, 0xC0000025u, 0xC0000026u};
        for (unsigned code : codes)
            CHECK(!(IsFaultCode(code) && IsProcessEndingCode(code)));
    }

    // Survivable codes stay out of both lists: C++ throws (the engine and
    // Ogre catch their own), guard pages, breakpoints, CRT exit codes.
    void TestSurvivableCodesAreIgnored()
    {
        const unsigned codes[] = {0xE06D7363u, 0x80000001u, 0x80000003u, 0x40010006u,
                                  0x406D1388u, 0x40000015u, 0xC0000417u, 0u};
        for (unsigned code : codes)
        {
            CHECK(!IsFaultCode(code));
            CHECK(!IsProcessEndingCode(code));
        }
    }
}

int main()
{
    TestFaultCodesUnchanged();
    TestFailFastCodesEndTheProcess();
    TestListsDoNotOverlap();
    TestSurvivableCodesAreIgnored();
    return OpenShimTest::ExitCode();
}
