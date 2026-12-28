// Decision-logic tests for the hunt task dead slot guard.
#include "hunt_slot_guard_policy.h"
#include "test_check.h"

using OpenShimTest::Check;
using namespace BZROpenShim::HuntSlotGuard;

int main()
{
    // GOG Redux 2.2.301 values.
    constexpr uint32_t kAbstract = 0x00878E94;
    constexpr uint32_t kPurecall = 0x0083E98E;
    constexpr uint32_t kCraft = 0x00889F14;

    Check(IsAbstractVtable({ kAbstract, kPurecall, kPurecall, kPurecall }), "the abstract table is recognised");
    Check(!IsAbstractVtable({ 0, kPurecall, kPurecall, kPurecall }), "an unbound row is refused");
    Check(!IsAbstractVtable({ kAbstract, kPurecall, 0x00461430, kPurecall }), "a table with a real slot is refused");
    Check(!IsAbstractVtable({ kAbstract, 0, 0, 0 }), "an empty table is refused");

    Check(IsDeadTeamSlotObject(kAbstract, kAbstract), "a destroyed object is dead");
    Check(!IsDeadTeamSlotObject(kCraft, kAbstract), "a live object is kept");
    Check(!IsDeadTeamSlotObject(0, 0), "nothing is dead without the table");
    return OpenShimTest::ExitCode();
}
