#include "path_spawn_load_init.h"

#include <cstdio>
#include <cstring>
#include "test_check.h"

using OpenShimTest::Check;
using namespace BZROpenShim::PathSpawnLoad;

namespace
{
    // One guard byte after the object catches a write past its end.
    uint8_t g_Object[kObjectSize + 1];

    bool AllBytesAre(size_t from, size_t to, uint8_t value)
    {
        for (size_t i = from; i < to; ++i)
            if (g_Object[i] != value)
                return false;
        return true;
    }

    Leftover ResetWith(uint32_t state, int32_t count, size_t dirtyItemByte)
    {
        std::memset(g_Object, 0, sizeof(g_Object));
        std::memcpy(g_Object + kStateOffset, &state, sizeof(state));
        std::memcpy(g_Object + kCountOffset, &count, sizeof(count));
        if (dirtyItemByte < kItemsSize)
            g_Object[kItemsOffset + dirtyItemByte] = 1;
        return ResetDerivedState(g_Object);
    }
}

int main()
{
    std::memset(g_Object, 0xCD, sizeof(g_Object));
    const Leftover junk = ResetDerivedState(g_Object);
    Check(junk.IsJunk(), "a block full of heap junk is reported");
    Check(junk.state == 0xCDCDCDCDu, "the old state is reported");
    Check(junk.count == static_cast<int32_t>(0xCDCDCDCDu), "the old count is reported");
    Check(junk.itemBytes == kItemsSize, "every dirty item byte is counted");
    Check(AllBytesAre(0, 0x18, 0xCD), "the vtable and base fields are left alone");
    Check(AllBytesAre(0x18, 0x1150, 0), "state, items and count are zero");
    Check(g_Object[kObjectSize] == 0xCD, "nothing is written past the object");

    Check(!ResetDerivedState(g_Object).IsJunk(), "a clean object is not reported");
    Check(!ResetWith(1, 0, kItemsSize).IsJunk(), "state 1 alone is a valid value");
    Check(ResetWith(2, 0, kItemsSize).IsJunk(), "state 2 is junk");
    Check(ResetWith(0, -1, kItemsSize).IsJunk(), "a negative count is junk");
    Check(ResetWith(0, 0, 0).IsJunk(), "a dirty first item byte is junk");
    Check(ResetWith(0, 0, kItemsSize - 1).IsJunk(), "a dirty last item byte is junk");

    std::printf("path spawn load init tests: %d failure(s)\n", OpenShimTest::FailureCount());
    return OpenShimTest::ExitCode();
}
