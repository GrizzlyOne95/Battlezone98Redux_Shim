// music_refill_policy.h
// BZR Open Shim - decide how many music chunks the decoder may refill
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Pure decision logic for MusicRefillCatchUp (src/patches/music_refill_catchup.cpp),
// kept free of Windows types so tests/music_refill_policy_tests.cpp can run it
// on any host.
//
// Stock layout (GOG 2.2.301, CreateStreamingOgg 0x0043EC90): the music ring is
// 16 chunks of 3/16 s at the .ogg's own rate. A notification sits on the last
// byte of each chunk (chunk*i + chunk - 1). Refill (0x00416AA0) writes the one
// chunk at the write cursor and advances it a chunk. It never looks at the
// play cursor.
//
// The rule here uses the play cursor only:
//   behind = (play - write) mod ring
//   - behind > ring/2: the writer is AHEAD of playback (an early, duplicate or
//     spurious wake already refilled the chunk now playing). Refill nothing.
//     Treating this as "nearly a whole ring behind" is what let the first
//     version of the fix refill up to 14 chunks of unplayed audio.
//   - behind + 1 >= chunk: playback has reached the last byte of the chunk at
//     the write cursor, so that chunk is finished. Refill it, then decide
//     again from the new write cursor.
//   - otherwise the chunk at the write cursor is still playing. Wait.
// A wake that arrives early, twice, or for no reason therefore changes
// nothing, and a wake that arrives late refills every chunk that finished.
// The cost of waiting is bounded: the ring holds 3 s, so a chunk that is not
// refilled until the next wake still has ~2.6 s before it plays again.

#pragma once

#include <cstdint>

namespace BZROpenShim
{
namespace MusicRefill
{
    // Half the ring is the most a healthy stream can be behind; past that
    // the reading is "writer ahead". 16 chunks, so at most 8 refills a wake.
    constexpr uint32_t kMaxRefillsPerWake = 8;

    enum class Verdict
    {
        Invalid,      // ring/chunk/cursor values are not a sane ring
        WriterAhead,  // the writer already passed playback: refill nothing
        Wait,         // the chunk at the write cursor is still playing
        Refill,       // the chunk at the write cursor has finished playing
    };

    inline bool IsValidRing(uint32_t ring, uint32_t chunk, uint32_t write, uint32_t play)
    {
        return ring != 0 && chunk != 0 && chunk <= ring / 2 && write < ring && play < ring;
    }

    // Bytes the play cursor is past the write cursor, modulo the ring.
    inline uint32_t BytesBehind(uint32_t ring, uint32_t write, uint32_t play)
    {
        return static_cast<uint32_t>((static_cast<uint64_t>(play) + ring - write) % ring);
    }

    inline Verdict Classify(uint32_t ring, uint32_t chunk, uint32_t write, uint32_t play)
    {
        if (!IsValidRing(ring, chunk, write, play))
            return Verdict::Invalid;
        const uint32_t behind = BytesBehind(ring, write, play);
        if (behind > ring / 2)
            return Verdict::WriterAhead;
        // The stock notification fires on the chunk's last byte, i.e. when
        // behind == chunk - 1, so that position already counts as finished.
        if (static_cast<uint64_t>(behind) + 1 >= chunk)
            return Verdict::Refill;
        return Verdict::Wait;
    }

    // How many whole chunks have finished playing past the write cursor
    // (0 unless Classify says Refill), capped at kMaxRefillsPerWake.
    inline uint32_t FinishedChunks(uint32_t ring, uint32_t chunk, uint32_t write, uint32_t play)
    {
        if (Classify(ring, chunk, write, play) != Verdict::Refill)
            return 0;
        const uint64_t finished = (static_cast<uint64_t>(BytesBehind(ring, write, play)) + 1) / chunk;
        return finished > kMaxRefillsPerWake ? kMaxRefillsPerWake : static_cast<uint32_t>(finished);
    }

    inline const char* VerdictName(Verdict v)
    {
        switch (v)
        {
        case Verdict::Invalid: return "invalid";
        case Verdict::WriterAhead: return "writer-ahead";
        case Verdict::Wait: return "wait";
        case Verdict::Refill: return "refill";
        }
        return "?";
    }
}  // namespace MusicRefill
}  // namespace BZROpenShim
