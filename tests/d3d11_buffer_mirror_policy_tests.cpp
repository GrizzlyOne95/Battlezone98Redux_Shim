#include "d3d11_buffer_mirror_policy.h"
#include <cstdio>

using namespace BZROpenShim::D3D11BufferMirror;

int main() {
    int failures = 0;
    const auto check = [&failures](bool ok, const char* text) {
        if (!ok) { std::fprintf(stderr, "FAIL: %s\n", text); ++failures; }
    };
    const auto same = [](UploadPlan plan, UploadKind kind, size_t offset, size_t count) {
        return plan.kind == kind && plan.offset == offset && plan.count == count;
    };

    // Ranges.
    check(RangeFits(0, 100, 100), "whole buffer fits");
    check(RangeFits(100, 0, 100), "empty range at the end fits");
    check(!RangeFits(1, 100, 100), "one byte past the end does not fit");
    check(!RangeFits(101, 0, 100), "offset past the end does not fit");
    check(!RangeFits(8, static_cast<size_t>(-4), 100), "wrapping length does not fit");

    // Default usage: the written range, with a box.
    check(same(PlanUpload(UsageDefault, LockNormal, 16, 32, 100), UploadKind::UpdateSubresource, 16, 32),
          "default + normal updates the range");
    check(same(PlanUpload(UsageDefault, LockDiscard, 0, 100, 100), UploadKind::UpdateSubresource, 0, 100),
          "default + discard updates the range");
    check(same(PlanUpload(UsageDefault, LockWriteOnly, 4, 4, 100), UploadKind::UpdateSubresource, 4, 4),
          "default + write-only updates the range");

    // Dynamic usage.
    check(same(PlanUpload(UsageDynamic, LockDiscard, 16, 32, 100), UploadKind::MapDiscard, 16, 32),
          "dynamic + discard maps discard for the range");
    check(same(PlanUpload(UsageDynamic, LockNoOverwrite, 16, 32, 100), UploadKind::MapNoOverwrite, 16, 32),
          "dynamic + no-overwrite maps no-overwrite for the range");
    check(same(PlanUpload(UsageDynamic, LockNormal, 16, 32, 100), UploadKind::MapDiscard, 0, 100),
          "dynamic + normal re-sends the whole buffer");
    check(same(PlanUpload(UsageDynamic, LockWriteOnly, 16, 32, 100), UploadKind::MapDiscard, 0, 100),
          "dynamic + write-only re-sends the whole buffer");

    // Staging usage.
    check(same(PlanUpload(UsageStaging, LockNormal, 8, 8, 100), UploadKind::MapWrite, 8, 8),
          "staging maps write for the range");

    // Nothing to send.
    check(PlanUpload(UsageDefault, LockReadOnly, 0, 100, 100).kind == UploadKind::None, "read sends nothing");
    check(PlanUpload(UsageDynamic, LockReadOnly, 0, 100, 100).kind == UploadKind::None, "dynamic read sends nothing");
    check(PlanUpload(UsageDefault, LockNormal, 0, 0, 100).kind == UploadKind::None, "empty range sends nothing");
    check(PlanUpload(UsageImmutable, LockNormal, 0, 10, 100).kind == UploadKind::None, "immutable sends nothing");
    check(PlanUpload(UsageDefault, LockNormal, 90, 20, 100).kind == UploadKind::None, "range past the end sends nothing");
    check(PlanUpload(7, LockNormal, 0, 10, 100).kind == UploadKind::None, "unknown usage sends nothing");

    // SlotAllocator: alignment, reuse, neighbor coalescing, high-water trim.
    {
        SlotAllocator alloc;
        const uint64_t a = alloc.Alloc(10);   // 0..16
        const uint64_t b = alloc.Alloc(32);   // 16..48
        const uint64_t c = alloc.Alloc(17);   // 48..80
        check(a == 0 && b == 16 && c == 48, "sequential aligned allocations");
        check(alloc.LiveBytes() == 80 && alloc.HighWater() == 80, "live/highwater after 3 allocs");

        alloc.Free(b, 32);                    // free middle [16, 48)
        check(alloc.LiveBytes() == 48 && alloc.FreeRangeCount() == 1, "middle free recorded");
        const uint64_t d = alloc.Alloc(16);   // splits [16, 48) -> [16, 32) allocated, [32, 48) free
        check(d == 16 && alloc.HighWater() == 80 && alloc.FreeRangeCount() == 1, "reused split middle slot");

        alloc.Free(d, 16);                    // coalesces with [32, 48) -> [16, 48)
        check(alloc.FreeRangeCount() == 1, "coalesced with right neighbor");
        alloc.Free(a, 10);                    // coalesces with [16, 48) -> [0, 48)
        check(alloc.FreeRangeCount() == 1, "coalesced with left+right neighbors");
        alloc.Free(c, 17);                    // coalesces [0, 48) + [48, 80) -> trimmed to highWater 0
        check(alloc.LiveBytes() == 0 && alloc.HighWater() == 0 && alloc.FreeRangeCount() == 0,
              "full free trims highWater back to 0");
    }

    return failures ? 1 : 0;
}
