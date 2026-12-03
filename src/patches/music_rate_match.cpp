// music_rate_match.cpp
// BZR Open Shim - convert the soundtrack to the output device's mix rate
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Players hear the music stutter when Windows output runs at 44.1 kHz and the
// 48 kHz soundtrack has to be resampled by DirectSound; setting the device to
// 48 kHz makes it go away (#1059). This patch does that conversion in the shim,
// so the DirectSound music buffer always runs at the device's own mix rate.
//
// How the stock music path uses libvorbisfile (GOG 2.2.301, call sites read
// from the shipped image; these are the ONLY calls to these imports, all on
// the soundtrack path):
//   ov_info      0x0043ED08  CreateStreamingOgg 0x0043EC90. Reads channels
//                            (+4) and rate (+8) of the returned vorbis_info and
//                            sizes everything from them: the WAVEFORMATEX, the
//                            3/16 s chunk, the 16-chunk ring and the notification
//                            offsets.
//   ov_read      0x004169DD  decode helper 0x00416970, called by FillBufferWith-
//                            Sound and Refill: ov_read(vf, dst, remaining, 0, 2,
//                            1, &bitstream) until the chunk is full. 0 = end of
//                            track; negative = error (stream cleared, silence).
//   ov_raw_seek  0x00416A20  loop wrap in 0x00416970; 0x00416D2B Reset at every
//                            Play. Both seek to 0.
//   ov_clear     7 sites     every stream release / failure path.
//   (ov_open_callbacks 0x0043F14D is left alone.)
//
// So reporting the device rate from ov_info and returning device-rate PCM from
// ov_read is enough: the game builds the buffer at that rate and every size it
// tracks (+0x34 bytes decoded, +0x18 bytes played) stays in the same units.
// ov_raw_seek resets the converter; ov_clear forgets the stream. Streams whose
// rate already matches, or that started before the hooks went in, pass
// straight through.
//
// The imports are patched ov_read, ov_raw_seek, ov_clear first and ov_info
// last: until ov_info is hooked no stream is converted, and if any of the
// others fails ov_info is never hooked, so a buffer can never be created at
// the device rate and then fed 48 kHz data.
//
// The device mix rate is read once at startup (IAudioClient::GetMixFormat on
// the default console render endpoint, which is what DirectSound's default
// device uses) and refreshed in the background at each track start, so a
// device change applies from the next track.

#include "music_rate_match.h"

#include "bzr_options_ui.h"
#include "iat_patch.h"
#include "music_resampler.h"
#include "shim_log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <objbase.h>
#include <audioclient.h>
#include <mmdeviceapi.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <thread>

#pragma comment(lib, "ole32.lib")

namespace BZROpenShim
{
    namespace
    {
        constexpr const char* kComponent = "music";
        constexpr const char* kVorbisFile = "libvorbisfile.dll";

        // libvorbis vorbis_info, 32-bit layout.
        struct VorbisInfo
        {
            int version;
            int channels;
            long rate;
            long bitrate_upper;
            long bitrate_nominal;
            long bitrate_lower;
            long bitrate_window;
            void* codec_setup;
        };
        static_assert(sizeof(void*) != 4 || sizeof(VorbisInfo) == 32, "vorbis_info is 32 bytes on Win32");

        using OvInfoFn = VorbisInfo*(__cdecl*)(void* vf, int link);
        using OvReadFn = long(__cdecl*)(void* vf, char* buffer, int length, int bigendian, int word, int sgned,
                                        int* bitstream);
        using OvRawSeekFn = int(__cdecl*)(void* vf, long long pos);
        using OvClearFn = int(__cdecl*)(void* vf);

        OvInfoFn g_OvInfo = nullptr;
        OvReadFn g_OvRead = nullptr;
        OvRawSeekFn g_OvRawSeek = nullptr;
        OvClearFn g_OvClear = nullptr;

        std::atomic<uint32_t> g_TargetRate{0};
        std::atomic<uint32_t> g_TargetChannels{0};
        std::atomic<bool> g_RefreshRunning{false};
        std::atomic<uint32_t> g_TracksConverted{0};
        std::atomic<uint32_t> g_ReadErrors{0};

        // The game has two stream slots; four entries leave room for a
        // stream whose ov_clear raced a new ov_info.
        struct Stream
        {
            void* vf = nullptr;
            MusicResample::Resampler resampler;
            VorbisInfo shadow{};
            std::mutex mutex;
        };
        Stream g_Streams[4];
        std::mutex g_TableMutex;

        Stream* Find(void* vf)
        {
            std::lock_guard<std::mutex> lock(g_TableMutex);
            for (Stream& s : g_Streams)
                if (s.vf == vf)
                    return &s;
            return nullptr;
        }

        Stream* Claim(void* vf)
        {
            std::lock_guard<std::mutex> lock(g_TableMutex);
            Stream* free = nullptr;
            for (Stream& s : g_Streams)
            {
                if (s.vf == vf)
                    return &s;
                if (!s.vf && !free)
                    free = &s;
            }
            if (free)
                free->vf = vf;
            return free;
        }

        void Forget(void* vf)
        {
            std::lock_guard<std::mutex> lock(g_TableMutex);
            for (Stream& s : g_Streams)
                if (s.vf == vf)
                    s.vf = nullptr;
        }

        bool QueryMixFormat(uint32_t& rate, uint32_t& channels)
        {
            bool ok = false;
            if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)))
                return false;
            IMMDeviceEnumerator* enumerator = nullptr;
            IMMDevice* device = nullptr;
            IAudioClient* client = nullptr;
            WAVEFORMATEX* mix = nullptr;
            if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                           __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator))) &&
                SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) &&
                SUCCEEDED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                           reinterpret_cast<void**>(&client))) &&
                SUCCEEDED(client->GetMixFormat(&mix)) && mix)
            {
                rate = mix->nSamplesPerSec;
                channels = mix->nChannels;
                ok = true;
            }
            if (mix)
                CoTaskMemFree(mix);
            if (client)
                client->Release();
            if (device)
                device->Release();
            if (enumerator)
                enumerator->Release();
            CoUninitialize();
            return ok;
        }

        // On its own MTA thread so the caller's COM apartment is untouched.
        void RefreshTargetRate(bool wait)
        {
            bool expected = false;
            if (!g_RefreshRunning.compare_exchange_strong(expected, true))
                return;
            std::thread worker([] {
                uint32_t rate = 0, channels = 0;
                if (QueryMixFormat(rate, channels))
                {
                    const uint32_t old = g_TargetRate.exchange(rate);
                    g_TargetChannels.store(channels);
                    if (old != rate)
                        LogShimA(LogLevel::Info, kComponent,
                                 "[MusicRateMatch] default output mixes at %u Hz, %u channel(s)", rate, channels);
                }
                g_RefreshRunning.store(false);
            });
            if (wait)
                worker.join();
            else
                worker.detach();
        }

        VorbisInfo* __cdecl HookOvInfo(void* vf, int link)
        {
            VorbisInfo* vi = g_OvInfo(vf, link);
            if (!vi || link != -1)
                return vi;
            const uint32_t target = g_TargetRate.load();
            const uint32_t source = static_cast<uint32_t>(vi->rate);
            const uint32_t channels = static_cast<uint32_t>(vi->channels);
            RefreshTargetRate(false);  // for the next track
            if (target == 0 || target == source || !MusicResample::IsSupported(source, target, channels))
            {
                Forget(vf);
                return vi;
            }
            Stream* s = Claim(vf);
            if (!s)
            {
                LogShimA(LogLevel::Warn, kComponent, "[MusicRateMatch] no free stream entry; track plays unconverted");
                return vi;
            }
            std::lock_guard<std::mutex> lock(s->mutex);
            if (!s->resampler.Configure(source, target, channels))
            {
                Forget(vf);
                return vi;
            }
            s->shadow = *vi;
            s->shadow.rate = static_cast<long>(target);
            const uint32_t n = g_TracksConverted.fetch_add(1, std::memory_order_relaxed) + 1;
            if (n <= 10 || n % 100 == 0)
                LogShimA(LogLevel::Info, kComponent,
                         "[MusicRateMatch] track converted %u Hz -> %u Hz, %u channel(s) (#%u)", source, target,
                         channels, n);
            return &s->shadow;
        }

        long __cdecl HookOvRead(void* vf, char* buffer, int length, int bigendian, int word, int sgned,
                                int* bitstream)
        {
            Stream* s = Find(vf);
            if (!s || bigendian != 0 || word != 2 || sgned != 1 || !buffer || length <= 0)
                return g_OvRead(vf, buffer, length, bigendian, word, sgned, bitstream);
            std::lock_guard<std::mutex> lock(s->mutex);
            if (!s->resampler.Configured())
                return g_OvRead(vf, buffer, length, bigendian, word, sgned, bitstream);
            const size_t frameBytes = static_cast<size_t>(s->resampler.Channels()) * 2;
            const size_t frames = static_cast<size_t>(length) / frameBytes;
            if (frames == 0)
                return 0;  // the game always asks for whole frames
            auto pull = [&](int16_t* dst, size_t maxFrames) -> long {
                const long got = g_OvRead(vf, reinterpret_cast<char*>(dst), static_cast<int>(maxFrames * frameBytes),
                                          0, 2, 1, bitstream);
                return got <= 0 ? got : static_cast<long>(static_cast<size_t>(got) / frameBytes);
            };
            const long produced = s->resampler.Read(reinterpret_cast<int16_t*>(buffer), frames, pull);
            if (produced < 0)
            {
                const uint32_t n = g_ReadErrors.fetch_add(1, std::memory_order_relaxed) + 1;
                if (n <= 10)
                    LogShimA(LogLevel::Warn, kComponent, "[MusicRateMatch] ov_read error %ld passed to the game (#%u)",
                             produced, n);
                return produced;
            }
            return static_cast<long>(static_cast<size_t>(produced) * frameBytes);
        }

        int __cdecl HookOvRawSeek(void* vf, long long pos)
        {
            const int result = g_OvRawSeek(vf, pos);
            if (Stream* s = Find(vf))
            {
                std::lock_guard<std::mutex> lock(s->mutex);
                s->resampler.Reset();
            }
            return result;
        }

        int __cdecl HookOvClear(void* vf)
        {
            Forget(vf);
            return g_OvClear(vf);
        }

        template <typename Fn>
        bool Patch(const char* name, void* replacement, Fn& original)
        {
            void* previous = nullptr;
            const IatPatch::Result result =
                IatPatch::PatchImport(GetModuleHandleW(nullptr), kVorbisFile, name, replacement, &previous);
            if (result != IatPatch::Result::Patched || !previous)
            {
                LogShimA(LogLevel::Warn, kComponent, "[MusicRateMatch] stands down: %s import not patched (result %d)",
                         name, static_cast<int>(result));
                return false;
            }
            original = reinterpret_cast<Fn>(previous);
            return true;
        }

        bool ReadEnabledSetting()
        {
            bool enabled = false;
            if (TryGetUserConfigBool("Fixes", "MusicRateMatch", enabled) && enabled)
                return true;
            return EnvFlagEnabled("OPENSHIM_MUSIC_RATE_MATCH");
        }
    }

    void InitializeMusicRateMatch()
    {
        if (!ReadEnabledSetting())
            return;

        RefreshTargetRate(true);
        const uint32_t target = g_TargetRate.load();
        if (target == 0)
        {
            LogShimA(LogLevel::Warn, kComponent, "[MusicRateMatch] stands down: output mix rate unavailable");
            return;
        }

        // ov_info last: it is the hook that turns conversion on.
        if (!Patch("ov_read", reinterpret_cast<void*>(&HookOvRead), g_OvRead) ||
            !Patch("ov_raw_seek", reinterpret_cast<void*>(&HookOvRawSeek), g_OvRawSeek) ||
            !Patch("ov_clear", reinterpret_cast<void*>(&HookOvClear), g_OvClear) ||
            !Patch("ov_info", reinterpret_cast<void*>(&HookOvInfo), g_OvInfo))
            return;

        LogShimA(LogLevel::Info, kComponent,
                 "[MusicRateMatch] enabled: music is converted to the %u Hz output rate from the next track%s", target,
                 target == 48000 ? " (48 kHz output: stock 48 kHz tracks pass through unchanged)" : "");
    }
}
