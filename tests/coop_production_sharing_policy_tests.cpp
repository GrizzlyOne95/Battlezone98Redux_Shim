#include "coop_production_sharing_policy.h"

#include <cassert>

int main()
{
    using namespace BZROpenShim::CoopProductionSharingPolicy;

    assert(!CanActivate(false, true, true));
    assert(!CanActivate(true, false, true));
    assert(!CanActivate(true, true, false));
    assert(CanActivate(true, true, true));
    return 0;
}
