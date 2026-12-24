// openshim_event_ring_tests.cpp -- drop policy of the in-process event queue
// (#1778): a burst of damage events must not cost a session event.
#include "openshim_event_ring.h"
#include "openshim_events.h"
#include "test_check.h"
#include <memory>

using namespace BZROpenShim;
using OpenShimTest::Check;

int main()
{
    using Ring = EventRing<uint32_t, kInProcessEventQueueCapacity, kInProcessDamageEventLimit>;
    auto ring = std::make_unique<Ring>();
    uint32_t value = 0;
    Check(!ring->Pop(value), "starts empty");

    size_t stored = 0;
    for (uint32_t i = 0; i < 5000; ++i)
        stored += ring->Push(i, true) ? 1 : 0;
    Check(stored == kInProcessDamageEventLimit, "damage stops at its limit");

    constexpr uint32_t kSession = 100000;
    Check(ring->Push(kSession, false), "session event stored after a damage burst");
    Check(!ring->Push(1, true), "damage still refused");
    for (uint32_t i = 0; i < kInProcessDamageEventLimit; ++i)
        Check(ring->Pop(value) && value == i, "damage in order, oldest kept");
    Check(ring->Pop(value) && value == kSession, "session event in order");
    Check(!ring->Pop(value) && ring->Size() == 0, "drained");

    // From a moved head, so the storage wraps.
    for (uint32_t i = 0; i < kInProcessEventQueueCapacity; ++i)
        Check(ring->Push(i, false), "lifecycle events may use every entry");
    Check(!ring->Push(1, false), "full queue drops the newest");
    for (uint32_t i = 0; i < kInProcessEventQueueCapacity; ++i)
        Check(ring->Pop(value) && value == i, "order kept across the wrap");

    ring->Push(1, false);
    ring->Clear();
    Check(ring->Size() == 0 && !ring->Pop(value), "clear empties");
    return OpenShimTest::ExitCode();
}
