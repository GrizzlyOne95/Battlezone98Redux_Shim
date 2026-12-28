// hunt_slot_guard_policy.h
// BZR Open Shim - the pure rules behind src/patches/hunt_slot_guard.cpp.
#pragma once

#include <cstdint>

namespace BZROpenShim::HuntSlotGuard
{
    // The abstract DistributedObject vtable as read from the exe. Slots 0, 1
    // and 3 are the pure virtual call thunk; anything else at that address is
    // not the table this guard was written for.
    struct AbstractVtable
    {
        uint32_t address = 0;
        uint32_t slot0 = 0;
        uint32_t slot1 = 0;
        uint32_t slot3 = 0;
    };

    inline constexpr bool IsAbstractVtable(const AbstractVtable& table)
    {
        return table.address != 0 && table.slot3 != 0 && table.slot0 == table.slot3 && table.slot1 == table.slot3;
    }

    // A team slot still points at an object whose destructor has run: its
    // DistributedObject part carries the abstract vtable. No live object does.
    inline constexpr bool IsDeadTeamSlotObject(uint32_t distributedVtable, uint32_t abstractVtable)
    {
        return abstractVtable != 0 && distributedVtable == abstractVtable;
    }
}
