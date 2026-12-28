// Decision-logic tests for the turret attack and Armory launch crash guards.
#include "ai_order_guards_policy.h"
#include "test_check.h"

using OpenShimTest::Check;
using namespace BZROpenShim::AiOrderGuards;

int main()
{
    for (uint32_t command = 10; command <= 14; ++command)
        Check(IsArmoryLaunchOrder(command), "10 to 14 launch");
    Check(!IsArmoryLaunchOrder(0) && !IsArmoryLaunchOrder(9) && !IsArmoryLaunchOrder(15) && !IsArmoryLaunchOrder(0x15),
          "no other order does");

    Check(!HasLaunchPoint(false, 0), "an order without a path has no point");
    Check(!HasLaunchPoint(true, 1), "one point is the start only");
    Check(HasLaunchPoint(true, 2) && HasLaunchPoint(true, 5), "two or more give a place");
    Check(!HasLaunchPoint(true, -1), "a broken count is refused");
    return OpenShimTest::ExitCode();
}
