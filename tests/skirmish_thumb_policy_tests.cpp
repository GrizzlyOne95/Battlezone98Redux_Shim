#include "skirmish_thumb_policy.h"
#include "test_check.h"
#include <string>

using namespace BZROpenShim::SkirmishThumbPolicy;
using OpenShimTest::Check;

int main()
{
    // Stock maps keep the mounted picture, as before.
    Check(Pick(true, true, false) == Source::Mounted, "stock map with its bmp mounted");
    Check(Pick(true, false, false) == Source::None, "stock map without a bmp hides the picture");
    Check(Pick(true, true, true) == Source::Mounted, "stock map never reads a folder copy");

    // Workshop/addon maps read their own folder, mounted or not.
    Check(Pick(false, false, true) == Source::MapFolder, "workshop map: unmounted bmp read from its folder");
    Check(Pick(false, true, true) == Source::MapFolder, "workshop map: its own file wins over a mounted name");
    Check(Pick(false, true, false) == Source::None, "workshop map never takes another pack's mounted bmp");
    Check(Pick(false, false, false) == Source::None, "workshop map without a bmp hides the picture");

    Check(BmpName("multst01") == "multst01.bmp", "stock picture name");
    Check(CopyTextureName("mymap") == "openshim_skmap_mymap.png", "copy name");
    Check(CopyTextureName("My-Map 2") == "openshim_skmap_my_map_2.png", "copy name lowercased and sanitized");
    Check(CopyTextureName("") == "openshim_skmap_map.png", "empty stem still gives a name");
    Check(CopyTextureName("a\\..\\b") == "openshim_skmap_a____b.png", "path characters cannot leave the folder");
    Check(CopyTextureName("mymap") != BmpName("mymap"), "copy never shadows the map's own bmp name");

    return OpenShimTest::ExitCode();
}
