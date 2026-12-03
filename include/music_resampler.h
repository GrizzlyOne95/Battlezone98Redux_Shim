// music_resampler.h
// BZR Open Shim - streaming sample-rate converter for the soundtrack
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Pure C++ (no Windows types) so tests/music_resampler_tests.cpp runs on any
// host. Used by MusicRateMatch (src/patches/music_rate_match.cpp), which
// converts the 48 kHz soundtrack to the output device's mix rate so
// DirectSound never has to resample the music stream (issue #1069).
//
// Interleaved signed 16-bit PCM in and out, 1-8 channels. Windowed-sinc
// (Kaiser, 80 taps) with 512 kernel phases and linear interpolation between
// adjacent phases. The cutoff sits just below the lower of the two Nyquist
// rates, so downsampling 48 -> 44.1 kHz does not alias. Output frame k is the
// input signal at time k * src / dst (no added delay): the stream is primed
// with half a kernel of silence and flushed with the same at end of input.
//
// The converter pulls input through a callback, so it can sit directly behind
// ov_read: Read(out, frames, pull) fills up to "frames" output frames and
// calls pull(int16_t* dst, size_t maxFrames) for more input, which returns the
// number of frames written, 0 at end of stream, or a negative error.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace BZROpenShim
{
namespace MusicResample
{
    constexpr uint32_t kHalfTaps = 40;      // kernel spans 80 input frames
    constexpr uint32_t kPhases = 512;
    constexpr uint32_t kMaxChannels = 8;
    constexpr uint32_t kMinRate = 8000;
    constexpr uint32_t kMaxRate = 192000;

    inline bool IsSupported(uint32_t srcRate, uint32_t dstRate, uint32_t channels)
    {
        return srcRate >= kMinRate && srcRate <= kMaxRate && dstRate >= kMinRate && dstRate <= kMaxRate &&
               channels >= 1 && channels <= kMaxChannels;
    }

    // Output frames produced for "inFrames" input frames (ceil(in * dst / src)).
    inline uint64_t OutputFramesFor(uint64_t inFrames, uint32_t srcRate, uint32_t dstRate)
    {
        return (inFrames * dstRate + srcRate - 1) / srcRate;
    }

    inline double BesselI0(double x)
    {
        double sum = 1.0, term = 1.0;
        const double q = x * x / 4.0;
        for (int k = 1; k < 64; ++k)
        {
            term *= q / (static_cast<double>(k) * k);
            sum += term;
            if (term < sum * 1e-17)
                break;
        }
        return sum;
    }

    class Resampler
    {
    public:
        // Returns false (and stays unconfigured) for unsupported parameters.
        bool Configure(uint32_t srcRate, uint32_t dstRate, uint32_t channels)
        {
            configured_ = false;
            if (!IsSupported(srcRate, dstRate, channels))
                return false;
            src_ = srcRate;
            dst_ = dstRate;
            channels_ = channels;
            step_ = (static_cast<uint64_t>(srcRate) << 32) / dstRate;
            BuildKernel();
            configured_ = true;
            Reset();
            return true;
        }

        bool Configured() const { return configured_; }
        uint32_t Channels() const { return channels_; }
        uint32_t SourceRate() const { return src_; }
        uint32_t TargetRate() const { return dst_; }

        // Back to the start of a stream (track start, seek, loop).
        void Reset()
        {
            fifo_.assign(static_cast<size_t>(kHalfTaps) * channels_, 0.0f); // priming silence
            fifoFrames_ = kHalfTaps;
            base_ = 0;
            pos_ = static_cast<uint64_t>(kHalfTaps) << 32;
            realEnd_ = UINT64_MAX;
            eof_ = false;
            pendingError_ = 0;
        }

        // Fills up to maxFrames output frames. Returns frames written, 0 at end
        // of stream, or a negative error from pull (reported once the frames
        // already converted in this call have been returned).
        template <typename Pull>
        long Read(int16_t* out, size_t maxFrames, Pull&& pull)
        {
            if (!configured_ || maxFrames == 0)
                return 0;
            if (pendingError_ != 0)
            {
                const long e = pendingError_;
                pendingError_ = 0;
                return e;
            }
            size_t written = 0;
            while (written < maxFrames)
            {
                const uint64_t center = pos_ >> 32;  // absolute input frame (priming included)
                if (center >= realEnd_)
                    break;  // past the last real input frame: stream done
                const uint64_t need = center + kHalfTaps + 1;  // frames that must be present
                if (base_ + fifoFrames_ < need)
                {
                    if (eof_)
                    {
                        AppendSilence(static_cast<size_t>(need - (base_ + fifoFrames_)));
                        continue;
                    }
                    const long got = PullInput(pull);
                    if (got < 0)
                    {
                        if (written == 0)
                            return got;
                        pendingError_ = got;
                        break;
                    }
                    if (got == 0)
                    {
                        eof_ = true;
                        realEnd_ = base_ + fifoFrames_;
                    }
                    continue;
                }
                Emit(out + written * channels_, center);
                ++written;
                pos_ += step_;
                Compact();
            }
            return static_cast<long>(written);
        }

    private:
        template <typename PullFn>
        long PullInput(PullFn& pull)
        {
            constexpr size_t kChunkFrames = 1024;
            scratch_.resize(kChunkFrames * channels_);
            const long got = pull(scratch_.data(), kChunkFrames);
            if (got <= 0)
                return got;
            const size_t frames = std::min(static_cast<size_t>(got), kChunkFrames);
            const size_t old = fifo_.size();
            fifo_.resize(old + frames * channels_);
            for (size_t i = 0; i < frames * channels_; ++i)
                fifo_[old + i] = static_cast<float>(scratch_[i]);
            fifoFrames_ += frames;
            return static_cast<long>(frames);
        }

        void AppendSilence(size_t frames)
        {
            fifo_.resize(fifo_.size() + frames * channels_, 0.0f);
            fifoFrames_ += frames;
        }

        void Emit(int16_t* out, uint64_t center)
        {
            // Fractional position in phases, linear between adjacent phases.
            const uint32_t frac = static_cast<uint32_t>(pos_ & 0xFFFFFFFFu);
            const uint64_t scaled = static_cast<uint64_t>(frac) * kPhases;
            const uint32_t phase = static_cast<uint32_t>(scaled >> 32);
            const float t = static_cast<float>(static_cast<uint32_t>(scaled & 0xFFFFFFFFu)) * (1.0f / 4294967296.0f);
            const float* k0 = &kernel_[static_cast<size_t>(phase) * kTaps];
            const float* k1 = &kernel_[static_cast<size_t>(phase + 1) * kTaps];
            // Taps cover input frames center+1-kHalfTaps .. center+kHalfTaps.
            const size_t first = static_cast<size_t>(center + 1 - kHalfTaps - base_);
            float w[kTaps];
            for (uint32_t i = 0; i < kTaps; ++i)
                w[i] = k0[i] + (k1[i] - k0[i]) * t;
            const float* in = &fifo_[first * channels_];
            if (channels_ == 2)
            {
                float l = 0.0f, r = 0.0f;
                for (uint32_t i = 0; i < kTaps; ++i)
                {
                    l += w[i] * in[2 * i];
                    r += w[i] * in[2 * i + 1];
                }
                out[0] = ToPcm(l);
                out[1] = ToPcm(r);
                return;
            }
            for (uint32_t c = 0; c < channels_; ++c)
            {
                float acc = 0.0f;
                for (uint32_t i = 0; i < kTaps; ++i)
                    acc += w[i] * in[static_cast<size_t>(i) * channels_ + c];
                out[c] = ToPcm(acc);
            }
        }

        static int16_t ToPcm(float v)
        {
            const float r = std::floor(v + 0.5f);
            return static_cast<int16_t>(r > 32767.0f ? 32767.0f : (r < -32768.0f ? -32768.0f : r));
        }

        void Compact()
        {
            // Drop frames no future tap can reach (keep the left half-kernel).
            const uint64_t center = pos_ >> 32;
            if (center + 1 < kHalfTaps + base_)
                return;
            const uint64_t keepFrom = center + 1 - kHalfTaps;
            const uint64_t drop = keepFrom - base_;
            if (drop < 4096)
                return;
            fifo_.erase(fifo_.begin(), fifo_.begin() + static_cast<std::ptrdiff_t>(drop * channels_));
            fifoFrames_ -= static_cast<size_t>(drop);
            base_ += drop;
        }

        void BuildKernel()
        {
            // Phase p (0..kPhases) is the kernel for an output at fraction
            // p/kPhases past input frame "center"; tap i reads input frame
            // center + 1 - kHalfTaps + i, at distance d = i + 1 - kHalfTaps - p/kPhases.
            const double ratio = std::min(1.0, static_cast<double>(dst_) / src_);
            const double cutoff = ratio * 0.90;  // fraction of the input Nyquist
            const double beta = 7.0;
            const double i0b = BesselI0(beta);
            const double pi = 3.14159265358979323846;
            kernel_.assign(static_cast<size_t>(kPhases + 1) * kTaps, 0.0f);
            for (uint32_t p = 0; p <= kPhases; ++p)
            {
                double sum = 0.0;
                std::vector<double> row(kTaps);
                for (uint32_t i = 0; i < kTaps; ++i)
                {
                    const double d = static_cast<double>(i) + 1.0 - kHalfTaps - static_cast<double>(p) / kPhases;
                    const double x = pi * cutoff * d;
                    const double sinc = std::fabs(d) < 1e-12 ? 1.0 : std::sin(x) / x;
                    const double u = d / (kHalfTaps + 0.0);
                    const double w = std::fabs(u) >= 1.0 ? 0.0 : BesselI0(beta * std::sqrt(1.0 - u * u)) / i0b;
                    row[i] = cutoff * sinc * w;
                    sum += row[i];
                }
                for (uint32_t i = 0; i < kTaps; ++i)
                    kernel_[static_cast<size_t>(p) * kTaps + i] = static_cast<float>(row[i] / sum); // unity DC gain
            }
        }

        static constexpr uint32_t kTaps = 2 * kHalfTaps;

        bool configured_ = false;
        uint32_t src_ = 0, dst_ = 0, channels_ = 0;
        uint64_t step_ = 0;            // input frames per output frame, 32.32
        uint64_t pos_ = 0;             // absolute input position, 32.32
        uint64_t base_ = 0;            // absolute frame index of fifo_[0]
        size_t fifoFrames_ = 0;
        uint64_t realEnd_ = UINT64_MAX; // absolute index one past the last real frame
        bool eof_ = false;
        long pendingError_ = 0;
        std::vector<float> fifo_;
        std::vector<float> kernel_;
        std::vector<int16_t> scratch_;
    };
}  // namespace MusicResample
}  // namespace BZROpenShim
