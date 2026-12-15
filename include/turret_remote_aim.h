// turret_remote_aim.h
// Engine-independent pieces of [Fixes] TurretRemoteAim
// (src/patches/turret_remote_aim.cpp, #1524).
//
// A deployed TurretTank or Howitzer sends only health, ammo and its deploy
// state: no steer, no pitch. Two things go wrong on every other machine:
//  - Pitch: the remote copy aims level, so a continuous beam is drawn, and
//    traced, level. The owner's pitch input goes out in a 'T','P' batch.
//  - Base: the owner turns the root by the steer input, the root's children
//    back by the same angle, and the turret yaw node forward again. A remote
//    copy receives only the turned root, so its base turns with the turret.
//    The yaw the displayed root made since the last frame is measured, and
//    the children and yaw node are turned as the owner turns them.
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT

#pragma once

#include "tracked_vehicle_net.h"

#include <cmath>
#include <cstdint>
#include <cstring>

namespace BZROpenShim
{
    namespace TurretRemoteAim
    {
        namespace TN = TrackedNet;

        // 'T','P' pitch batch: the 'T','Y' layout (tracked_vehicle_net.h) under
        // its own tag, with the pitch input (-1..1) in delta and rate 0.
        constexpr uint16_t kTagPitch = 0x5054;  // 'T','P' read little-endian
        constexpr float kMaxPitch = 1.0f;
        constexpr uint64_t kMinSendIntervalMs = 66;
        constexpr uint64_t kRefreshMs = 1000;
        constexpr float kPitchThreshold = 0.0078125f;  // one step of stock's 8-bit input

        inline float ClampPitch(float pitch)
        {
            if (!std::isfinite(pitch))
                return 0.0f;
            return pitch > kMaxPitch ? kMaxPitch : pitch < -kMaxPitch ? -kMaxPitch : pitch;
        }

        inline unsigned PackPitch(const TN::TurretRecord* records, unsigned count,
                                  uint8_t (&out)[TN::kMaxPacketLen])
        {
            const unsigned len = TN::Pack(records, count, out);
            if (len)
                out[1] = 'P';
            return len;
        }

        inline TN::UnpackResult UnpackPitch(const unsigned char* buf, unsigned len, TN::TurretBatch& out)
        {
            out.count = 0;
            out.rejected = 0;
            if (!buf || len < TN::kHeaderLen || buf[0] != 'T' || buf[1] != 'P')
                return TN::UnpackResult::NotOurs;
            uint8_t copy[TN::kMaxPacketLen];
            const unsigned used = len < sizeof(copy) ? len : static_cast<unsigned>(sizeof(copy));
            std::memcpy(copy, buf, used);
            copy[1] = 'Y';
            TN::TurretBatch batch;
            const TN::UnpackResult result = TN::Unpack(copy, used, batch);
            if (result != TN::UnpackResult::Ok)
                return result;
            out.rejected = batch.rejected;
            for (unsigned i = 0; i < batch.count; ++i)
            {
                if (std::fabs(batch.records[i].delta) <= kMaxPitch)
                    out.records[out.count++] = batch.records[i];
                else
                    ++out.rejected;
            }
            return TN::UnpackResult::Ok;
        }

        inline bool ShouldSendPitch(const TN::SendState& state, float pitch, uint64_t nowMs)
        {
            if (!state.sent)
                return true;
            const uint64_t elapsed = nowMs >= state.tickMs ? nowMs - state.tickMs : 0;
            if (elapsed < kMinSendIntervalMs)
                return false;
            return elapsed >= kRefreshMs || std::fabs(pitch - state.delta) >= kPitchThreshold;
        }

        // The engine's MAT_3D: rows right, up, front, padding, double position.
        // Row vectors: a child's frame is child * parent.
        struct Mat
        {
            float m[9];
            float pad;
            double p[3];
        };
        static_assert(sizeof(Mat) == 64, "MAT_3D is 64 bytes");

        // A yaw about a frame's own up axis: rows (c,0,-s) (0,1,0) (s,0,c).
        struct Yaw
        {
            float c = 1.0f;
            float s = 0.0f;
        };

        // The yaw part Y of the turn from prev to now, where now = D * prev and
        // D is in the object's own frame. Any tilt between the two is left to
        // the root. False on bad or degenerate input.
        inline bool YawBetween(const Mat& prev, const Mat& now, Yaw& out)
        {
            const auto dot = [](const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
            const float c = dot(now.m, prev.m) + dot(now.m + 6, prev.m + 6);
            const float s = dot(now.m + 6, prev.m) - dot(now.m, prev.m + 6);
            const float len = std::sqrt(c * c + s * s);
            if (!std::isfinite(len) || len < 0.5f)
                return false;
            out.c = c / len;
            out.s = s / len;
            return true;
        }

        // node = node * inverse(yaw): a root child keeps its place in the world
        // while the root turns by yaw.
        inline void TurnChildBack(Mat& node, const Yaw& yaw)
        {
            for (int row = 0; row < 3; ++row)
            {
                float* r = node.m + row * 3;
                const float x = r[0];
                const float z = r[2];
                r[0] = x * yaw.c - z * yaw.s;
                r[2] = x * yaw.s + z * yaw.c;
            }
            const double x = node.p[0];
            const double z = node.p[2];
            node.p[0] = x * yaw.c - z * yaw.s;
            node.p[2] = x * yaw.s + z * yaw.c;
        }

        // node = yaw * node: turns the node about its own up axis, in place.
        inline void TurnForward(Mat& node, const Yaw& yaw)
        {
            for (int i = 0; i < 3; ++i)
            {
                const float right = node.m[i];
                const float front = node.m[6 + i];
                node.m[i] = yaw.c * right - yaw.s * front;
                node.m[6 + i] = yaw.s * right + yaw.c * front;
            }
        }
    }
}
