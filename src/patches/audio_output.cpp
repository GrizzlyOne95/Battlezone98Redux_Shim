// audio_output.cpp
// BZR Open Shim - [Audio] MasterVolume and [Audio] MonoAudio (#1479).
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// The stock Audio page has Music, Effects and Voice sliders and nothing over
// all three, and no way to fold stereo into mono. The game plays everything
// (effects, unit voices, the soundtrack and videos) through DirectSound
// buffers on one device, so both options are applied there:
//
//   Master Volume  Every volume the game sets on a buffer goes out lowered by
//                  the master amount. What the game asked for is remembered,
//                  so the stock sliders keep their meaning and moving the
//                  master re-sets buffers that are already playing.
//   Mono Audio     Pans are centred, stereo sample data (the soundtrack,
//                  video sound, stereo effects) is averaged as the game
//                  writes it, and positional sounds are placed straight ahead
//                  of the listener at their real distance, so loudness over
//                  distance and the pitch shift of a passing unit are kept.
//
// How it attaches: the methods of a COM interface are reached through a table
// shared by every object of that class. A private, silent DirectSound device
// is opened for a moment to find the tables for sound buffers, the device,
// positional buffers and the listener; the entries this file needs are
// pointed at the hooks below and the private device is closed. Nothing in the
// game executable is patched and no build-specific address is used.
//
// Stock stays stock: with MasterVolume = 100 and MonoAudio = 0 nothing is
// attached at all. The tables are patched the first time either option leaves
// its default (at start-up from openshim.ini, or live from the Options menu).
// If anything about the tables is not as expected the options are marked
// Unavailable and no entry is changed.
//
// Threads: the game calls DirectSound from its main thread, its soundtrack
// thread and its video thread. State here is behind one lock that is never
// held across a call into DirectSound (DirectSound has its own locks, and may
// call through these same tables while holding them).
//
// Known limits, also in Docs/ACTIVE_PATCHES.md:
//   - A stereo effect that was loaded before Mono Audio was turned on stays
//     stereo until the game loads it again (next mission). The soundtrack
//     follows within the couple of seconds it has already queued.
//   - Buffers the game created before the hooks attached are picked up the
//     first time the game touches them.
//   - A buffer the game created without a volume control cannot be lowered
//     and plays as the game set it (one log line says so if it happens).
//   - The game reading a volume or pan back would see the value that was
//     sent, not the one it asked for. The stock game reads neither.

#include "audio_output.h"

#include "audio_output_policy.h"
#include "bool_token.h"
#include "bzr_hooks_internal.h"
#include "com_vtable_patch.h"
#include "shim_log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <new>
#include <string>

namespace BZROpenShim
{
    namespace
    {
        constexpr const char* kComponent = "audio";

        using AudioOutputPolicy::BufferState;
        using AudioOutputPolicy::BufferTable;
        using AudioOutputPolicy::Control;
        using AudioOutputPolicy::PendingSet;
        using AudioOutputPolicy::SampleFormat;
        using AudioOutputPolicy::SetOutcome;

        // --- DirectSound, as far as this file needs it -----------------------
        // Declared here rather than pulling in dsound.h: only a handful of
        // slots and three structs are used, and the sizes are asserted.

        // IUnknown
        constexpr size_t kQueryInterfaceSlot = 0;
        constexpr size_t kReleaseSlot = 2;
        // IDirectSound
        constexpr size_t kDeviceCreateSoundBufferSlot = 3;
        constexpr size_t kDeviceDuplicateSoundBufferSlot = 5;
        constexpr size_t kDeviceSetCooperativeLevelSlot = 6;
        constexpr size_t kDeviceSlotCount = 11;
        // IDirectSoundBuffer
        constexpr size_t kBufferGetFormatSlot = 5;
        constexpr size_t kBufferGetVolumeSlot = 6;
        constexpr size_t kBufferGetPanSlot = 7;
        constexpr size_t kBufferGetStatusSlot = 9;
        constexpr size_t kBufferPlaySlot = 12;
        constexpr size_t kBufferSetVolumeSlot = 15;
        constexpr size_t kBufferSetPanSlot = 16;
        constexpr size_t kBufferUnlockSlot = 19;
        constexpr size_t kBufferSlotCount = 21;
        // IDirectSound3DBuffer
        constexpr size_t kBuffer3dSetAllParametersSlot = 12;
        constexpr size_t kBuffer3dSlotCount = 21;
        // IDirectSound3DListener
        constexpr size_t kListenerSetAllParametersSlot = 10;
        constexpr size_t kListenerSlotCount = 18;

        constexpr DWORD kCooperativeLevelExclusive = 3;       // DSSCL_EXCLUSIVE
        constexpr DWORD kBufferCapsPrimary = 0x00000001;      // DSBCAPS_PRIMARYBUFFER
        constexpr DWORD kBufferCapsCtrl3d = 0x00000010;       // DSBCAPS_CTRL3D
        constexpr DWORD kBufferCapsCtrlVolume = 0x00000080;   // DSBCAPS_CTRLVOLUME
        constexpr DWORD kMode3dNormal = 0;                    // DS3DMODE_NORMAL
        constexpr DWORD kMode3dHeadRelative = 1;              // DS3DMODE_HEADRELATIVE
        constexpr DWORD kMode3dDisable = 2;                   // DS3DMODE_DISABLE
        constexpr HRESULT kErrControlUnavailable = static_cast<HRESULT>(0x8878001EL); // DSERR_CONTROLUNAVAIL

        // {279AFA84-4981-11CE-A521-0020AF0BE560}
        const GUID kIidDirectSound3DListener = {
            0x279AFA84, 0x4981, 0x11CE, { 0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60 } };
        // {279AFA86-4981-11CE-A521-0020AF0BE560}
        const GUID kIidDirectSound3DBuffer = {
            0x279AFA86, 0x4981, 0x11CE, { 0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60 } };

#pragma pack(push, 1)
        struct WaveFormatEx // WAVEFORMATEX
        {
            uint16_t wFormatTag;
            uint16_t nChannels;
            uint32_t nSamplesPerSec;
            uint32_t nAvgBytesPerSec;
            uint16_t nBlockAlign;
            uint16_t wBitsPerSample;
            uint16_t cbSize;
        };
#pragma pack(pop)
        static_assert(sizeof(WaveFormatEx) == 18, "WAVEFORMATEX layout");

        struct DsBufferDesc // DSBUFFERDESC
        {
            DWORD dwSize;
            DWORD dwFlags;
            DWORD dwBufferBytes;
            DWORD dwReserved;
            WaveFormatEx* lpwfxFormat;
            GUID guid3DAlgorithm;
        };

        struct Ds3dVector // D3DVECTOR
        {
            float x;
            float y;
            float z;
        };

        struct Ds3dBuffer // DS3DBUFFER
        {
            DWORD dwSize;
            Ds3dVector vPosition;
            Ds3dVector vVelocity;
            DWORD dwInsideConeAngle;
            DWORD dwOutsideConeAngle;
            Ds3dVector vConeOrientation;
            LONG lConeOutsideVolume;
            float flMinDistance;
            float flMaxDistance;
            DWORD dwMode;
        };
        static_assert(sizeof(Ds3dBuffer) == 64, "DS3DBUFFER layout");

        struct Ds3dListener // DS3DLISTENER
        {
            DWORD dwSize;
            Ds3dVector vPosition;
            Ds3dVector vVelocity;
            Ds3dVector vOrientFront;
            Ds3dVector vOrientTop;
            float flDistanceFactor;
            float flRolloffFactor;
            float flDopplerFactor;
        };
        static_assert(sizeof(Ds3dListener) == 64, "DS3DLISTENER layout");

#if defined(_M_IX86) || defined(__i386__)
        static_assert(sizeof(DsBufferDesc) == 36, "DSBUFFERDESC layout");
#endif

        using DirectSoundCreateFn = HRESULT(WINAPI*)(const GUID* device, void** out, void* outer);
        using QueryInterfaceFn = HRESULT(__stdcall*)(void* self, const GUID& iid, void** out);
        using ReleaseFn = ULONG(__stdcall*)(void* self);
        using DeviceCreateSoundBufferFn =
            HRESULT(__stdcall*)(void* self, const DsBufferDesc* desc, void** out, void* outer);
        using DeviceDuplicateSoundBufferFn = HRESULT(__stdcall*)(void* self, void* source, void** out);
        using DeviceSetCooperativeLevelFn = HRESULT(__stdcall*)(void* self, HWND window, DWORD level);
        using BufferGetFormatFn = HRESULT(__stdcall*)(void* self, void* format, DWORD size, DWORD* written);
        using BufferGetLongFn = HRESULT(__stdcall*)(void* self, LONG* out);
        using BufferSetLongFn = HRESULT(__stdcall*)(void* self, LONG value);
        using BufferGetStatusFn = HRESULT(__stdcall*)(void* self, DWORD* status);
        using BufferPlayFn = HRESULT(__stdcall*)(void* self, DWORD reserved, DWORD priority, DWORD flags);
        using BufferUnlockFn =
            HRESULT(__stdcall*)(void* self, void* first, DWORD firstBytes, void* second, DWORD secondBytes);
        using Buffer3dSetAllParametersFn = HRESULT(__stdcall*)(void* self, const Ds3dBuffer* params, DWORD apply);
        using ListenerSetAllParametersFn =
            HRESULT(__stdcall*)(void* self, const Ds3dListener* params, DWORD apply);

        // --- State ------------------------------------------------------------

        // What the options ask for. Read by the hooks on any thread.
        std::atomic<int32_t> g_Attenuation{ 0 }; // hundredths of a dB, 0 or below
        std::atomic<bool> g_Mono{ false };
        std::atomic<uint32_t> g_Percent{ AudioOutputPolicy::kMasterPercentDefault };

        // True between a successful install and shutdown. While false every
        // hook hands the call straight on.
        std::atomic<bool> g_Active{ false };

        enum class InstallState : int
        {
            NotTried,
            Installed,
            Failed,
        };
        std::atomic<int> g_InstallState{ static_cast<int>(InstallState::NotTried) };
        SRWLOCK g_InstallLock = SRWLOCK_INIT;

        // Held while the [Audio] keys are read and published, which happens
        // on the patch thread at load and on the main thread afterwards. No
        // hook takes it.
        SRWLOCK g_ConfigLock = SRWLOCK_INIT;

        // The buffers seen so far. Allocated at install and never freed: a
        // hook on another thread may still be using it at process exit.
        SRWLOCK g_TableLock = SRWLOCK_INIT;
        BufferTable* g_Table = nullptr;

        // The class table every tracked sound buffer shares.
        std::atomic<void**> g_BufferVtable{ nullptr };

        // Set while this thread is inside a DirectSound call the shim made
        // itself. If DirectSound calls back through the tables from inside
        // it, that call is handed straight on instead of syncing again.
        thread_local bool t_InShimCall = false;

        class ShimCallScope
        {
        public:
            ShimCallScope() { t_InShimCall = true; }
            ~ShimCallScope() { t_InShimCall = false; }
            ShimCallScope(const ShimCallScope&) = delete;
            ShimCallScope& operator=(const ShimCallScope&) = delete;
        };

        // Where the listener was last put, for Mono Audio's positional sounds.
        SRWLOCK g_PoseLock = SRWLOCK_INIT;
        AudioOutputPolicy::ListenerPose g_Pose;
        bool g_PoseValid = false;

        // The entries the hooks forward to.
        ReleaseFn g_RealBufferRelease = nullptr;
        BufferGetStatusFn g_RealBufferGetStatus = nullptr;
        BufferPlayFn g_RealBufferPlay = nullptr;
        BufferSetLongFn g_RealBufferSetVolume = nullptr;
        BufferSetLongFn g_RealBufferSetPan = nullptr;
        BufferUnlockFn g_RealBufferUnlock = nullptr;
        DeviceCreateSoundBufferFn g_RealDeviceCreateSoundBuffer = nullptr;
        DeviceDuplicateSoundBufferFn g_RealDeviceDuplicateSoundBuffer = nullptr;
        Buffer3dSetAllParametersFn g_RealBuffer3dSetAllParameters = nullptr;
        ListenerSetAllParametersFn g_RealListenerSetAllParameters = nullptr;

        class ExclusiveLock
        {
        public:
            explicit ExclusiveLock(SRWLOCK& lock) : m_Lock(lock) { AcquireSRWLockExclusive(&m_Lock); }
            ~ExclusiveLock() { ReleaseSRWLockExclusive(&m_Lock); }
            ExclusiveLock(const ExclusiveLock&) = delete;
            ExclusiveLock& operator=(const ExclusiveLock&) = delete;

        private:
            SRWLOCK& m_Lock;
        };

        template <typename Fn>
        Fn Method(void* object, size_t slot)
        {
            return reinterpret_cast<Fn>((*reinterpret_cast<void***>(object))[slot]);
        }

        // One log line the first time the game reaches each hook, so a test
        // log shows which paths the options really sit on.
        enum HookSeen : uint32_t
        {
            kSeenSetVolume = 1u << 0,
            kSeenSetPan = 1u << 1,
            kSeenGetStatus = 1u << 2,
            kSeenPlay = 1u << 3,
            kSeenUnlock = 1u << 4,
            kSeenCreate = 1u << 5,
            kSeenDuplicate = 1u << 6,
            kSeenBuffer3d = 1u << 7,
            kSeenListener = 1u << 8,
            kSeenDownmix = 1u << 9,
            kSeenCentred = 1u << 10,
            kSeenOtherTable = 1u << 11,
            kSeenTableFull = 1u << 12,
            kSeenNoControl = 1u << 13,
            kSeenNotLoaded = 1u << 14,
        };
        std::atomic<uint32_t> g_Seen{ 0 };

        bool FirstTime(HookSeen what)
        {
            if (g_Seen.load(std::memory_order_relaxed) & what)
                return false;
            return (g_Seen.fetch_or(what, std::memory_order_relaxed) & what) == 0;
        }

        void NoteSeen(HookSeen what, const char* text)
        {
            if (FirstTime(what))
                LogShimA(LogLevel::Info, kComponent, "[AudioOutput] first %s", text);
        }

        bool IsActive()
        {
            return g_Active.load(std::memory_order_acquire) && !t_InShimCall;
        }

        // --- Guarded reads of what the game handed in ---------------------------
        // The originals validate their arguments and return an error for a bad
        // pointer; reading it here first must not turn that into a crash.

        bool CopyGuarded(void* to, const void* from, size_t bytes)
        {
            __try
            {
                std::memcpy(to, from, bytes);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        size_t DownmixGuarded(void* data, size_t bytes, const SampleFormat& format)
        {
            __try
            {
                return AudioOutputPolicy::DownmixStereoInPlace(data, bytes, format);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return 0;
            }
        }

        // --- Buffer tracking -----------------------------------------------------

        void NoteTableFull()
        {
            if (FirstTime(kSeenTableFull))
                LogShimA(LogLevel::Warn, kComponent,
                         "[AudioOutput] buffer table full; further buffers play at the game's own volume");
        }

        // Makes sure |self| has an entry. A buffer older than the hooks is
        // read once here; that is its game-set state, because the shim only
        // ever changes buffers it already tracks. False when the table is
        // full: the buffer is then left exactly as the game sets it.
        bool EnsureTracked(void* self, BufferState& state)
        {
            const uintptr_t key = reinterpret_cast<uintptr_t>(self);
            {
                ExclusiveLock lock(g_TableLock);
                if (g_Table->Lookup(key, state))
                    return true;
            }

            BufferState probed;
            LONG value = 0;
            {
                ShimCallScope scope;
                if (SUCCEEDED(Method<BufferGetLongFn>(self, kBufferGetVolumeSlot)(self, &value)) &&
                    AudioOutputPolicy::VolumeInRange(value))
                {
                    probed.volume.known = true;
                    probed.volume.requested = value;
                    probed.volume.applied = value;
                }
                value = 0;
                if (SUCCEEDED(Method<BufferGetLongFn>(self, kBufferGetPanSlot)(self, &value)) &&
                    AudioOutputPolicy::PanInRange(value))
                {
                    probed.pan.known = true;
                    probed.pan.requested = value;
                    probed.pan.applied = value;
                }
            }

            bool tracked = false;
            {
                ExclusiveLock lock(g_TableLock);
                g_Table->Adopt(key, probed);
                tracked = g_Table->Lookup(key, state);
            }
            if (!tracked)
                NoteTableFull();
            return tracked;
        }

        // A buffer made without a control never gets it, so the shim stops
        // trying; any other failure is retried at the next sync.
        SetOutcome OutcomeOf(HRESULT hr, Control control)
        {
            if (SUCCEEDED(hr))
                return SetOutcome::Succeeded;
            if (hr != kErrControlUnavailable)
                return SetOutcome::Failed;
            if (FirstTime(kSeenNoControl))
                LogShimA(LogLevel::Info, kComponent,
                         "[AudioOutput] first buffer without a %s control; such a buffer plays as the game set it",
                         control == Control::Volume ? "volume" : "pan");
            return SetOutcome::Unavailable;
        }

        void SyncControl(void* self, uint32_t serial, Control control, BufferSetLongFn setter)
        {
            const uintptr_t key = reinterpret_cast<uintptr_t>(self);
            const int32_t attenuation = g_Attenuation.load(std::memory_order_relaxed);
            const bool mono = g_Mono.load(std::memory_order_relaxed);
            PendingSet pending;
            {
                ExclusiveLock lock(g_TableLock);
                pending = g_Table->BeginSync(key, serial, control, attenuation, mono);
            }
            if (!pending.needed)
                return;
            HRESULT hr = E_FAIL;
            {
                ShimCallScope scope;
                hr = setter(self, pending.value);
            }
            const SetOutcome outcome = OutcomeOf(hr, control);
            ExclusiveLock lock(g_TableLock);
            g_Table->EndSet(key, serial, control, outcome, pending.value);
        }

        // Brings |self| to what the options call for. Called from the hooks
        // the game reaches for every live buffer (Play, a status poll once a
        // frame, and each write of streamed data), so a change in the
        // Options menu lands on sounds that are already playing. Costs two
        // table lookups when nothing changed.
        void SyncBuffer(void* self)
        {
            BufferState state;
            if (!EnsureTracked(self, state))
                return;
            SyncControl(self, state.serial, Control::Volume, g_RealBufferSetVolume);
            SyncControl(self, state.serial, Control::Pan, g_RealBufferSetPan);
        }

        // The game setting a volume or pan itself: remember what it asked,
        // send what the options make of it.
        HRESULT GameSet(void* self, Control control, LONG requested, LONG outgoing, BufferSetLongFn setter)
        {
            BufferState state;
            if (!EnsureTracked(self, state))
                return setter(self, requested);
            const uintptr_t key = reinterpret_cast<uintptr_t>(self);
            uint32_t serial = 0;
            {
                ExclusiveLock lock(g_TableLock);
                serial = g_Table->BeginGameSet(key, control, requested);
            }
            if (serial == 0)
                return setter(self, requested);
            HRESULT hr = E_FAIL;
            {
                ShimCallScope scope;
                hr = setter(self, outgoing);
            }
            const SetOutcome outcome = OutcomeOf(hr, control);
            ExclusiveLock lock(g_TableLock);
            g_Table->EndSet(key, serial, control, outcome, outgoing);
            return hr;
        }

        // --- IDirectSoundBuffer hooks ----------------------------------------------

        HRESULT __stdcall HookBufferSetVolume(void* self, LONG volume)
        {
            // A value DirectSound refuses goes on untouched and is still
            // refused (the soundtrack asks for one when its slider is on 0).
            if (!IsActive() || !AudioOutputPolicy::VolumeInRange(volume))
                return g_RealBufferSetVolume(self, volume);
            NoteSeen(kSeenSetVolume, "buffer volume set by the game");
            const LONG outgoing =
                AudioOutputPolicy::CombineVolume(volume, g_Attenuation.load(std::memory_order_relaxed));
            return GameSet(self, Control::Volume, volume, outgoing, g_RealBufferSetVolume);
        }

        HRESULT __stdcall HookBufferSetPan(void* self, LONG pan)
        {
            if (!IsActive() || !AudioOutputPolicy::PanInRange(pan))
                return g_RealBufferSetPan(self, pan);
            NoteSeen(kSeenSetPan, "buffer pan set by the game");
            const LONG outgoing = AudioOutputPolicy::CombinePan(pan, g_Mono.load(std::memory_order_relaxed));
            return GameSet(self, Control::Pan, pan, outgoing, g_RealBufferSetPan);
        }

        HRESULT __stdcall HookBufferGetStatus(void* self, DWORD* status)
        {
            if (IsActive())
            {
                NoteSeen(kSeenGetStatus, "buffer status poll (live changes reach playing sounds from here)");
                SyncBuffer(self);
            }
            return g_RealBufferGetStatus(self, status);
        }

        HRESULT __stdcall HookBufferPlay(void* self, DWORD reserved, DWORD priority, DWORD flags)
        {
            if (IsActive())
            {
                NoteSeen(kSeenPlay, "buffer play");
                // Before the first sample: a sound the game starts without
                // setting a volume must not begin at full volume.
                SyncBuffer(self);
            }
            return g_RealBufferPlay(self, reserved, priority, flags);
        }

        // Reads the buffer's sample format once and keeps it with the entry.
        bool FormatOf(void* self, SampleFormat& format)
        {
            BufferState state;
            if (!EnsureTracked(self, state))
                return false;
            if (state.formatProbed)
            {
                format = state.format;
                return true;
            }
            // Room for WAVEFORMATEXTENSIBLE; a larger format is left alone.
            alignas(4) unsigned char raw[64] = {};
            DWORD written = 0;
            SampleFormat read;
            HRESULT hr = E_FAIL;
            {
                ShimCallScope scope;
                hr = Method<BufferGetFormatFn>(self, kBufferGetFormatSlot)(self, raw, sizeof(raw), &written);
            }
            if (SUCCEEDED(hr))
            {
                WaveFormatEx wave;
                std::memcpy(&wave, raw, sizeof(wave));
                read.formatTag = wave.wFormatTag;
                read.channels = wave.nChannels;
                read.bitsPerSample = wave.wBitsPerSample;
                read.blockAlign = wave.nBlockAlign;
            }
            {
                ExclusiveLock lock(g_TableLock);
                g_Table->SetFormat(reinterpret_cast<uintptr_t>(self), state.serial, read);
            }
            format = read;
            return true;
        }

        HRESULT __stdcall HookBufferUnlock(void* self, void* first, DWORD firstBytes, void* second,
                                           DWORD secondBytes)
        {
            if (IsActive())
            {
                NoteSeen(kSeenUnlock, "buffer data written by the game");
                // A streamed buffer is written to all the time it plays.
                SyncBuffer(self);
                if (g_Mono.load(std::memory_order_relaxed))
                {
                    // The game has just written sample data into the locked
                    // region(s); fold it before DirectSound takes it. Only
                    // whole frames in each region: a region that is not a
                    // whole number of frames would split a frame across the
                    // wrap, and is left as written.
                    SampleFormat format;
                    if (FormatOf(self, format) && AudioOutputPolicy::CanDownmix(format) &&
                        firstBytes % format.blockAlign == 0 && secondBytes % format.blockAlign == 0)
                    {
                        size_t frames = 0;
                        if (first != nullptr && firstBytes != 0)
                            frames += DownmixGuarded(first, firstBytes, format);
                        if (second != nullptr && secondBytes != 0)
                            frames += DownmixGuarded(second, secondBytes, format);
                        if (frames != 0)
                            NoteSeen(kSeenDownmix, "stereo sample data folded to mono");
                    }
                }
            }
            return g_RealBufferUnlock(self, first, firstBytes, second, secondBytes);
        }

        ULONG __stdcall HookBufferRelease(void* self)
        {
            if (!IsActive())
                return g_RealBufferRelease(self);
            const uintptr_t key = reinterpret_cast<uintptr_t>(self);
            uint32_t serial = 0;
            {
                ExclusiveLock lock(g_TableLock);
                serial = g_Table->SerialOf(key);
            }
            const ULONG remaining = g_RealBufferRelease(self);
            if (remaining == 0 && serial != 0)
            {
                // Gone. The serial keeps this from removing a new buffer that
                // another thread was handed at the same address meanwhile.
                ExclusiveLock lock(g_TableLock);
                g_Table->EraseIfSerial(key, serial);
            }
            return remaining;
        }

        // --- IDirectSound hooks -----------------------------------------------------

        // True when |buffer| is of the class whose table is patched. Primary
        // buffers are another class and are never touched.
        bool IsTrackedClass(void* buffer)
        {
            void** vtable = nullptr;
            return CopyGuarded(&vtable, buffer, sizeof(vtable)) &&
                   vtable == g_BufferVtable.load(std::memory_order_acquire);
        }

        HRESULT __stdcall HookDeviceCreateSoundBuffer(void* self, const DsBufferDesc* desc, void** out, void* outer)
        {
            const HRESULT hr = g_RealDeviceCreateSoundBuffer(self, desc, out, outer);
            if (!IsActive() || FAILED(hr) || out == nullptr)
                return hr;
            void* created = nullptr;
            if (!CopyGuarded(&created, out, sizeof(created)) || created == nullptr)
                return hr;
            if (IsTrackedClass(created))
            {
                NoteSeen(kSeenCreate, "sound buffer created by the game");
                bool tracked = false;
                {
                    ExclusiveLock lock(g_TableLock);
                    tracked = g_Table->Created(reinterpret_cast<uintptr_t>(created));
                }
                if (!tracked)
                    NoteTableFull();
            }
            else
            {
                DWORD flags = kBufferCapsPrimary;
                if (desc != nullptr)
                    CopyGuarded(&flags, &desc->dwFlags, sizeof(flags));
                if ((flags & kBufferCapsPrimary) == 0 && FirstTime(kSeenOtherTable))
                    LogShimA(LogLevel::Warn, kComponent,
                             "[AudioOutput] a sound buffer of an unexpected class was created (flags 0x%08lX); "
                             "Master Volume and Mono Audio will not reach it",
                             static_cast<unsigned long>(flags));
            }
            return hr;
        }

        HRESULT __stdcall HookDeviceDuplicateSoundBuffer(void* self, void* source, void** out)
        {
            const HRESULT hr = g_RealDeviceDuplicateSoundBuffer(self, source, out);
            if (!IsActive() || FAILED(hr) || out == nullptr)
                return hr;
            void* created = nullptr;
            if (!CopyGuarded(&created, out, sizeof(created)) || created == nullptr || !IsTrackedClass(created))
                return hr;
            NoteSeen(kSeenDuplicate, "sound buffer duplicated by the game");
            // A duplicate plays at its source's settings, which may already
            // carry the master amount: copy the source's entry rather than
            // reading the duplicate back as if the game had set it.
            ExclusiveLock lock(g_TableLock);
            g_Table->Duplicated(reinterpret_cast<uintptr_t>(source), reinterpret_cast<uintptr_t>(created));
            return hr;
        }

        // --- Positional sound hooks ----------------------------------------------------

        AudioOutputPolicy::Vec3 ToVec3(const Ds3dVector& v)
        {
            AudioOutputPolicy::Vec3 out;
            out.x = v.x;
            out.y = v.y;
            out.z = v.z;
            return out;
        }

        Ds3dVector FromVec3(const AudioOutputPolicy::Vec3& v)
        {
            Ds3dVector out;
            out.x = v.x;
            out.y = v.y;
            out.z = v.z;
            return out;
        }

        HRESULT __stdcall HookListenerSetAllParameters(void* self, const Ds3dListener* params, DWORD apply)
        {
            if (IsActive() && params != nullptr)
            {
                Ds3dListener copy;
                if (CopyGuarded(&copy, params, sizeof(copy)) && copy.dwSize >= sizeof(Ds3dListener))
                {
                    NoteSeen(kSeenListener, "listener placed by the game");
                    ExclusiveLock lock(g_PoseLock);
                    g_Pose.position = ToVec3(copy.vPosition);
                    g_Pose.velocity = ToVec3(copy.vVelocity);
                    g_Pose.front = ToVec3(copy.vOrientFront);
                    g_PoseValid = true;
                }
            }
            return g_RealListenerSetAllParameters(self, params, apply);
        }

        HRESULT __stdcall HookBuffer3dSetAllParameters(void* self, const Ds3dBuffer* params, DWORD apply)
        {
            if (!IsActive() || params == nullptr)
                return g_RealBuffer3dSetAllParameters(self, params, apply);
            NoteSeen(kSeenBuffer3d, "positional sound placed by the game");
            if (!g_Mono.load(std::memory_order_relaxed))
                return g_RealBuffer3dSetAllParameters(self, params, apply);

            // The game places every playing positional sound once a frame,
            // after the listener, so turning Mono Audio off again puts each
            // one back where the game wants it on the next frame.
            Ds3dBuffer centred;
            if (!CopyGuarded(&centred, params, sizeof(centred)) || centred.dwSize < sizeof(Ds3dBuffer) ||
                centred.dwMode == kMode3dDisable ||
                (centred.dwMode != kMode3dNormal && centred.dwMode != kMode3dHeadRelative))
                return g_RealBuffer3dSetAllParameters(self, params, apply);
            // Pinned to the listener: already the same in both ears, and it
            // follows the listener by itself.
            if (centred.dwMode == kMode3dHeadRelative && AudioOutputPolicy::AtListener(ToVec3(centred.vPosition)))
                return g_RealBuffer3dSetAllParameters(self, params, apply);

            AudioOutputPolicy::ListenerPose pose;
            bool poseValid = false;
            {
                ExclusiveLock lock(g_PoseLock);
                pose = g_Pose;
                poseValid = g_PoseValid;
            }
            AudioOutputPolicy::Vec3 position;
            AudioOutputPolicy::Vec3 velocity;
            if (!poseValid ||
                !AudioOutputPolicy::CenterOnListener(ToVec3(centred.vPosition), ToVec3(centred.vVelocity),
                                                     centred.dwMode == kMode3dHeadRelative, pose, position,
                                                     velocity))
                return g_RealBuffer3dSetAllParameters(self, params, apply);

            // World values: "relative to the listener's head" is not read the
            // same way by every DirectSound implementation.
            centred.dwSize = sizeof(Ds3dBuffer);
            centred.vPosition = FromVec3(position);
            centred.vVelocity = FromVec3(velocity);
            centred.dwMode = kMode3dNormal;
            NoteSeen(kSeenCentred, "positional sound centred for Mono Audio");
            return g_RealBuffer3dSetAllParameters(self, &centred, apply);
        }

        // --- Install ---------------------------------------------------------------------

        bool ModuleRange(HMODULE module, uintptr_t& begin, uintptr_t& end)
        {
            const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
            if (dos == nullptr || dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0)
                return false;
            const auto* nt =
                reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const unsigned char*>(module) + dos->e_lfanew);
            if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.SizeOfImage == 0)
                return false;
            begin = reinterpret_cast<uintptr_t>(module);
            end = begin + nt->OptionalHeader.SizeOfImage;
            return true;
        }

        // An interface table as its module ships it: the whole table and
        // every method in it inside the one module that implements
        // DirectSound here. Anything else (a table built at run time, an
        // entry already redirected by someone else) is not patched.
        bool TableIsStock(void* object, size_t slotCount, uintptr_t begin, uintptr_t end)
        {
            void** vtable = *reinterpret_cast<void***>(object);
            const uintptr_t first = reinterpret_cast<uintptr_t>(vtable);
            if (first < begin || first >= end || (end - first) / sizeof(void*) < slotCount)
                return false;
            for (size_t slot = 0; slot < slotCount; ++slot)
            {
                const uintptr_t target = reinterpret_cast<uintptr_t>(vtable[slot]);
                if (target < begin || target >= end)
                    return false;
            }
            return true;
        }

        void ReleaseObject(void*& object)
        {
            if (object != nullptr)
            {
                Method<ReleaseFn>(object, kReleaseSlot)(object);
                object = nullptr;
            }
        }

        template <typename Fn>
        bool Patch(void* object, size_t slot, Fn hook, Fn& original, const char* name)
        {
            const ComVtablePatch::Result result =
                ComVtablePatch::PatchEntry(object, slot, hook, original, ComVtablePatch::OnForeignWrapper::Refuse);
            if (ComVtablePatch::Succeeded(result) && original != nullptr)
                return true;
            LogShimA(LogLevel::Error, kComponent, "[AudioOutput] could not redirect %s (result=%d)", name,
                     static_cast<int>(result));
            return false;
        }

        // The probe objects, so one place releases them on every way out.
        struct Probe
        {
            void* device = nullptr;
            void* buffer = nullptr;
            void* buffer3d = nullptr;
            void* primary = nullptr;
            void* listener = nullptr;
        };

        // The game's own top-level window, or the desktop window before it
        // exists. See OpenProbe for why the probe prefers the game's window.
        BOOL CALLBACK FindOwnTopLevelWindowCb(HWND window, LPARAM context)
        {
            DWORD pid = 0;
            GetWindowThreadProcessId(window, &pid);
            if (pid == GetCurrentProcessId() && IsWindowVisible(window) && GetWindow(window, GW_OWNER) == nullptr)
            {
                *reinterpret_cast<HWND*>(context) = window;
                return FALSE;
            }
            return TRUE;
        }

        HWND ProbeCooperativeWindow()
        {
            HWND window = nullptr;
            EnumWindows(FindOwnTopLevelWindowCb, reinterpret_cast<LPARAM>(&window));
            return window ? window : GetDesktopWindow();
        }

        // Opens a private device and fetches one object of each class whose
        // table is needed. The device makes no sound and is released again by
        // the caller. Returns what failed, or nullptr.
        const char* OpenProbe(HMODULE dsound, Probe& probe)
        {
            const auto create =
                reinterpret_cast<DirectSoundCreateFn>(GetProcAddress(dsound, "DirectSoundCreate"));
            if (create == nullptr)
                return "dsound.dll has no DirectSoundCreate";
            if (FAILED(create(nullptr, &probe.device, nullptr)) || probe.device == nullptr)
                return "no sound device could be opened";
            // The level the game itself asks for, on the game's own window.
            // Windows gives every caller its own device object, but an
            // implementation may hand out one shared device per sound card
            // (Wine does); the same level on the same window leaves such a
            // device as the game set it, where the desktop window would move
            // its focus (and focus muting) away from the game.
            if (FAILED(Method<DeviceSetCooperativeLevelFn>(probe.device, kDeviceSetCooperativeLevelSlot)(
                    probe.device, ProbeCooperativeWindow(), kCooperativeLevelExclusive)))
                return "the probe device refused its cooperative level";

            // A short silent mono buffer with the controls the game's sound
            // buffers have.
            WaveFormatEx format = {};
            format.wFormatTag = 1; // PCM
            format.nChannels = 1;
            format.nSamplesPerSec = 22050;
            format.wBitsPerSample = 16;
            format.nBlockAlign = 2;
            format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;
            DsBufferDesc desc = {};
            desc.dwSize = sizeof(desc);
            desc.dwFlags = kBufferCapsCtrl3d | kBufferCapsCtrlVolume;
            desc.dwBufferBytes = 4096;
            desc.lpwfxFormat = &format;
            const auto createBuffer =
                Method<DeviceCreateSoundBufferFn>(probe.device, kDeviceCreateSoundBufferSlot);
            if (FAILED(createBuffer(probe.device, &desc, &probe.buffer, nullptr)) || probe.buffer == nullptr)
                return "the probe sound buffer could not be created";
            if (FAILED(Method<QueryInterfaceFn>(probe.buffer, kQueryInterfaceSlot)(
                    probe.buffer, kIidDirectSound3DBuffer, &probe.buffer3d)) ||
                probe.buffer3d == nullptr)
                return "the probe buffer has no positional interface";

            DsBufferDesc primaryDesc = {};
            primaryDesc.dwSize = sizeof(primaryDesc);
            primaryDesc.dwFlags = kBufferCapsPrimary | kBufferCapsCtrl3d;
            if (FAILED(createBuffer(probe.device, &primaryDesc, &probe.primary, nullptr)) ||
                probe.primary == nullptr)
                return "the probe primary buffer could not be created";
            if (FAILED(Method<QueryInterfaceFn>(probe.primary, kQueryInterfaceSlot)(
                    probe.primary, kIidDirectSound3DListener, &probe.listener)) ||
                probe.listener == nullptr)
                return "the probe device has no listener";
            return nullptr;
        }

        void CloseProbe(Probe& probe)
        {
            ReleaseObject(probe.listener);
            ReleaseObject(probe.primary);
            ReleaseObject(probe.buffer3d);
            ReleaseObject(probe.buffer);
            ReleaseObject(probe.device);
        }

        // Returns what failed, or nullptr when every entry is redirected.
        // |retryLater| is set when nothing was tried because DirectSound is
        // not in the process yet.
        const char* InstallHooks(bool& retryLater)
        {
            retryLater = false;
            // Whatever the game itself reaches as "dsound.dll"; a proxy of
            // that name forwards DirectSoundCreate to the real one.
            const HMODULE dsound = GetModuleHandleW(L"dsound.dll");
            if (dsound == nullptr)
            {
                retryLater = true;
                return "dsound.dll is not loaded";
            }

            BufferTable* table = new (std::nothrow) BufferTable();
            if (table == nullptr)
                return "out of memory";

            Probe probe;
            const char* failure = OpenProbe(dsound, probe);
            if (failure == nullptr)
            {
                // The module that really implements the objects, found from
                // the buffer's own table rather than by name.
                HMODULE owner = nullptr;
                uintptr_t begin = 0;
                uintptr_t end = 0;
                if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                        reinterpret_cast<LPCWSTR>(*reinterpret_cast<void***>(probe.buffer)), &owner) ||
                    owner == nullptr || !ModuleRange(owner, begin, end))
                    failure = "the sound buffer's interface table belongs to no loaded module";
                else if (!TableIsStock(probe.device, kDeviceSlotCount, begin, end) ||
                         !TableIsStock(probe.buffer, kBufferSlotCount, begin, end) ||
                         !TableIsStock(probe.buffer3d, kBuffer3dSlotCount, begin, end) ||
                         !TableIsStock(probe.listener, kListenerSlotCount, begin, end))
                    failure = "a DirectSound interface table is not as its module ships it";
                else
                {
                    char path[MAX_PATH] = {};
                    const DWORD length = GetModuleFileNameA(owner, path, static_cast<DWORD>(sizeof(path)));
                    LogShimA(LogLevel::Info, kComponent, "[AudioOutput] DirectSound is implemented by %s",
                             length != 0 && length < sizeof(path) ? path : "(path not available)");
                }
            }

            if (failure == nullptr)
            {
                // Published before the first entry is redirected: a hook can
                // run on another thread the moment its entry is written, and
                // passes through until g_Active is set below.
                {
                    ExclusiveLock lock(g_TableLock);
                    g_Table = table;
                }
                g_BufferVtable.store(*reinterpret_cast<void***>(probe.buffer), std::memory_order_release);
                const bool patched =
                    Patch(probe.buffer, kBufferSetVolumeSlot, &HookBufferSetVolume, g_RealBufferSetVolume,
                          "IDirectSoundBuffer::SetVolume") &&
                    Patch(probe.buffer, kBufferSetPanSlot, &HookBufferSetPan, g_RealBufferSetPan,
                          "IDirectSoundBuffer::SetPan") &&
                    Patch(probe.buffer, kBufferGetStatusSlot, &HookBufferGetStatus, g_RealBufferGetStatus,
                          "IDirectSoundBuffer::GetStatus") &&
                    Patch(probe.buffer, kBufferPlaySlot, &HookBufferPlay, g_RealBufferPlay,
                          "IDirectSoundBuffer::Play") &&
                    Patch(probe.buffer, kBufferUnlockSlot, &HookBufferUnlock, g_RealBufferUnlock,
                          "IDirectSoundBuffer::Unlock") &&
                    Patch(probe.buffer, kReleaseSlot, &HookBufferRelease, g_RealBufferRelease,
                          "IDirectSoundBuffer::Release") &&
                    Patch(probe.device, kDeviceCreateSoundBufferSlot, &HookDeviceCreateSoundBuffer,
                          g_RealDeviceCreateSoundBuffer, "IDirectSound::CreateSoundBuffer") &&
                    Patch(probe.device, kDeviceDuplicateSoundBufferSlot, &HookDeviceDuplicateSoundBuffer,
                          g_RealDeviceDuplicateSoundBuffer, "IDirectSound::DuplicateSoundBuffer") &&
                    Patch(probe.buffer3d, kBuffer3dSetAllParametersSlot, &HookBuffer3dSetAllParameters,
                          g_RealBuffer3dSetAllParameters, "IDirectSound3DBuffer::SetAllParameters") &&
                    Patch(probe.listener, kListenerSetAllParametersSlot, &HookListenerSetAllParameters,
                          g_RealListenerSetAllParameters, "IDirectSound3DListener::SetAllParameters");
                if (!patched)
                {
                    // Entries already redirected stay redirected and pass
                    // through for good, because g_Active is never set.
                    failure = "an interface entry could not be redirected";
                }
            }
            else
            {
                delete table;
            }

            // Released while the hooks still pass through, so the probe's own
            // buffer never enters the table.
            CloseProbe(probe);
            return failure;
        }

        // Attaches on first need. True when the hooks are in place.
        bool EnsureInstalled()
        {
            if (g_InstallState.load(std::memory_order_acquire) == static_cast<int>(InstallState::Installed))
                return true;
            ExclusiveLock lock(g_InstallLock);
            const int state = g_InstallState.load(std::memory_order_acquire);
            if (state != static_cast<int>(InstallState::NotTried))
                return state == static_cast<int>(InstallState::Installed);

            bool retryLater = false;
            const char* failure = InstallHooks(retryLater);
            if (failure != nullptr && retryLater)
            {
                // Nothing was touched; the next settings change tries again.
                if (FirstTime(kSeenNotLoaded))
                    LogShimA(LogLevel::Warn, kComponent, "[AudioOutput] not attached yet: %s", failure);
                return false;
            }
            if (failure != nullptr)
            {
                g_InstallState.store(static_cast<int>(InstallState::Failed), std::memory_order_release);
                LogShimA(LogLevel::Error, kComponent,
                         "[AudioOutput] not attached: %s. Master Volume and Mono Audio have no effect this session",
                         failure);
                Hooks::MarkOptionHookFailed(
                    "MasterVolume", "Unavailable: could not attach to the game's sound output (see openshim.log).");
                Hooks::MarkOptionHookFailed(
                    "MonoAudio", "Unavailable: could not attach to the game's sound output (see openshim.log).");
                return false;
            }
            g_Active.store(true, std::memory_order_release);
            g_InstallState.store(static_cast<int>(InstallState::Installed), std::memory_order_release);
            LogShimA(LogLevel::Info, kComponent,
                     "[AudioOutput] attached to DirectSound (buffer, device, positional buffer and listener tables)");
            return true;
        }

        // --- Settings ----------------------------------------------------------------------

        struct Settings
        {
            uint32_t percent = AudioOutputPolicy::kMasterPercentDefault;
            bool mono = false;
        };

        // A value that does not parse leaves that option at its default
        // rather than guessing.
        Settings ReadSettings()
        {
            Settings settings;
            std::string text;
            if (TryGetUserConfigString("Audio", "MasterVolume", text) &&
                !AudioOutputPolicy::ParseMasterPercent(text.c_str(), settings.percent))
            {
                // Every live Options change re-reads these keys; say it once
                // per refused value, not once per change.
                static std::string lastRefused;
                if (text != lastRefused)
                {
                    lastRefused = text;
                    LogShimA(LogLevel::Warn, kComponent,
                             "[AudioOutput] [Audio] MasterVolume=\"%s\" ignored (accepted 0 to 100); using 100",
                             text.c_str());
                }
                settings.percent = AudioOutputPolicy::kMasterPercentDefault;
            }
            text.clear();
            if (TryGetUserConfigString("Audio", "MonoAudio", text) &&
                !BoolToken::TryParse(text, settings.mono))
            {
                static std::string lastRefused;
                if (text != lastRefused)
                {
                    lastRefused = text;
                    LogShimA(LogLevel::Warn, kComponent,
                             "[AudioOutput] [Audio] MonoAudio=\"%s\" ignored (accepted 0/1, on/off); using 0",
                             text.c_str());
                }
                settings.mono = false;
            }
            return settings;
        }

        bool IsDefault(const Settings& settings)
        {
            return settings.percent >= AudioOutputPolicy::kMasterPercentMax && !settings.mono;
        }

        // Publishes |settings| to the hooks. Buffers follow at their next
        // Play or status poll, positional sounds on the next frame.
        void ApplySettings(const Settings& settings, bool logChange)
        {
            // Stock until an option first leaves its default.
            if (!IsDefault(settings))
                EnsureInstalled();

            const uint32_t previousPercent = g_Percent.exchange(settings.percent, std::memory_order_relaxed);
            g_Attenuation.store(AudioOutputPolicy::MasterAttenuation(settings.percent), std::memory_order_relaxed);
            const bool previousMono = g_Mono.exchange(settings.mono, std::memory_order_relaxed);
            if (!logChange || (previousPercent == settings.percent && previousMono == settings.mono))
                return;
            const bool attached = g_Active.load(std::memory_order_acquire);
            LogShimA(attached || IsDefault(settings) ? LogLevel::Info : LogLevel::Warn, kComponent,
                     "[AudioOutput] Master Volume %u%% (%ld hundredths of a dB), Mono Audio %s%s",
                     settings.percent, static_cast<long>(AudioOutputPolicy::MasterAttenuation(settings.percent)),
                     settings.mono ? "on" : "off", attached || IsDefault(settings) ? "" : " (not attached: no effect)");
        }
    }

    namespace AudioOutput
    {
        void ReloadConfig()
        {
            ExclusiveLock lock(g_ConfigLock);
            ApplySettings(ReadSettings(), true);
        }
    }

    void InitializeAudioOutput()
    {
        ExclusiveLock lock(g_ConfigLock);
        const Settings settings = ReadSettings();
        ApplySettings(settings, false);
        if (IsDefault(settings))
            LogShimA(LogLevel::Info, kComponent,
                     "[AudioOutput] defaults ([Audio] MasterVolume = 100, MonoAudio = 0); not attached");
        else
            LogShimA(LogLevel::Info, kComponent, "[AudioOutput] Master Volume %u%%, Mono Audio %s from [Audio]",
                     settings.percent, settings.mono ? "on" : "off");
    }

    void ShutdownAudioOutput()
    {
        // The tables keep pointing at the hooks, which pass through from
        // here on. The buffer table is not freed: another thread may be in
        // a hook.
        g_Active.store(false, std::memory_order_release);
    }
}
