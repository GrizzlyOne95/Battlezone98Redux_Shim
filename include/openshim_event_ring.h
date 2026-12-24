// openshim_event_ring.h -- the fixed-size queue behind openshim_events.cpp.
// Free of Windows and engine dependencies so
// tests/openshim_event_ring_tests.cpp can pin the drop policy. Not locked:
// the owner holds its own lock around every call.
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>

namespace BZROpenShim
{
    // Capacity is fixed at compile time so the dispatch ring never allocates.
    // A multiplayer map load queues about 440 events before the first drain.
    inline constexpr size_t kInProcessEventQueueCapacity = 1024;
    // SimDamage and SimDamageApplied stop here; the rest is kept for session,
    // kill and lifecycle events.
    inline constexpr size_t kInProcessDamageEventLimit = 768;

    // Oldest first. A full queue drops the newest record: dropping the oldest
    // would let a burst erase the session transition a sink needs.
    //
    // Burst records (per-hit damage) may only fill the first BurstLimit
    // entries. A map load publishes hundreds of them before the first drain,
    // and without the reserve the session start that follows is the one lost
    // (#1778).
    template <typename Record, size_t Capacity, size_t BurstLimit>
    class EventRing
    {
        static_assert(BurstLimit < Capacity, "lifecycle records need reserved entries");

    public:
        bool Push(const Record& record, bool burst) noexcept
        {
            if (m_count >= (burst ? BurstLimit : Capacity))
                return false;
            m_records[(m_head + m_count) % Capacity] = record;
            ++m_count;
            return true;
        }

        bool Pop(Record& out) noexcept
        {
            if (m_count == 0)
                return false;
            out = m_records[m_head];
            m_head = (m_head + 1) % Capacity;
            --m_count;
            return true;
        }

        void Clear() noexcept
        {
            m_head = 0;
            m_count = 0;
        }

        size_t Size() const noexcept { return m_count; }

    private:
        Record m_records[Capacity] = {};
        size_t m_head = 0;  // next record to read
        size_t m_count = 0; // live records
    };
}
