#include "lobby_openshim_marker.h"

#include <cstdio>
#include <cstring>
#include "test_check.h"

namespace
{
    using namespace BZROpenShim::LobbyMarker;

    void TestValueRoundTrips()
    {
        char text[9] = {};
        FormatValue(0x0123ABCDu, text, sizeof(text));
        CHECK(std::strcmp(text, "0123ABCD") == 0);
        uint32_t back = 0;
        CHECK(ParseValue(text, std::strlen(text), back));
        CHECK(back == 0x0123ABCDu);
        CHECK(ParseValue("deadbeef", 8, back) && back == 0xDEADBEEFu);
    }

    void TestFormatRespectsCapacity()
    {
        char small[4] = { 'x', 'x', 'x', 'x' };
        FormatValue(0xFFFFFFFFu, small, sizeof(small));
        CHECK(std::strcmp(small, "FFF") == 0);
        FormatValue(1, nullptr, 9);  // no crash
    }

    void TestRejectsOtherValues()
    {
        uint32_t v = 0;
        CHECK(!ParseValue("", 0, v));
        CHECK(!ParseValue("1234567", 7, v));
        CHECK(!ParseValue("123456789", 9, v));
        CHECK(!ParseValue("1234567G", 8, v));
        CHECK(!ParseValue(nullptr, 8, v));
    }

    void TestStatusAndMark()
    {
        CHECK(StatusOf("0000ABCD", 8, 0xABCDu) == Status::SameBuild);
        CHECK(StatusOf("0000ABCE", 8, 0xABCDu) == Status::OtherBuild);
        CHECK(StatusOf("", 0, 0xABCDu) == Status::None);
        CHECK(MarkFor(Status::SameBuild) == '*');
        CHECK(MarkFor(Status::OtherBuild) == '~');
        CHECK(MarkFor(Status::None) == ' ');
        CHECK(IsCurrent("0000abcd", 8, 0xABCDu));
        CHECK(!IsCurrent("0000ABCE", 8, 0xABCDu));
    }

    void TestPublishThrottle()
    {
        CHECK(!ShouldPublish(true, false, 0, 0));
        CHECK(ShouldPublish(false, false, 100, 0));
        CHECK(!ShouldPublish(false, true, 1000 + kRepublishMs - 1, 1000));
        CHECK(ShouldPublish(false, true, 1000 + kRepublishMs, 1000));
    }
}

int main()
{
    TestValueRoundTrips();
    TestFormatRespectsCapacity();
    TestRejectsOtherValues();
    TestStatusAndMark();
    TestPublishThrottle();
    if (OpenShimTest::FailureCount() == 0)
        std::printf("lobby_openshim_marker_tests: all passed\n");
    return OpenShimTest::ExitCode();
}
