// music_resampler_tests.cpp
// Tests for include/music_resampler.h.

#include "music_resampler.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace
{
    using BZROpenShim::MusicResample::OutputFramesFor;
    using BZROpenShim::MusicResample::Resampler;

    int g_failures = 0;
    void Check(bool ok, const char* text)
    {
        if (!ok)
        {
            std::fprintf(stderr, "FAIL: %s\n", text);
            ++g_failures;
        }
    }

    const double kPi = 3.14159265358979323846;

    std::vector<int16_t> Sine(uint32_t rate, double hz, size_t frames, uint32_t channels, double amp = 16000.0)
    {
        std::vector<int16_t> v(frames * channels);
        for (size_t i = 0; i < frames; ++i)
            for (uint32_t c = 0; c < channels; ++c)
                v[i * channels + c] = static_cast<int16_t>(std::lround(amp * std::sin(2 * kPi * hz * static_cast<double>(i) / rate + c)));
        return v;
    }

    // Runs "in" through a resampler, reading output "chunk" frames at a time
    // and feeding input "feed" frames per pull (0 = as much as asked).
    std::vector<int16_t> Run(Resampler& rs, const std::vector<int16_t>& in, size_t chunk, size_t feed,
                             long errorAtPull = -1)
    {
        const uint32_t ch = rs.Channels();
        size_t offset = 0;
        long pulls = 0;
        auto pull = [&](int16_t* dst, size_t maxFrames) -> long {
            if (errorAtPull >= 0 && pulls++ == errorAtPull)
                return -3;
            const size_t left = in.size() / ch - offset;
            size_t n = std::min(left, maxFrames);
            if (feed)
                n = std::min(n, feed);
            for (size_t i = 0; i < n * ch; ++i)
                dst[i] = in[offset * ch + i];
            offset += n;
            return static_cast<long>(n);
        };
        std::vector<int16_t> out;
        std::vector<int16_t> buf(chunk * ch);
        for (;;)
        {
            const long got = rs.Read(buf.data(), chunk, pull);
            if (got < 0)
            {
                out.push_back(static_cast<int16_t>(-12345));  // marker
                continue;
            }
            if (got == 0)
                break;
            out.insert(out.end(), buf.begin(), buf.begin() + got * ch);
        }
        return out;
    }

    double SnrAgainstSine(const std::vector<int16_t>& out, uint32_t rate, double hz, uint32_t channels,
                          size_t skip, double amp = 16000.0)
    {
        double sig = 0, err = 0;
        const size_t frames = out.size() / channels;
        for (size_t i = skip; i + skip < frames; ++i)
            for (uint32_t c = 0; c < channels; ++c)
            {
                const double ideal = amp * std::sin(2 * kPi * hz * static_cast<double>(i) / rate + c);
                const double e = out[i * channels + c] - ideal;
                sig += ideal * ideal;
                err += e * e;
            }
        return 10 * std::log10(sig / std::max(err, 1e-9));
    }

    double Rms(const std::vector<int16_t>& out, size_t skip)
    {
        double s = 0;
        size_t n = 0;
        for (size_t i = skip; i + skip < out.size(); ++i, ++n)
            s += static_cast<double>(out[i]) * out[i];
        return std::sqrt(s / static_cast<double>(std::max<size_t>(n, 1)));
    }
}

int main()
{
    Resampler rs;
    Check(!rs.Configure(48000, 44100, 0), "zero channels rejected");
    Check(!rs.Configure(48000, 44100, 9), "nine channels rejected");
    Check(!rs.Configure(4000, 44100, 2), "too-low source rate rejected");
    Check(!rs.Configure(48000, 400000, 2), "too-high target rate rejected");
    Check(!rs.Configured(), "failed Configure leaves it unconfigured");

    // Length: N input frames give ceil(N * dst / src) output frames.
    {
        Check(rs.Configure(48000, 44100, 2), "48k->44.1k stereo configures");
        const size_t n = 48000 * 3 + 17;
        const auto in = Sine(48000, 1000, n, 2);
        const auto out = Run(rs, in, 4096, 0);
        Check(out.size() / 2 == OutputFramesFor(n, 48000, 44100), "output length matches the rate ratio");
    }

    // Accuracy: 1 kHz and 15 kHz tones land on the ideal output-rate sine.
    for (double hz : {1000.0, 15000.0})
    {
        rs.Configure(48000, 44100, 2);
        const auto out = Run(rs, Sine(48000, hz, 48000, 2), 1000, 0);
        const double snr = SnrAgainstSine(out, 44100, hz, 2, 64);
        char text[96];
        std::snprintf(text, sizeof(text), "%.0f Hz tone survives 48k->44.1k (SNR %.1f dB)", hz, snr);
        Check(snr > 70.0, text);
    }

    // Anti-aliasing: a 23 kHz tone is above the 22.05 kHz output Nyquist and
    // must be removed rather than folded down to 21.1 kHz.
    {
        rs.Configure(48000, 44100, 1);
        const auto out = Run(rs, Sine(48000, 23000, 48000, 1), 1000, 0);
        const double db = 20 * std::log10(std::max(Rms(out, 64), 1e-3) / (16000.0 / std::sqrt(2.0)));
        char text[96];
        std::snprintf(text, sizeof(text), "23 kHz tone suppressed (%.1f dB)", db);
        Check(db < -60.0, text);
    }

    // Upsampling 48k -> 96k keeps a 10 kHz tone.
    {
        rs.Configure(48000, 96000, 2);
        const auto out = Run(rs, Sine(48000, 10000, 24000, 2), 777, 0);
        Check(SnrAgainstSine(out, 96000, 10000, 2, 64) > 70.0, "10 kHz tone survives 48k->96k");
    }

    // DC: a constant stays constant (unity gain), apart from the edges.
    {
        rs.Configure(48000, 44100, 1);
        std::vector<int16_t> dc(20000, 12000);
        const auto out = Run(rs, dc, 512, 0);
        bool flat = true;
        for (size_t i = 64; i + 64 < out.size(); ++i)
            flat = flat && std::abs(out[i] - 12000) <= 1;
        Check(flat, "DC passes at unity gain");
    }

    // Read and pull sizes do not change the result; Reset reproduces it.
    {
        const auto in = Sine(48000, 3000, 30000, 2);
        rs.Configure(48000, 44100, 2);
        const auto a = Run(rs, in, 4096, 0);
        rs.Reset();
        const auto b = Run(rs, in, 1, 0);
        rs.Configure(48000, 44100, 2);
        const auto c = Run(rs, in, 333, 97);
        Check(a == b, "one-frame reads match large reads after Reset");
        Check(a == c, "odd read and pull sizes match");
    }

    // A pull error is reported once, after the frames already converted.
    {
        const auto in = Sine(48000, 1000, 10000, 1);
        rs.Configure(48000, 44100, 1);
        const auto clean = Run(rs, in, 256, 0);
        rs.Configure(48000, 44100, 1);
        const auto withError = Run(rs, in, 256, 0, 2);
        size_t markers = 0;
        for (int16_t v : withError)
            if (v == -12345)
                ++markers;
        Check(markers == 1, "error reported exactly once");
    }

    if (g_failures == 0)
        std::printf("music_resampler_tests: all passed\n");
    return g_failures == 0 ? 0 : 1;
}
