// Tests for the MachineGun cannon-parameters rule (include/machinegun_cannon_params_policy.h).

#include "machinegun_cannon_params_policy.h"
#include "test_check.h"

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
    // shotVariance / shotPitch alone opt in.
    Check(UseCannonPath(true, false, 1, 1, 0.1f, 0.02f, 0.0f), "shotVariance takes the cannon path");
    Check(UseCannonPath(true, false, 1, 1, 0.1f, 0.0f, 0.05f), "shotPitch takes the cannon path");
    Check(UseCannonPath(true, false, 1, 1, 0.1f, 0.0f, -0.05f), "negative shotPitch takes the cannon path");
    Check(!UseCannonPath(true, false, 1, 1, 0.1f, 0.0f, 0.0f), "zero variance and pitch stay stock");
    Check(!UseCannonPath(false, false, 1, 1, 0.1f, 0.02f, 0.0f), "MP shotVariance stays stock");
    Check(!UseCannonPath(true, false, 1, 1, 0.0f, 0.02f, 0.0f), "variance with zero cycle stays stock");
    const float nan = std::numeric_limits<float>::quiet_NaN();
    Check(!UseCannonPath(true, false, 1, 1, 0.1f, nan, nan), "NaN variance stays stock");
    // Boundaries.
    Check(UseCannonPath(true, true, 2, 1, 0.1f), "alternating pair is the minimal opt-in");
    Check(!UseCannonPath(true, true, 65, 1, 0.1f), "group count 65 stays stock");
    Check(!UseCannonPath(true, false, 1, 257, 0.1f), "salvo 257 stays stock");
    Check(!UseCannonPath(true, true, 4, 1, nan), "NaN cycle stays stock");
    return OpenShimTest::ExitCode();
}
