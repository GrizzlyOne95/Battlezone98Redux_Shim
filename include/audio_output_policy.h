#pragma once
// audio_output_policy.h
// Pure rules for [Audio] MasterVolume and [Audio] MonoAudio
// (src/patches/audio_output.cpp, #1479). No Windows calls, so
// tests/audio_output_policy_tests.cpp can exercise them directly.
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// The game plays everything (effects, voices, the soundtrack and videos)
// through DirectSound buffers. Volumes there are hundredths of a decibel,
// 0 (full) down to -10000 (silent), and pans are -10000 (left) to 10000
// (right). The rules here say what a buffer should be set to for the current
// options; the hook layer asks them and makes the calls.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

namespace BZROpenShim
{
    namespace AudioOutputPolicy
    {
        constexpr int32_t kVolumeMax = 0;        // DSBVOLUME_MAX
        constexpr int32_t kVolumeMin = -10000;   // DSBVOLUME_MIN
        constexpr int32_t kPanCenter = 0;        // DSBPAN_CENTER
        constexpr uint32_t kMasterPercentDefault = 100;
        constexpr uint32_t kMasterPercentMax = 100;

        // "0" .. "100", spaces around it allowed. False for anything else (a
        // sign, a fraction, a trailing % or text, a number above 100); the
        // output is left alone then.
        inline bool ParseMasterPercent(const char* text, uint32_t& outPercent)
        {
            if (text == nullptr)
                return false;
            while (*text == ' ' || *text == '\t')
                ++text;
            if (*text < '0' || *text > '9')
                return false;
            char* end = nullptr;
            const unsigned long value = std::strtoul(text, &end, 10);
            if (end == text)
                return false;
            while (*end == ' ' || *end == '\t')
                ++end;
            if (*end != '\0')
                return false;
            if (value > kMasterPercentMax)
                return false;
            outPercent = static_cast<uint32_t>(value);
            return true;
        }

        // Hundredths of a decibel the master takes off every buffer. It is
        // the game's own slider law: a stock volume slider on notch n of 10
        // sets 800 * log2(n / 10), so Master Volume at 50% sounds like moving
        // Music, Effects and Voice from 10 to 5 together. 100 is no change and
        // 0 is silence.
        inline int32_t MasterAttenuation(uint32_t percent)
        {
            if (percent >= kMasterPercentMax)
                return 0;
            if (percent == 0)
                return kVolumeMin;
            const double hundredthsDb = 800.0 * std::log2(static_cast<double>(percent) / 100.0);
            const int32_t rounded = static_cast<int32_t>(std::lround(hundredthsDb));
            return rounded < kVolumeMin ? kVolumeMin : rounded;
        }

        // True for a volume DirectSound accepts.
        inline bool VolumeInRange(int32_t volume)
        {
            return volume >= kVolumeMin && volume <= kVolumeMax;
        }

        // The volume to hand DirectSound when the game asked for |requested|.
        // A request DirectSound refuses is handed on untouched so it is still
        // refused, as in the stock game (the soundtrack asks for an invalid
        // volume when its slider is on 0).
        inline int32_t CombineVolume(int32_t requested, int32_t masterAttenuation)
        {
            if (!VolumeInRange(requested))
                return requested;
            const int64_t combined = static_cast<int64_t>(requested) + masterAttenuation;
            if (combined < kVolumeMin)
                return kVolumeMin;
            if (combined > kVolumeMax)
                return kVolumeMax;
            return static_cast<int32_t>(combined);
        }

        // The pan to hand DirectSound when the game asked for |requested|.
        inline int32_t CombinePan(int32_t requested, bool mono)
        {
            return mono ? kPanCenter : requested;
        }

        // What is known about a buffer's sample format.
        struct SampleFormat
        {
            uint16_t formatTag = 0;      // 1 = PCM
            uint16_t channels = 0;
            uint16_t bitsPerSample = 0;
            uint16_t blockAlign = 0;
        };

        // Only plain 8- or 16-bit stereo PCM is mixed down. Mono buffers need
        // nothing, and anything else is left alone rather than guessed at.
        inline bool CanDownmix(const SampleFormat& format)
        {
            if (format.formatTag != 1 || format.channels != 2)
                return false;
            if (format.bitsPerSample != 8 && format.bitsPerSample != 16)
                return false;
            return format.blockAlign == format.channels * (format.bitsPerSample / 8);
        }

        // Replaces left and right of every whole frame in |data| with their
        // average. Bytes after the last whole frame are left alone. Returns
        // the number of frames changed; 0 when the format is not one
        // CanDownmix accepts.
        inline size_t DownmixStereoInPlace(void* data, size_t bytes, const SampleFormat& format)
        {
            if (data == nullptr || !CanDownmix(format))
                return 0;
            unsigned char* cursor = static_cast<unsigned char*>(data);
            const size_t frames = bytes / format.blockAlign;
            if (format.bitsPerSample == 16)
            {
                for (size_t frame = 0; frame < frames; ++frame, cursor += 4)
                {
                    int16_t left = 0;
                    int16_t right = 0;
                    std::memcpy(&left, cursor, sizeof(left));
                    std::memcpy(&right, cursor + 2, sizeof(right));
                    const int16_t mixed =
                        static_cast<int16_t>((static_cast<int32_t>(left) + static_cast<int32_t>(right)) / 2);
                    std::memcpy(cursor, &mixed, sizeof(mixed));
                    std::memcpy(cursor + 2, &mixed, sizeof(mixed));
                }
            }
            else
            {
                // 8-bit PCM is unsigned, centred on 128.
                for (size_t frame = 0; frame < frames; ++frame, cursor += 2)
                {
                    const unsigned char mixed =
                        static_cast<unsigned char>((static_cast<unsigned>(cursor[0]) + cursor[1]) / 2);
                    cursor[0] = mixed;
                    cursor[1] = mixed;
                }
            }
            return frames;
        }

        struct Vec3
        {
            float x = 0.0f;
            float y = 0.0f;
            float z = 0.0f;
        };

        struct ListenerPose
        {
            Vec3 position;
            Vec3 velocity;
            Vec3 front;
        };

        namespace Detail
        {
            inline bool Finite(const Vec3& v)
            {
                return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
            }
            inline Vec3 Sub(const Vec3& a, const Vec3& b)
            {
                Vec3 out;
                out.x = a.x - b.x;
                out.y = a.y - b.y;
                out.z = a.z - b.z;
                return out;
            }
            inline Vec3 AddScaled(const Vec3& a, const Vec3& direction, float scale)
            {
                Vec3 out;
                out.x = a.x + direction.x * scale;
                out.y = a.y + direction.y * scale;
                out.z = a.z + direction.z * scale;
                return out;
            }
            inline float Dot(const Vec3& a, const Vec3& b)
            {
                return a.x * b.x + a.y * b.y + a.z * b.z;
            }
        }

        // Mono for a positional (3D) sound: put it straight ahead of the
        // listener at the distance it really is, so it keeps its loudness
        // over distance but is no longer louder in one ear. The speed it
        // closes or opens at is kept for the pitch shift. |headRelative| says
        // the sound's own position and velocity are already relative to the
        // listener. The results are world values (not head relative).
        // False, with the outputs untouched, when the inputs are not usable;
        // the caller then hands the game's own values on.
        inline bool CenterOnListener(const Vec3& sourcePosition, const Vec3& sourceVelocity, bool headRelative,
                                     const ListenerPose& listener, Vec3& outPosition, Vec3& outVelocity)
        {
            if (!Detail::Finite(sourcePosition) || !Detail::Finite(sourceVelocity) ||
                !Detail::Finite(listener.position) || !Detail::Finite(listener.velocity) ||
                !Detail::Finite(listener.front))
                return false;

            const float frontLength = std::sqrt(Detail::Dot(listener.front, listener.front));
            if (!(frontLength > 1.0e-6f) || !std::isfinite(frontLength))
                return false;
            Vec3 front;
            front.x = listener.front.x / frontLength;
            front.y = listener.front.y / frontLength;
            front.z = listener.front.z / frontLength;

            const Vec3 offset = headRelative ? sourcePosition : Detail::Sub(sourcePosition, listener.position);
            const Vec3 relativeVelocity =
                headRelative ? sourceVelocity : Detail::Sub(sourceVelocity, listener.velocity);
            const float distance = std::sqrt(Detail::Dot(offset, offset));
            if (!std::isfinite(distance))
                return false;

            // Positive when the sound is moving away from the listener.
            float radialSpeed = 0.0f;
            if (distance > 1.0e-6f)
                radialSpeed = Detail::Dot(relativeVelocity, offset) / distance;
            if (!std::isfinite(radialSpeed))
                return false;

            outPosition = Detail::AddScaled(listener.position, front, distance);
            outVelocity = Detail::AddScaled(listener.velocity, front, radialSpeed);
            return Detail::Finite(outPosition) && Detail::Finite(outVelocity);
        }

        // A head-relative sound sitting on the listener is already the same
        // in both ears and follows the listener by itself.
        inline bool AtListener(const Vec3& headRelativePosition)
        {
            return Detail::Finite(headRelativePosition) &&
                   Detail::Dot(headRelativePosition, headRelativePosition) < 1.0e-6f;
        }

        // A value DirectSound never holds, recorded as "what the buffer is
        // set to" when that is not known for certain; the next sync then
        // sets it again.
        constexpr int32_t kVolumeUnset = kVolumeMax + 1;
        constexpr int32_t kPanLeft = -10000;     // DSBPAN_LEFT
        constexpr int32_t kPanRight = 10000;     // DSBPAN_RIGHT
        constexpr int32_t kPanUnset = kPanRight + 1;

        inline bool PanInRange(int32_t pan)
        {
            return pan >= kPanLeft && pan <= kPanRight;
        }

        enum class Control
        {
            Volume,
            Pan,
        };

        // One control of one buffer: what the game asked for, and what
        // DirectSound was last given.
        struct ControlState
        {
            // False when DirectSound refused the control (a buffer created
            // without it): the shim then never sets it.
            bool known = false;
            int32_t requested = 0;
            int32_t applied = 0;
            // Set calls on this control that have started and not returned,
            // and whether two of them have overlapped; see BufferTable.
            uint32_t inFlight = 0;
            bool contended = false;
        };

        struct BufferState
        {
            uint32_t serial = 0;
            ControlState volume;
            ControlState pan;
            bool formatProbed = false;
            SampleFormat format;
        };

        // How a set call on a buffer ended.
        enum class SetOutcome
        {
            Succeeded,
            // The buffer was created without this control. It never will
            // have it, so the shim stops setting it.
            Unavailable,
            // Anything else (a lost buffer, for one). What the buffer holds
            // is no longer certain; the next sync sets it again.
            Failed,
        };

        // What a sync has to send for one control, if anything.
        struct PendingSet
        {
            bool needed = false;
            int32_t value = 0;
        };

        // The buffers seen so far, keyed by interface pointer. Not thread
        // safe: the hook layer holds its lock around every call here, and
        // never across a call into DirectSound.
        //
        // An entry is only ever used while the game itself is inside a call
        // on that buffer, so a stale entry is never dereferenced; the serial
        // keeps a late update for a released buffer from touching a newer
        // one that landed on the same address.
        //
        // Because the lock is not held across DirectSound calls, two threads
        // can be setting the same control at once (the game from one, a sync
        // from another). Every set is therefore bracketed by a Begin call and
        // EndSet. When two overlap, which value DirectSound kept is unknown,
        // so neither result is recorded: the control is marked unset and the
        // next sync, running alone, settles it on the game's latest request.
        class BufferTable
        {
        public:
            explicit BufferTable(size_t capacity = 4096) : m_Capacity(capacity) {}

            // A buffer DirectSound has just created: full volume, centred.
            // Replaces whatever an earlier buffer left at that address.
            // False when the table is full (the buffer is then untracked and
            // the hooks leave it alone).
            bool Created(uintptr_t key)
            {
                BufferState fresh;
                fresh.volume.known = true;
                fresh.volume.requested = kVolumeMax;
                fresh.volume.applied = kVolumeMax;
                fresh.pan.known = true;
                fresh.pan.requested = kPanCenter;
                fresh.pan.applied = kPanCenter;
                return Insert(key, fresh);
            }

            // A duplicate starts with what the game asked of its source.
            // What DirectSound gave the copy is not taken on trust: both
            // controls are marked unset, so its first sync sets them. An
            // unknown source leaves the duplicate untracked and clears
            // whatever was at its address.
            bool Duplicated(uintptr_t sourceKey, uintptr_t newKey)
            {
                const auto source = m_Entries.find(sourceKey);
                if (source == m_Entries.end())
                {
                    m_Entries.erase(newKey);
                    return false;
                }
                BufferState copy = source->second;
                ClearInFlight(copy);
                copy.volume.applied = kVolumeUnset;
                copy.pan.applied = kPanUnset;
                return Insert(newKey, copy);
            }

            // A buffer older than the hooks, seen for the first time with the
            // values just read from it. Added only when nothing is tracked at
            // that address yet. False when nothing was added.
            bool Adopt(uintptr_t key, const BufferState& probed)
            {
                if (m_Entries.find(key) != m_Entries.end())
                    return false;
                BufferState copy = probed;
                ClearInFlight(copy);
                return Insert(key, copy);
            }

            bool Lookup(uintptr_t key, BufferState& out) const
            {
                const auto found = m_Entries.find(key);
                if (found == m_Entries.end())
                    return false;
                out = found->second;
                return true;
            }

            uint32_t SerialOf(uintptr_t key) const
            {
                const auto found = m_Entries.find(key);
                return found == m_Entries.end() ? 0 : found->second.serial;
            }

            // The game is about to set |control| to |requested| (a value
            // DirectSound accepts). Records the request and returns the
            // buffer's serial for EndSet; 0 when the buffer is not tracked.
            uint32_t BeginGameSet(uintptr_t key, Control control, int32_t requested)
            {
                const auto found = m_Entries.find(key);
                if (found == m_Entries.end())
                    return 0;
                ControlState& state = Pick(found->second, control);
                state.requested = requested;
                Enter(state);
                return found->second.serial;
            }

            // What a sync must send so |control| is what the options call for
            // (|attenuation| for the volume, |mono| for the pan) given the
            // game's latest request, read here under the caller's lock so a
            // request recorded a moment ago is never missed. Nothing when
            // the buffer is gone or replaced, the control is not known, or
            // it is already there. When something is needed, EndSet must
            // follow.
            PendingSet BeginSync(uintptr_t key, uint32_t serial, Control control, int32_t attenuation, bool mono)
            {
                PendingSet pending;
                const auto found = m_Entries.find(key);
                if (found == m_Entries.end() || found->second.serial != serial)
                    return pending;
                ControlState& state = Pick(found->second, control);
                if (!state.known)
                    return pending;
                const int32_t desired = control == Control::Volume ? CombineVolume(state.requested, attenuation)
                                                                   : CombinePan(state.requested, mono);
                if (state.applied == desired)
                    return pending;
                pending.needed = true;
                pending.value = desired;
                Enter(state);
                return pending;
            }

            // The set that BeginGameSet or BeginSync announced has returned,
            // having sent |applied|.
            void EndSet(uintptr_t key, uint32_t serial, Control control, SetOutcome outcome, int32_t applied)
            {
                const auto found = m_Entries.find(key);
                if (found == m_Entries.end() || serial == 0 || found->second.serial != serial)
                    return;
                ControlState& state = Pick(found->second, control);
                if (state.inFlight == 0)
                    return;
                --state.inFlight;
                if (state.contended)
                {
                    state.applied = control == Control::Volume ? kVolumeUnset : kPanUnset;
                    if (state.inFlight == 0)
                        state.contended = false;
                    return;
                }
                if (outcome == SetOutcome::Succeeded)
                {
                    state.known = true;
                    state.applied = applied;
                }
                else if (outcome == SetOutcome::Unavailable)
                {
                    state.known = false;
                }
                else if (state.known)
                {
                    state.applied = control == Control::Volume ? kVolumeUnset : kPanUnset;
                }
            }

            void SetFormat(uintptr_t key, uint32_t serial, const SampleFormat& format)
            {
                const auto found = m_Entries.find(key);
                if (found == m_Entries.end() || found->second.serial != serial)
                    return;
                found->second.formatProbed = true;
                found->second.format = format;
            }

            // Forgets a released buffer, unless a newer one took its address
            // since |serial| was read.
            void EraseIfSerial(uintptr_t key, uint32_t serial)
            {
                const auto found = m_Entries.find(key);
                if (found != m_Entries.end() && found->second.serial == serial)
                    m_Entries.erase(found);
            }

            size_t Size() const { return m_Entries.size(); }

        private:
            static ControlState& Pick(BufferState& state, Control control)
            {
                return control == Control::Volume ? state.volume : state.pan;
            }

            static void Enter(ControlState& state)
            {
                if (state.inFlight != 0)
                    state.contended = true;
                ++state.inFlight;
            }

            static void ClearInFlight(BufferState& state)
            {
                state.volume.inFlight = 0;
                state.volume.contended = false;
                state.pan.inFlight = 0;
                state.pan.contended = false;
            }

            bool Insert(uintptr_t key, BufferState& state)
            {
                const auto found = m_Entries.find(key);
                if (found == m_Entries.end() && m_Entries.size() >= m_Capacity)
                    return false;
                ++m_NextSerial;
                if (m_NextSerial == 0)
                    ++m_NextSerial;
                state.serial = m_NextSerial;
                m_Entries[key] = state;
                return true;
            }

            std::unordered_map<uintptr_t, BufferState> m_Entries;
            size_t m_Capacity;
            uint32_t m_NextSerial = 0;
        };
    }
}
