#include "../include/own_death_pieces_policy.h"

#include <cstdio>
#include <map>

using namespace BZROpenShim::OwnDeathPieces;

static int g_failures = 0;
#define CHECK(x) do { if (!(x)) { std::printf("FAIL %d: %s\n", __LINE__, #x); ++g_failures; } } while (0)

int main()
{
    std::map<std::string, std::string> files = {
        {"avtank", "[GameObjectClass]\r\nclassLabel = \"wingman\"\r\n[CraftClass]\r\nxplSnipe = \"xplSnipe\"\r\nxplDetonate = \"xavtanka\" // pieces\r\n"},
        {"xavtanka", "[ExplosionClass]\nclassLabel = \"quakeblast\"\n[QuakeBlastClass]\nquakeCount = 2\nquakeClass = \"avtack02\"\n"},
        {"abbarr", "[gameobjectclass]\nEXPLOSIONNAME = \"xabbarr\"\n"},
        {"xabbarr", "[ExplosionClass]\nclassLabel=\"QuakeBlast\"\n[QuakeBlastClass]\nquakeCount=6\nquakeClass=\"abbrck02\"\n"},
        {"avtack02", "[OrdnanceClass]\nclassLabel = \"spraybomb\" //\"rocket\"\n"},
        {"abbrck02", "[OrdnanceClass]\nclassLabel = \"grenade\"\n"},
        {"mammoth", "[GameObjectClass]\nexplosionName = \"xbmbxpl\"\n"},
        {"xbmbxpl", "[ExplosionClass]\nclassLabel = \"quakeblast\"\n[QuakeBlastClass]\nquakeCount = 12\nquakeClass = \"dayquake\"\n"},
        {"dayquake", "[OrdnanceClass]\nclassLabel = \"seismic\"\nshotGeometry = NULL\n"},
        {"stock", "[GameObjectClass]\nexplosionName = \"xbldxpl\"\n[CraftClass]\n"},
        {"xbldxpl", "[ExplosionClass]\nclassLabel = \"explosion\"\n"},
        {"shake", "[GameObjectClass]\nexplosionName = \"xshake\"\n"},
        {"xshake", "[ExplosionClass]\nclassLabel = \"quakeblast\"\n[QuakeBlastClass]\nquakeCount = 0\nquakeClass = NULL\n"},
        {"nullx", "[CraftClass]\nxplDetonate = NULL\n"},
        {"gone", "[CraftClass]\nxplDetonate = \"missing\"\n"},
        {"wrongsec", "[HoverCraftClass]\nxplDetonate = \"xavtanka\"\n"},
        {"comment", "[CraftClass]\n//xplDetonate = \"xavtanka\"\n"},
    };
    const auto read = [&](const std::string& name, std::string& out) {
        const auto it = files.find(name);
        if (it == files.end())
            return false;
        out = it->second;
        return true;
    };
    CHECK(UnitThrowsPieces("avtank", read));
    CHECK(UnitThrowsPieces("abbarr", read));
    for (const char* name : {"stock", "mammoth", "shake", "nullx", "gone", "wrongsec", "comment", "nofile", ""})
        CHECK(!UnitThrowsPieces(name, read));
    CHECK(Value("[A]\nk = \"v w\" // c\n", "a", "K") == "v w");
    CHECK(Value("[A\nk=1", "A", "k") == "1" || Value("[A\nk=1", "A", "k").empty());
    CHECK(Value("", "A", "k").empty());
    std::printf(g_failures ? "FAILED\n" : "ok\n");
    return g_failures ? 1 : 0;
}
