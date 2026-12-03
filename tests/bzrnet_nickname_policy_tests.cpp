#include "bzrnet_nickname_policy.h"

#include <cstdio>
#include <string>
#include "test_check.h"

namespace
{
    namespace NP = BZROpenShim::NicknamePolicy;
    using NP::EntryAction;

    void TestValidity()
    {
        CHECK(NP::IsValidNickname("GrizzlyOne95"));
        CHECK(NP::IsValidNickname("c\xC3\xA1"));           // UTF-8 kept
        CHECK(!NP::IsValidNickname(""));
        CHECK(!NP::IsValidNickname("tab\there"));
        CHECK(!NP::IsValidNickname("del\x7F"));
        CHECK(NP::IsValidNickname(std::string(NP::kCapacity - 1, 'a')));
        CHECK(!NP::IsValidNickname(std::string(NP::kCapacity, 'a')));
    }

    void TestClearKeyword()
    {
        CHECK(NP::IsClearKeyword("clear"));
        CHECK(NP::IsClearKeyword("CLEAR"));
        CHECK(!NP::IsClearKeyword(""));
        CHECK(!NP::IsClearKeyword("clearly"));
        CHECK(!NP::IsClearKeyword("reset"));
    }

    void TestEntryAction()
    {
        const char* ph = "Name: click to edit";
        // Emptying the entry while an override exists is the way back.
        CHECK(NP::DecideEntryAction("", ph, "OldName") == EntryAction::Clear);
        // Nothing to clear.
        CHECK(NP::DecideEntryAction("", ph, "") == EntryAction::None);
        CHECK(NP::DecideEntryAction(ph, ph, "") == EntryAction::None);
        CHECK(NP::DecideEntryAction("OldName", ph, "OldName") == EntryAction::None);
        CHECK(NP::DecideEntryAction("NewName", ph, "OldName") == EntryAction::Set);
        CHECK(NP::DecideEntryAction("NewName", ph, "") == EntryAction::Set);
    }

    void TestLaunchOverride()
    {
        std::string v;
        CHECK(!NP::FindLaunchNicknameOverride(nullptr, v));
        CHECK(!NP::FindLaunchNicknameOverride("", v));
        CHECK(!NP::FindLaunchNicknameOverride(
            "\"C:\\Steam\\steamapps\\common\\Battlezone 98 Redux\\battlezone98redux.exe\"", v));

        CHECK(NP::FindLaunchNicknameOverride("bz.exe /nickname=Old", v));
        CHECK(v == "Old");
        CHECK(NP::FindLaunchNicknameOverride("bz.exe -NICKNAME=Old -win", v));
        CHECK(v == "Old");
        CHECK(NP::FindLaunchNicknameOverride("bz.exe +nickname=Old,-win", v));
        CHECK(v == "Old");
        CHECK(NP::FindLaunchNicknameOverride("bz.exe\t/nickname=Old\t-win", v));
        CHECK(v == "Old");

        // Last one wins, as in the stock parser.
        CHECK(NP::FindLaunchNicknameOverride("bz.exe /nickname=A /nickname=B", v));
        CHECK(v == "B");

        // Empty value is still an override token (stock copies "").
        CHECK(NP::FindLaunchNicknameOverride("bz.exe /nickname=", v));
        CHECK(v.empty());

        // Not the key, or not an option.
        CHECK(!NP::FindLaunchNicknameOverride("bz.exe nickname=Old", v));
        CHECK(!NP::FindLaunchNicknameOverride("bz.exe /nicknames=Old", v));
        CHECK(!NP::FindLaunchNicknameOverride("bz.exe /nickname", v));
        // Quotes are not special to strtok: the token starts with a quote.
        CHECK(!NP::FindLaunchNicknameOverride("bz.exe \"/nickname=Old Name\"", v));
        // A space ends the value.
        CHECK(NP::FindLaunchNicknameOverride("bz.exe /nickname=Old Name", v));
        CHECK(v == "Old");

        // Truncated to the native buffer.
        const std::string longName(200, 'x');
        CHECK(NP::FindLaunchNicknameOverride(("bz.exe /nickname=" + longName).c_str(), v));
        CHECK(v.size() == NP::kCapacity - 1);
    }
}

int main()
{
    TestValidity();
    TestClearKeyword();
    TestEntryAction();
    TestLaunchOverride();
    if (OpenShimTest::FailureCount() == 0)
        std::printf("bzrnet_nickname_policy_tests: all passed\n");
    return OpenShimTest::ExitCode();
}
