// remote_pose_hold_policy.h
// BZR Open Shim - table and expiry policy for OpenShimHoldRemotePose
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// A mission script on every peer can hold another player's (remote) object at
// a pose it computes itself, for example a craft riding in a moving dropship
// hold. remote_object_smoothing.cpp applies the held pose after the stock
// remote step, every frame the hold is live.
//
// Lifetime: there is no release call. A hold lasts through the frame of the
// last call and the frame after it, then expires. Frames are told apart by the
// game time (GetGameTime), which is constant within a frame; a NaN time or a
// jump back of more than kMaxBackStep seconds drops every hold, and a smaller
// step back (time sync jitter) counts as a new frame. Mission changes are
// cleared by the reset seams. Each entry keeps the object's handle so the hook
// can check the pointer still belongs to the same object. The frame counter only
// advances when the table is touched, which the hook does for every simulated
// object while any hold exists, so no extra per-frame hook is needed.
// Main thread only.

#pragma once

#include "remote_smoothing_policy.h"

#include <cstddef>
#include <cstdint>

namespace BZROpenShim
{
    namespace RemotePoseHold
    {
        constexpr std::size_t kCapacity = 32;
        // Seconds of backwards game time tolerated as an ordinary new frame.
        constexpr float kMaxBackStep = 1.0f;

        class Table
        {
        public:
            // Records or refreshes a hold. False when the table is full.
            bool Set(const void* key, uint32_t handle, const RemoteSmoothing::Transform& pose, float now)
            {
                if (!key) return false;
                Advance(now);
                Entry* slot = nullptr;
                for (Entry& e : m_Entries)
                {
                    if (e.key == key) { slot = &e; break; }
                    if (!slot && !e.key) slot = &e;
                }
                if (!slot) return false;
                if (!slot->key) ++m_Count;
                slot->key = key;
                slot->handle = handle;
                slot->pose = pose;
                slot->callFrame = m_Frame;
                return true;
            }

            // The held pose for `key` this frame, or null. Expires stale entries.
            // `handle` (optional) receives the handle stored with the hold.
            const RemoteSmoothing::Transform* Lookup(const void* key, float now, uint32_t* handle = nullptr)
            {
                if (!m_Count || !key) return nullptr;
                Advance(now);
                for (Entry& e : m_Entries)
                {
                    if (e.key != key) continue;
                    if (handle) *handle = e.handle;
                    return &e.pose;
                }
                return nullptr;
            }

            // Drops the hold for `key`, if any.
            void Remove(const void* key)
            {
                if (!key) return;
                for (Entry& e : m_Entries)
                {
                    if (e.key != key) continue;
                    e = Entry{};
                    --m_Count;
                    return;
                }
            }

            bool Empty() const { return m_Count == 0; }
            std::size_t Count() const { return m_Count; }

            void Clear()
            {
                for (Entry& e : m_Entries) e = Entry{};
                m_Count = 0;
                m_HaveTime = false;
                m_Frame = 0;
            }

        private:
            struct Entry
            {
                const void* key = nullptr;
                uint32_t handle = 0;
                RemoteSmoothing::Transform pose{};
                uint32_t callFrame = 0;
            };

            void Advance(float now)
            {
                if (!m_HaveTime)
                {
                    m_HaveTime = true;
                    m_LastTime = now;
                    return;
                }
                if (now == m_LastTime) return;
                if (now != now || now < m_LastTime - kMaxBackStep)
                {
                    // Time is not a number or jumped back more than
                    // kMaxBackStep (a load): no hold survives it. A smaller
                    // step back is time sync jitter and advances the frame.
                    for (Entry& e : m_Entries) e = Entry{};
                    m_Count = 0;
                    m_LastTime = now;
                    return;
                }
                m_LastTime = now;
                ++m_Frame;
                for (Entry& e : m_Entries)
                {
                    if (e.key && m_Frame - e.callFrame > 1)
                    {
                        e = Entry{};
                        --m_Count;
                    }
                }
            }

            Entry m_Entries[kCapacity];
            std::size_t m_Count = 0;
            uint32_t m_Frame = 0;
            float m_LastTime = 0.0f;
            bool m_HaveTime = false;
        };
    }
}
