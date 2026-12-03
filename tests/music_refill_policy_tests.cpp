// music_refill_policy_tests.cpp
// Tests for include/music_refill_policy.h, plus a ring simulation that feeds
// the policy the notification faults DirectSound might produce and checks
// that the audio actually played stays continuous.

#include "music_refill_policy.h"

#include <cstdint>
#include <cstdio>
#include <functional>
#include <queue>
#include <random>
#include <vector>

namespace
{
    using namespace BZROpenShim::MusicRefill;

    int g_failures = 0;
    void Check(bool ok, const char* text)
    {
        if (!ok)
        {
            std::fprintf(stderr, "FAIL: %s\n", text);
            ++g_failures;
        }
    }

    // GOG 2.2.301 geometry for a 48 kHz stereo 16-bit track:
    // chunk = 48000*3*4/16 = 36000 bytes, ring = 16 chunks.
    constexpr uint32_t kChunk = 36000;
    constexpr uint32_t kRing = kChunk * 16;

    void ClassifyBasics()
    {
        Check(Classify(0, kChunk, 0, 0) == Verdict::Invalid, "zero ring is invalid");
        Check(Classify(kRing, 0, 0, 0) == Verdict::Invalid, "zero chunk is invalid");
        Check(Classify(kRing, kRing, 0, 0) == Verdict::Invalid, "chunk larger than half the ring is invalid");
        Check(Classify(kRing, kChunk, kRing, 0) == Verdict::Invalid, "write cursor past the ring is invalid");
        Check(Classify(kRing, kChunk, 0, kRing) == Verdict::Invalid, "play cursor past the ring is invalid");

        // Right after Play/Reset: write 0, play near 0. A stale wake must not
        // overwrite the chunk that is playing.
        Check(Classify(kRing, kChunk, 0, 0) == Verdict::Wait, "fresh stream waits");
        Check(Classify(kRing, kChunk, 0, kChunk / 2) == Verdict::Wait, "mid-chunk wake waits");
        Check(Classify(kRing, kChunk, 0, kChunk - 2) == Verdict::Wait, "two bytes before the notification waits");

        // The stock notification position (last byte of the chunk).
        Check(Classify(kRing, kChunk, 0, kChunk - 1) == Verdict::Refill, "notification byte refills");
        Check(FinishedChunks(kRing, kChunk, 0, kChunk - 1) == 1, "notification byte is one chunk");
        Check(FinishedChunks(kRing, kChunk, 0, 3 * kChunk + 10) == 3, "three finished chunks");

        // Wrap-around of the write cursor.
        const uint32_t lastChunk = kRing - kChunk;
        Check(Classify(kRing, kChunk, lastChunk, 100) == Verdict::Refill, "refill across the wrap");
        Check(FinishedChunks(kRing, kChunk, lastChunk, 100) == 1, "one chunk across the wrap");

        // Writer one chunk ahead (an early wake already refilled the chunk now
        // playing): the first version of the fix read this as 15 chunks behind.
        Check(Classify(kRing, kChunk, kChunk, kChunk - 1) == Verdict::WriterAhead, "writer one byte ahead");
        Check(Classify(kRing, kChunk, 2 * kChunk, kChunk / 2) == Verdict::WriterAhead, "writer 1.5 chunks ahead");
        Check(FinishedChunks(kRing, kChunk, 2 * kChunk, kChunk - 1) == 0, "writer ahead refills nothing");

        // Exactly half a ring behind is still behind; one byte more is ahead.
        Check(Classify(kRing, kChunk, 0, kRing / 2) == Verdict::Refill, "half a ring behind refills");
        Check(FinishedChunks(kRing, kChunk, 0, kRing / 2) == kMaxRefillsPerWake, "half a ring is the cap");
        Check(Classify(kRing, kChunk, 0, kRing / 2 + 1) == Verdict::WriterAhead, "past half a ring is ahead");
    }

    // ---- ring simulation -------------------------------------------------
    // Units are bytes of the music buffer. Playback advances kStep per tick;
    // the mixer reads "lead" bytes ahead of the reported play cursor. Each ring
    // slice remembers which stream slice was written into it, so a skip or a
    // repeat in what the mixer reads is counted as a glitch.

    enum class Rule { Stock, FirstFix, Policy };

    struct Fault
    {
        const char* name;
        uint32_t lead = 0;            // mixer read-ahead
        uint32_t early = 0;           // notification fires this far before its byte
        int64_t dup = -1;             // duplicate signal this far after the first
        uint32_t stallPeriod = 0;     // decoder thread stalls...
        uint32_t stallLength = 0;     // ...for this long every period
        double spuriousPerSecond = 0; // random extra signals
        bool poll = false;            // decoder also wakes on a 25 ms timer
    };

    constexpr uint32_t kBytesPerSecond = 48000 * 4;
    constexpr uint32_t kSlice = kChunk / 25;          // 7.5 ms
    constexpr uint32_t kSlices = kRing / kSlice;
    constexpr uint32_t kStep = kSlice;

    struct Sim
    {
        std::vector<uint64_t> ring = std::vector<uint64_t>(kSlices);
        uint64_t next = kSlices;
        uint32_t write = 0;

        Sim() { for (uint32_t i = 0; i < kSlices; ++i) ring[i] = i; }

        void RefillOne()
        {
            const uint32_t first = write / kSlice;
            for (uint32_t k = 0; k < kChunk / kSlice; ++k)
                ring[(first + k) % kSlices] = next++;
            write = (write + kChunk) % kRing;
        }

        void Wake(Rule rule, uint32_t play)
        {
            switch (rule)
            {
            case Rule::Stock:
                RefillOne();
                return;
            case Rule::FirstFix:
            {
                // PR #869 as merged: skip if under half a chunk, refill once,
                // then catch up while C <= behind <= ring - C.
                if (BytesBehind(kRing, write, play) < kChunk / 2)
                    return;
                RefillOne();
                for (int extra = 0; extra < 15; ++extra)
                {
                    const uint32_t b = BytesBehind(kRing, write, play);
                    if (b < kChunk || b > kRing - kChunk)
                        break;
                    RefillOne();
                }
                return;
            }
            case Rule::Policy:
                for (uint32_t n = 0; n < kMaxRefillsPerWake; ++n)
                {
                    if (Classify(kRing, kChunk, write, play) != Verdict::Refill)
                        break;
                    RefillOne();
                }
                return;
            }
        }
    };

    uint64_t Glitches(Rule rule, const Fault& f, uint32_t seconds = 120)
    {
        Sim sim;
        std::mt19937 rng(1);
        std::uniform_real_distribution<double> unit(0.0, 1.0);
        std::priority_queue<uint64_t, std::vector<uint64_t>, std::greater<uint64_t>> signals;
        uint64_t nextNote = kChunk - 1 - f.early;
        uint64_t nextPoll = kBytesPerSecond / 40;
        bool signaled = false;
        uint64_t glitches = 0;
        int64_t last = -1;
        const uint64_t end = static_cast<uint64_t>(seconds) * kBytesPerSecond;
        for (uint64_t t = 0; t < end; t += kStep)
        {
            const uint64_t v = sim.ring[((t + f.lead) % kRing) / kSlice];
            if (last >= 0 && v != static_cast<uint64_t>(last) + 1)
                ++glitches;
            last = static_cast<int64_t>(v);

            const uint64_t tn = t + kStep;
            while (nextNote <= tn)
            {
                signals.push(nextNote);
                if (f.dup >= 0)
                    signals.push(nextNote + static_cast<uint64_t>(f.dup));
                nextNote += kChunk;
            }
            if (f.spuriousPerSecond > 0 &&
                unit(rng) < f.spuriousPerSecond * kStep / kBytesPerSecond)
                signals.push(t + 1);
            while (!signals.empty() && signals.top() <= tn)
            {
                signals.pop();
                signaled = true;
            }
            bool timer = false;
            if (f.poll && nextPoll <= tn)
            {
                timer = true;
                nextPoll += kBytesPerSecond / 40;
            }
            const bool stalled = f.stallPeriod && (t % f.stallPeriod) < f.stallLength;
            if ((signaled || timer) && !stalled)
            {
                signaled = false;
                sim.Wake(rule, static_cast<uint32_t>(tn % kRing));
            }
        }
        return glitches;
    }

    void Simulation()
    {
        const uint32_t ms = kBytesPerSecond / 1000;
        std::vector<Fault> faults;
        faults.push_back(Fault{"no fault"});
        { Fault f{"stall 450 ms every 4 s"}; f.stallPeriod = 4 * kBytesPerSecond; f.stallLength = 450 * ms; faults.push_back(f); }
        { Fault f{"stall 700 ms every 6 s"}; f.stallPeriod = 6 * kBytesPerSecond; f.stallLength = 700 * ms; faults.push_back(f); }
        { Fault f{"60 ms early, 30 ms mix lead"}; f.lead = 30 * ms; f.early = 60 * ms; faults.push_back(f); }
        { Fault f{"120 ms early, 30 ms mix lead"}; f.lead = 30 * ms; f.early = 120 * ms; faults.push_back(f); }
        { Fault f{"duplicate +20 ms"}; f.dup = 20 * ms; faults.push_back(f); }
        { Fault f{"duplicate +120 ms"}; f.dup = 120 * ms; faults.push_back(f); }
        { Fault f{"spurious 2/s"}; f.spuriousPerSecond = 2; faults.push_back(f); }
        { Fault f{"spurious 5/s + stalls"}; f.spuriousPerSecond = 5; f.stallPeriod = 4 * kBytesPerSecond; f.stallLength = 450 * ms; faults.push_back(f); }

        for (Fault f : faults)
        {
            for (bool poll : {false, true})
            {
                f.poll = poll;
                const uint64_t policy = Glitches(Rule::Policy, f);
                char text[160];
                std::snprintf(text, sizeof(text), "policy plays continuous audio under '%s'%s (glitches=%llu)",
                              f.name, poll ? " with polling" : "", static_cast<unsigned long long>(policy));
                Check(policy == 0, text);
            }
        }

        // Pin the regression the policy replaces: under spurious wakes the
        // first fix overwrote unplayed audio far more often than stock.
        Fault spurious{"spurious 2/s"};
        spurious.spuriousPerSecond = 2;
        Check(Glitches(Rule::FirstFix, spurious) > Glitches(Rule::Stock, spurious),
              "first fix is worse than stock under spurious wakes");
        Fault early{"60 ms early"};
        early.lead = 30 * ms;
        early.early = 60 * ms;
        Check(Glitches(Rule::Stock, early) > 0, "stock glitches on 60 ms early notifications");
        // The stock refill on a timer would refill the playing chunk on every
        // tick, so polling is only safe with the policy.
        Fault polled{"polled"};
        polled.poll = true;
        Check(Glitches(Rule::Stock, polled) > 0, "stock refill cannot be polled");
    }
}

int main()
{
    ClassifyBasics();
    Simulation();
    if (g_failures == 0)
        std::printf("music_refill_policy_tests: all passed\n");
    return g_failures == 0 ? 0 : 1;
}
