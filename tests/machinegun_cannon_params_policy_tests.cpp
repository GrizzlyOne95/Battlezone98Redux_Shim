// Tests for the MachineGun cannon-parameters rule (include/machinegun_cannon_params_policy.h).

#include "machinegun_cannon_params_policy.h"
#include "test_check.h"

#include <cstring>
#include <limits>

using namespace BZROpenShim::MachineGunCannonParamsPolicy;
using OpenShimTest::Check;

int main()
{
    // Stock machinegun: no alternate, salvo 1 -> stock MG Simulate.
    Check(!UseCannonPath(true, false, 1, 1, 0.1f), "stock MG stays stock");
    Check(!UseCannonPath(true, false, 4, 1, 0.1f), "grouped MG without shotAlternate stays stock");
    // shotAlternate with one weapon in the group changes nothing.
    Check(!UseCannonPath(true, true, 1, 1, 0.1f), "lone alternating MG stays stock");
    // Opted in.
    Check(UseCannonPath(true, true, 4, 1, 0.1f), "alternating group of 4 takes the cannon path");
    Check(UseCannonPath(true, false, 1, 3, 0.1f), "salvo takes the cannon path");
    // Multiplayer stands down.
    Check(!UseCannonPath(false, true, 4, 3, 0.1f), "MP stays stock");
    // Bad state fails closed.
    Check(!UseCannonPath(true, true, 0, 1, 0.1f), "group count 0 stays stock");
    Check(!UseCannonPath(true, true, 4, 1, 0.0f), "zero cycle time stays stock");
    Check(!UseCannonPath(true, true, 4, 0, 0.1f), "salvo 0 stays stock");
    Check(!UseCannonPath(true, false, 1, 3, -1.0f), "negative cycle stays stock");
    // Boundaries.
    const float nan = std::numeric_limits<float>::quiet_NaN();
    Check(UseCannonPath(true, true, 2, 1, 0.1f), "alternating pair is the minimal opt-in");
    Check(!UseCannonPath(true, true, 65, 1, 0.1f), "group count 65 stays stock");
    Check(!UseCannonPath(true, false, 1, 257, 0.1f), "salvo 257 stays stock");
    Check(!UseCannonPath(true, true, 4, 1, nan), "NaN cycle stays stock");

    // dryFireSound value.
    char name[kSoundNameChars];
    Check(ParseSoundName("\"click.wav\"", name) && std::strcmp(name, "click.wav") == 0, "quoted name parses");
    Check(ParseSoundName("  click.wav  ", name) && std::strcmp(name, "click.wav") == 0, "bare name parses");
    Check(ParseSoundName("123456789012345", name), "15 characters fit");
    Check(!ParseSoundName("1234567890123456", name) && name[0] == 0, "16 characters do not fit");
    Check(!ParseSoundName("", name) && !ParseSoundName("\"\"", name) && !ParseSoundName(nullptr, name),
          "empty value means no sound");
    Check(!ParseSoundName("\"dry click.wav\"", name) && name[0] == 0, "blank inside the name is rejected");

    // Dry-fire click: once per press while ammo < cost.
    bool held = false;
    Check(DryFireClick(true, true, true, 0, 5, held), "press with no ammo clicks");
    Check(!DryFireClick(true, true, true, 0, 5, held), "holding does not click again");
    Check(!DryFireClick(true, true, false, 0, 5, held) && !held, "release clears the press");
    Check(DryFireClick(true, true, true, 4, 5, held), "ammo below one shot's cost clicks");
    held = false;
    Check(!DryFireClick(true, true, true, 5, 5, held) && !held, "enough ammo fires, no click");
    Check(DryFireClick(true, true, true, 0, 5, held), "running out with the trigger held clicks once");
    held = false;
    Check(!DryFireClick(false, true, true, 0, 5, held), "MP never clicks");
    Check(!DryFireClick(true, false, true, 0, 5, held), "no dryFireSound key, no click");
    Check(!DryFireClick(true, true, true, 0, 0, held), "free weapon never clicks");
    Check(DryFireClick(true, true, true, -1, 5, held), "negative ammo counts as empty");
    return OpenShimTest::ExitCode();
}
