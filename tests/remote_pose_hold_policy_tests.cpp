#include "remote_pose_hold_policy.h"

#include <cstdio>
#include <limits>

namespace
{
    using namespace BZROpenShim;

    int g_failures = 0;
    void check(bool ok, const char* text)
    {
        if (!ok)
        {
            std::fprintf(stderr, "FAIL: %s\n", text);
            ++g_failures;
        }
    }

    RemoteSmoothing::Transform PoseAt(double x)
    {
        RemoteSmoothing::Transform t{};
        t.m[0] = t.m[4] = t.m[8] = 1.0f;
        t.p[0] = x;
        return t;
    }
}

int main()
{
    int a = 0, b = 0;
    const void* ka = &a;
    const void* kb = &b;

    {
        // Held in the call's frame and the next one, gone the frame after.
        RemotePoseHold::Table t;
        check(t.Empty(), "a new table is empty");
        check(t.Lookup(ka, 1.0f) == nullptr, "no hold before a call");
        check(t.Set(ka, 7u, PoseAt(5.0), 1.0f), "set succeeds");
        const auto* p = t.Lookup(ka, 1.0f);
        check(p && p->p[0] == 5.0, "held in the call's frame");
        check(t.Lookup(kb, 1.0f) == nullptr, "other keys are not held");
        check(t.Lookup(ka, 1.1f) != nullptr, "held in the frame after the call");
        check(t.Lookup(ka, 1.1f) != nullptr, "repeat lookups in that frame stay held");
        check(t.Lookup(ka, 1.2f) == nullptr, "expired two frames after the call");
        check(t.Empty(), "the expired entry is removed");
    }
    {
        // Calling every frame keeps the hold; the newest pose wins.
        RemotePoseHold::Table t;
        float now = 10.0f;
        for (int i = 0; i < 100; ++i)
        {
            t.Set(ka, 7u, PoseAt(i), now);
            const auto* p = t.Lookup(ka, now);
            check(p && p->p[0] == i, "a refreshed hold returns the newest pose");
            now += 0.016f;
        }
        check(t.Count() == 1, "refreshing reuses the slot");
    }
    {
        // Script may run before or after Simulate within a frame.
        RemotePoseHold::Table t;
        t.Set(ka, 7u, PoseAt(1.0), 2.0f);
        check(t.Lookup(ka, 2.1f) != nullptr, "lookup first, then call in frame 2.1");
        t.Set(ka, 7u, PoseAt(2.0), 2.1f);
        check(t.Lookup(ka, 2.2f) != nullptr, "still held in frame 2.2");
        check(t.Lookup(ka, 2.3f) == nullptr, "expired once the calls stop");
    }
    {
        // A key never looked up (dead object) is swept by a later frame.
        RemotePoseHold::Table t;
        t.Set(ka, 7u, PoseAt(1.0), 3.0f);
        t.Set(kb, 7u, PoseAt(1.0), 3.1f);
        t.Set(kb, 7u, PoseAt(1.0), 3.2f);
        check(t.Count() == 1, "the stale key is swept when frames advance");
    }
    {
        // Time jumping back more than 1 s (load) drops everything.
        RemotePoseHold::Table t;
        t.Set(ka, 7u, PoseAt(1.0), 50.0f);
        check(t.Lookup(ka, 48.9f) == nullptr, "a jump back of more than 1 s drops holds");
        check(t.Empty(), "table empty after a large jump back");
        t.Set(ka, 7u, PoseAt(1.0), 50.0f);
        check(t.Lookup(ka, 0.5f) == nullptr, "time reset drops holds");
        check(t.Empty(), "table empty after a time reset");
        t.Set(ka, 7u, PoseAt(1.0), 50.0f);
        check(t.Lookup(ka, std::numeric_limits<float>::quiet_NaN()) == nullptr, "NaN time drops holds");
    }
    {
        // A small step back (time sync jitter) is a new frame, not a reset.
        RemotePoseHold::Table t;
        t.Set(ka, 7u, PoseAt(4.0), 20.0f);
        const auto* p = t.Lookup(ka, 19.9f);
        check(p && p->p[0] == 4.0, "a small step back keeps a freshly-set hold");
        check(t.Lookup(ka, 19.95f) == nullptr, "the step back counted as a frame, so the hold expires next frame");
        t.Set(ka, 7u, PoseAt(5.0), 30.0f);
        check(t.Lookup(ka, 29.0f) != nullptr, "a step back of exactly 1 s still keeps the hold");
    }
    {
        // The stored handle comes back with the pose; Remove drops one hold.
        RemotePoseHold::Table t;
        t.Set(ka, 0x1234u, PoseAt(1.0), 5.0f);
        t.Set(kb, 0x5678u, PoseAt(2.0), 5.0f);
        uint32_t h = 0;
        check(t.Lookup(ka, 5.0f, &h) != nullptr && h == 0x1234u, "lookup returns the stored handle");
        t.Set(ka, 0x9999u, PoseAt(1.0), 5.0f);
        check(t.Lookup(ka, 5.0f, &h) != nullptr && h == 0x9999u, "refresh replaces the stored handle");
        t.Remove(ka);
        check(t.Lookup(ka, 5.0f) == nullptr && t.Count() == 1, "Remove drops only that hold");
        check(t.Lookup(kb, 5.0f, &h) != nullptr && h == 0x5678u, "other holds survive Remove");
        t.Remove(ka);
        check(t.Count() == 1, "removing a missing key is a no-op");
    }
    {
        // Capacity and Clear.
        RemotePoseHold::Table t;
        int keys[RemotePoseHold::kCapacity + 1] = {};
        for (std::size_t i = 0; i < RemotePoseHold::kCapacity; ++i)
            check(t.Set(&keys[i], 7u, PoseAt(0.0), 1.0f), "set within capacity");
        check(!t.Set(&keys[RemotePoseHold::kCapacity], 7u, PoseAt(0.0), 1.0f), "set beyond capacity fails");
        check(t.Set(&keys[0], 7u, PoseAt(3.0), 1.0f), "refreshing an existing key works when full");
        check(t.Lookup(&keys[0], 1.1f) != nullptr, "full table still holds in the next frame");
        check(t.Set(&keys[RemotePoseHold::kCapacity], 7u, PoseAt(0.0), 1.2f), "expired slots are reused");
        check(!t.Set(nullptr, 7u, PoseAt(0.0), 1.2f), "a null key is rejected");
        t.Clear();
        check(t.Empty() && t.Lookup(&keys[0], 1.2f) == nullptr, "Clear drops every hold");
    }

    if (g_failures)
    {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("remote_pose_hold_policy_tests: OK\n");
    return 0;
}
