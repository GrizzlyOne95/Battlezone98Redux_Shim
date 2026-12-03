#include "campaign_reset_policy.h"
#include "test_check.h"

using namespace BZROpenShim::CampaignResetPolicy;
using OpenShimTest::Check;

int main()
{
    const StockCampaign* usa = FindByScreenId(0x07);
    Check(usa && KeyEquals(*usa, "usa", 3), "0x07 is Stars and Stripes (usa)");
    Check(FindByScreenId(0x08) && KeyEquals(*FindByScreenId(0x08), "ussr", 4), "0x08 is ussr");
    Check(FindByScreenId(0x09) && KeyEquals(*FindByScreenId(0x09), "training", 8), "0x09 is training");
    Check(FindByScreenId(0x21) && KeyEquals(*FindByScreenId(0x21), "blackdogs", 9), "0x21 is blackdogs");
    Check(FindByScreenId(0x22) && KeyEquals(*FindByScreenId(0x22), "chinese", 7), "0x22 is chinese");
    Check(FindByScreenId(0x25) == nullptr, "custom campaigns (0x25) are not stock");
    Check(FindByScreenId(0x18) == nullptr, "archive screens are not campaign screens");
    Check(!KeyEquals(*usa, "usax", 4), "longer key does not match");
    Check(!KeyEquals(*usa, "us", 2), "shorter key does not match");
    Check(!KeyEquals(*usa, nullptr, 0), "null key does not match");

    Check(!HasProgress({ 0, 0 }), "fresh campaign: nothing to reset");
    Check(HasProgress({ 0, 5 }), "restarted campaign can still be erased");
    Check(HasProgress({ 16, 17 }), "finished Stars and Stripes has progress");
    Check(!HasProgress({ -1, 3 }), "negative record is left alone");
    Check(CanRestart({ 16, 17 }), "finished campaign can restart");
    Check(!CanRestart({ 0, 17 }), "already on mission 1: restart does nothing");

    const Progress restarted = Apply({ 16, 17 }, Mode::Restart);
    Check(restarted.current == 0 && restarted.furthest == 17, "restart keeps the Archive");
    const Progress raised = Apply({ 6, 4 }, Mode::Restart);
    Check(raised.current == 0 && raised.furthest == 6, "restart keeps furthest >= the mission reached");
    const Progress erased = Apply({ 16, 17 }, Mode::Erase);
    Check(erased.current == 0 && erased.furthest == 0, "erase clears both");

    Check(EngineStringHeaderPlausible(3, 15, 32), "short inline string");
    Check(EngineStringIsInline(15), "capacity 15 is inline");
    Check(!EngineStringIsInline(31), "capacity 31 is on the heap");
    Check(!EngineStringHeaderPlausible(3, 2, 32), "capacity below the inline buffer is garbage");
    Check(!EngineStringHeaderPlausible(20, 15, 32), "size above capacity is garbage");
    Check(!EngineStringHeaderPlausible(40, 47, 32), "size above the cap is refused");
    return OpenShimTest::ExitCode();
}
