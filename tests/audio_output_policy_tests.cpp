// Master volume and mono audio rules ([Audio] MasterVolume / MonoAudio,
// #1479). Pure logic: no engine, no game, no Win32.

#include "audio_output_policy.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include "test_check.h"

using OpenShimTest::Check;
using namespace BZROpenShim::AudioOutputPolicy;

namespace
{
    bool Near(float a, float b, float tolerance = 1.0e-3f)
    {
        return std::fabs(a - b) <= tolerance;
    }

    void TestParseMaster()
    {
        uint32_t percent = 777;
        Check(ParseMasterPercent("100", percent) && percent == 100, "100");
        Check(ParseMasterPercent("0", percent) && percent == 0, "0");
        Check(ParseMasterPercent(" 50 ", percent) && percent == 50, "50 with spaces");
        Check(ParseMasterPercent("75\t", percent) && percent == 75, "75 with tab");
        Check(ParseMasterPercent("007", percent) && percent == 7, "leading zeros");

        percent = 777;
        Check(!ParseMasterPercent(nullptr, percent), "null refused");
        Check(!ParseMasterPercent("", percent), "empty refused");
        Check(!ParseMasterPercent("101", percent), "above 100 refused");
        Check(!ParseMasterPercent("-5", percent), "negative refused");
        Check(!ParseMasterPercent("+5", percent), "sign refused");
        Check(!ParseMasterPercent("50%", percent), "percent sign refused");
        Check(!ParseMasterPercent("0.5", percent), "fraction refused");
        Check(!ParseMasterPercent("loud", percent), "text refused");
        Check(!ParseMasterPercent("99999999999999999999", percent), "overflow refused");
        Check(percent == 777, "a refused value leaves the output alone");
    }

    void TestAttenuation()
    {
        Check(MasterAttenuation(100) == 0, "100% changes nothing");
        Check(MasterAttenuation(150) == 0, "above 100% changes nothing");
        Check(MasterAttenuation(0) == kVolumeMin, "0% is silence");
        // Same law as a stock slider: half way is 800 hundredths of a dB.
        Check(MasterAttenuation(50) == -800, "50% matches a stock slider on 5 of 10");
        Check(MasterAttenuation(25) == -1600, "25% is two halvings");
        Check(MasterAttenuation(10) >= -2659 && MasterAttenuation(10) <= -2657, "10% matches a stock slider on 1");
        int32_t previous = MasterAttenuation(1);
        Check(previous > kVolumeMin && previous < 0, "1% is quiet, not silent");
        for (uint32_t percent = 2; percent <= 100; ++percent)
        {
            const int32_t current = MasterAttenuation(percent);
            Check(current > previous, "louder for every step up");
            previous = current;
        }
    }

    void TestCombine()
    {
        Check(CombineVolume(0, 0) == 0, "full volume, no master");
        Check(CombineVolume(-300, 0) == -300, "master at 100% leaves the request alone");
        Check(CombineVolume(-300, -800) == -1100, "attenuations add");
        Check(CombineVolume(-9500, -800) == kVolumeMin, "clamped at silence");
        Check(CombineVolume(kVolumeMin, -800) == kVolumeMin, "silent stays silent");
        Check(CombineVolume(0, kVolumeMin) == kVolumeMin, "muted master silences full volume");
        Check(CombineVolume(-10, 500) == 0, "never above full volume");
        // Requests DirectSound refuses go through untouched, so they are
        // still refused.
        const int32_t lowest = std::numeric_limits<int32_t>::min();
        Check(CombineVolume(lowest, -800) == lowest, "invalid low request untouched (no overflow)");
        Check(CombineVolume(-10001, -800) == -10001, "just below the floor untouched");
        Check(CombineVolume(1, -800) == 1, "above full volume untouched");
        Check(VolumeInRange(0) && VolumeInRange(kVolumeMin) && !VolumeInRange(1) && !VolumeInRange(-10001),
              "range edges");

        Check(CombinePan(-4000, false) == -4000, "stereo keeps the pan");
        Check(CombinePan(-4000, true) == 0, "mono centres the pan");
        Check(CombinePan(10000, true) == 0, "mono centres a hard right pan");
    }

    SampleFormat Pcm(uint16_t channels, uint16_t bits)
    {
        SampleFormat format;
        format.formatTag = 1;
        format.channels = channels;
        format.bitsPerSample = bits;
        format.blockAlign = static_cast<uint16_t>(channels * (bits / 8));
        return format;
    }

    void TestDownmix()
    {
        Check(CanDownmix(Pcm(2, 16)), "16-bit stereo");
        Check(CanDownmix(Pcm(2, 8)), "8-bit stereo");
        Check(!CanDownmix(Pcm(1, 16)), "mono needs nothing");
        Check(!CanDownmix(Pcm(6, 16)), "surround left alone");
        Check(!CanDownmix(Pcm(2, 24)), "24-bit left alone");
        SampleFormat odd = Pcm(2, 16);
        odd.blockAlign = 6;
        Check(!CanDownmix(odd), "unexpected block size left alone");
        SampleFormat floating = Pcm(2, 16);
        floating.formatTag = 3;
        Check(!CanDownmix(floating), "non-PCM left alone");

        int16_t samples[] = { 1000, -1000, 32767, 32767, -32768, -32768, 32767, -32768, 100, 301, 7, 9 };
        // 5 whole frames and 2 bytes of a sixth.
        const size_t frames = DownmixStereoInPlace(samples, 5 * 4 + 2, Pcm(2, 16));
        Check(frames == 5, "whole frames only");
        Check(samples[0] == 0 && samples[1] == 0, "opposite channels cancel");
        Check(samples[2] == 32767 && samples[3] == 32767, "full scale positive survives");
        Check(samples[4] == -32768 && samples[5] == -32768, "full scale negative survives");
        Check(samples[6] == 0 && samples[7] == 0, "extremes average without overflow");
        Check(samples[8] == 200 && samples[9] == 200, "average of 100 and 301");
        Check(samples[10] == 7 && samples[11] == 9, "the partial frame is left alone");

        unsigned char bytes[] = { 0, 255, 128, 128, 200, 100, 9 };
        Check(DownmixStereoInPlace(bytes, sizeof(bytes), Pcm(2, 8)) == 3, "8-bit frames");
        Check(bytes[0] == 127 && bytes[1] == 127, "8-bit extremes meet in the middle");
        Check(bytes[2] == 128 && bytes[3] == 128, "8-bit silence stays silence");
        Check(bytes[4] == 150 && bytes[5] == 150, "8-bit average");
        Check(bytes[6] == 9, "8-bit odd byte left alone");

        int16_t mono[] = { 5, 6 };
        Check(DownmixStereoInPlace(mono, sizeof(mono), Pcm(1, 16)) == 0 && mono[0] == 5 && mono[1] == 6,
              "mono data is not touched");
        Check(DownmixStereoInPlace(nullptr, 64, Pcm(2, 16)) == 0, "null data");
        Check(DownmixStereoInPlace(samples, 0, Pcm(2, 16)) == 0, "no bytes");
    }

    Vec3 V(float x, float y, float z)
    {
        Vec3 out;
        out.x = x;
        out.y = y;
        out.z = z;
        return out;
    }

    void TestCenterOnListener()
    {
        Check(AtListener(V(0.0f, 0.0f, 0.0f)) && AtListener(V(0.0001f, 0.0f, 0.0f)),
              "a head-relative sound on the listener is already centred");
        Check(!AtListener(V(0.0f, 0.0f, 0.5f)) && !AtListener(V(3.0f, 0.0f, 0.0f)),
              "a head-relative sound off to one side is not");
        Check(!AtListener(V(std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f)), "a NaN position is not usable");

        ListenerPose listener;
        listener.position = V(10.0f, 0.0f, 0.0f);
        listener.velocity = V(0.0f, 0.0f, 0.0f);
        listener.front = V(0.0f, 0.0f, 2.0f);  // not unit length on purpose

        Vec3 position;
        Vec3 velocity;
        // 30 units to the listener's right, moving away at 5.
        Check(CenterOnListener(V(40.0f, 0.0f, 0.0f), V(5.0f, 0.0f, 0.0f), false, listener, position, velocity),
              "plain case accepted");
        Check(Near(position.x, 10.0f) && Near(position.y, 0.0f) && Near(position.z, 30.0f),
              "straight ahead at the same distance");
        Check(Near(velocity.x, 0.0f) && Near(velocity.z, 5.0f), "still moving away at 5");

        // Sideways motion changes neither distance nor pitch.
        Check(CenterOnListener(V(40.0f, 0.0f, 0.0f), V(0.0f, 0.0f, 9.0f), false, listener, position, velocity),
              "sideways accepted");
        Check(Near(velocity.x, 0.0f) && Near(velocity.y, 0.0f) && Near(velocity.z, 0.0f),
              "no closing speed from sideways motion");

        // A moving listener: only the relative closing speed is kept.
        listener.velocity = V(3.0f, 0.0f, 0.0f);
        Check(CenterOnListener(V(40.0f, 0.0f, 0.0f), V(3.0f, 0.0f, 0.0f), false, listener, position, velocity),
              "moving listener accepted");
        Check(Near(velocity.x, 3.0f) && Near(velocity.z, 0.0f), "matched speeds leave no closing speed");

        // Head-relative input is already an offset from the listener.
        listener.velocity = V(0.0f, 0.0f, 0.0f);
        Check(CenterOnListener(V(0.0f, 4.0f, 3.0f), V(0.0f, 0.0f, 0.0f), true, listener, position, velocity),
              "head relative accepted");
        Check(Near(position.x, 10.0f) && Near(position.y, 0.0f) && Near(position.z, 5.0f),
              "head relative keeps its distance of 5");

        // On top of the listener: stays there.
        Check(CenterOnListener(listener.position, V(1.0f, 2.0f, 3.0f), false, listener, position, velocity),
              "zero distance accepted");
        Check(Near(position.x, 10.0f) && Near(position.z, 0.0f) && Near(velocity.z, 0.0f),
              "zero distance stays on the listener");

        // Unusable inputs leave the outputs alone.
        position = V(1.0f, 2.0f, 3.0f);
        velocity = V(4.0f, 5.0f, 6.0f);
        ListenerPose noFront = listener;
        noFront.front = V(0.0f, 0.0f, 0.0f);
        Check(!CenterOnListener(V(40.0f, 0.0f, 0.0f), V(0.0f, 0.0f, 0.0f), false, noFront, position, velocity),
              "no facing refused");
        const float nan = std::numeric_limits<float>::quiet_NaN();
        Check(!CenterOnListener(V(nan, 0.0f, 0.0f), V(0.0f, 0.0f, 0.0f), false, listener, position, velocity),
              "NaN position refused");
        const float inf = std::numeric_limits<float>::infinity();
        Check(!CenterOnListener(V(40.0f, 0.0f, 0.0f), V(inf, 0.0f, 0.0f), false, listener, position, velocity),
              "infinite velocity refused");
        Check(Near(position.x, 1.0f) && Near(velocity.z, 6.0f), "refused input leaves the outputs alone");
    }

    void TestBufferTable()
    {
        BufferTable table(3);
        BufferState state;
        Check(!table.Lookup(0x1000, state), "empty table");
        Check(table.SerialOf(0x1000) == 0, "unknown buffer has no serial");
        Check(table.BeginGameSet(0x1000, Control::Volume, -100) == 0, "an untracked buffer is not recorded");

        Check(table.Created(0x1000), "created buffer tracked");
        Check(table.Lookup(0x1000, state), "created buffer found");
        Check(state.serial != 0 && state.volume.known && state.pan.known,
              "a new buffer's volume and pan are known without asking");
        Check(state.volume.requested == 0 && state.volume.applied == 0 && state.pan.requested == 0 &&
              state.pan.applied == 0,
              "a new buffer is at full volume, centred");
        Check(!state.formatProbed, "format is read on first use");
        const uint32_t serial = state.serial;

        // The game sets a volume at Master Volume 50%.
        const int32_t half = MasterAttenuation(50);
        Check(table.BeginGameSet(0x1000, Control::Volume, -300) == serial, "game set names the buffer");
        table.EndSet(0x1000, serial, Control::Volume, SetOutcome::Succeeded, CombineVolume(-300, half));
        BufferState readBack;
        Check(table.Lookup(0x1000, readBack) && readBack.volume.requested == -300 &&
              readBack.volume.applied == -1100 && readBack.volume.known,
              "request and what went out are both kept");

        // Nothing to do while the options are unchanged.
        PendingSet pending = table.BeginSync(0x1000, serial, Control::Volume, half, false);
        Check(!pending.needed, "a buffer already at the wanted volume is left alone");
        // Master Volume moves to 100%: the sync restores the game's own value.
        pending = table.BeginSync(0x1000, serial, Control::Volume, 0, false);
        Check(pending.needed && pending.value == -300, "sync sends the new volume");
        table.EndSet(0x1000, serial, Control::Volume, SetOutcome::Succeeded, pending.value);
        Check(table.Lookup(0x1000, readBack) && readBack.volume.applied == -300 &&
              readBack.volume.requested == -300 && readBack.volume.inFlight == 0,
              "sync records what it sent and keeps the request");

        // Mono centres a panned buffer, and stereo puts it back.
        table.BeginGameSet(0x1000, Control::Pan, -2500);
        table.EndSet(0x1000, serial, Control::Pan, SetOutcome::Succeeded, CombinePan(-2500, false));
        pending = table.BeginSync(0x1000, serial, Control::Pan, 0, true);
        Check(pending.needed && pending.value == 0, "mono centres the pan");
        table.EndSet(0x1000, serial, Control::Pan, SetOutcome::Succeeded, pending.value);
        pending = table.BeginSync(0x1000, serial, Control::Pan, 0, false);
        Check(pending.needed && pending.value == -2500, "stereo restores the game's pan");
        table.EndSet(0x1000, serial, Control::Pan, SetOutcome::Succeeded, pending.value);

        // The game and a sync set the same control at once. Whichever starts
        // first and whichever returns first, neither result is trusted, and
        // the next sync alone settles the buffer on the game's request.
        for (int order = 0; order < 4; ++order)
        {
            const bool syncStartsFirst = (order & 1) == 0;
            const bool syncEndsFirst = (order & 2) == 0;
            const int32_t gameApplied = CombineVolume(-900, half);
            // Starting point: the game asked for -300 and the buffer holds
            // something else, so a sync has work to do.
            table.BeginGameSet(0x1000, Control::Volume, -300);
            table.EndSet(0x1000, serial, Control::Volume, SetOutcome::Succeeded, -300);
            if (syncStartsFirst)
            {
                pending = table.BeginSync(0x1000, serial, Control::Volume, half, false);
                Check(pending.needed && pending.value == CombineVolume(-300, half), "sync starts on the old request");
                table.BeginGameSet(0x1000, Control::Volume, -900);
            }
            else
            {
                table.BeginGameSet(0x1000, Control::Volume, -900);
                pending = table.BeginSync(0x1000, serial, Control::Volume, half, false);
                Check(pending.needed && pending.value == gameApplied, "sync starts on the request just recorded");
            }
            if (syncEndsFirst)
            {
                table.EndSet(0x1000, serial, Control::Volume, SetOutcome::Succeeded, pending.value);
                table.EndSet(0x1000, serial, Control::Volume, SetOutcome::Succeeded, gameApplied);
            }
            else
            {
                table.EndSet(0x1000, serial, Control::Volume, SetOutcome::Succeeded, gameApplied);
                table.EndSet(0x1000, serial, Control::Volume, SetOutcome::Succeeded, pending.value);
            }
            BufferState raced;
            Check(table.Lookup(0x1000, raced) && raced.volume.requested == -900, "the game's request is kept");
            Check(raced.volume.applied == kVolumeUnset, "overlapping sets leave the control unset");
            Check(raced.volume.inFlight == 0 && !raced.volume.contended, "nothing left in flight");
            pending = table.BeginSync(0x1000, serial, Control::Volume, half, false);
            Check(pending.needed && pending.value == gameApplied, "the next sync sets it again");
            table.EndSet(0x1000, serial, Control::Volume, SetOutcome::Succeeded, pending.value);
            Check(table.Lookup(0x1000, raced) && raced.volume.applied == gameApplied,
                  "and leaves the buffer on the game's request");
        }

        // The game sets a new volume, start to finish, between a poller
        // reading the buffer's state and that poller's sync starting. The
        // sync works from the request on record, not from the old reading,
        // so it has nothing to send.
        BufferState before;
        Check(table.Lookup(0x1000, before), "poller reads the state");
        table.BeginGameSet(0x1000, Control::Volume, -1500);
        table.EndSet(0x1000, serial, Control::Volume, SetOutcome::Succeeded, CombineVolume(-1500, half));
        Check(!table.BeginSync(0x1000, before.serial, Control::Volume, half, false).needed,
              "a sync never sends a request the game has since replaced");
        table.BeginGameSet(0x1000, Control::Volume, -300);
        table.EndSet(0x1000, serial, Control::Volume, SetOutcome::Succeeded, CombineVolume(-300, half));

        // A set that fails for a passing reason (a lost buffer) leaves the
        // control known and due to be set again.
        pending = table.BeginSync(0x1000, serial, Control::Volume, 0, false);
        Check(pending.needed && pending.value == -300, "sync after the master returns to 100%");
        table.EndSet(0x1000, serial, Control::Volume, SetOutcome::Failed, pending.value);
        Check(table.Lookup(0x1000, readBack) && readBack.volume.known && readBack.volume.applied == kVolumeUnset,
              "a failed set is retried, not given up on");
        pending = table.BeginSync(0x1000, serial, Control::Volume, 0, false);
        Check(pending.needed && pending.value == -300, "the retry sends the same value");
        table.EndSet(0x1000, serial, Control::Volume, SetOutcome::Succeeded, pending.value);

        // DirectSound refusing a control (a buffer made without it) stops the
        // shim setting it, until a later set by the game succeeds.
        table.BeginGameSet(0x1000, Control::Pan, 400);
        table.EndSet(0x1000, serial, Control::Pan, SetOutcome::Unavailable, 400);
        Check(table.Lookup(0x1000, readBack) && !readBack.pan.known, "refused control marked unknown");
        Check(!table.BeginSync(0x1000, serial, Control::Pan, 0, true).needed, "an unknown control is never synced");
        table.BeginGameSet(0x1000, Control::Pan, 400);
        table.EndSet(0x1000, serial, Control::Pan, SetOutcome::Failed, 400);
        Check(table.Lookup(0x1000, readBack) && !readBack.pan.known, "a failure does not make an unknown control known");
        table.BeginGameSet(0x1000, Control::Pan, 400);
        table.EndSet(0x1000, serial, Control::Pan, SetOutcome::Succeeded, 400);
        Check(table.Lookup(0x1000, readBack) && readBack.pan.known && readBack.pan.applied == 400,
              "a later success makes it known again");
        // An EndSet nobody announced changes nothing.
        table.EndSet(0x1000, serial, Control::Pan, SetOutcome::Succeeded, -77);
        Check(table.Lookup(0x1000, readBack) && readBack.pan.applied == 400, "unannounced finish ignored");

        // The address is reused by a new buffer: old state must not leak in,
        // and a late update or erase for the old buffer must not touch it.
        pending = table.BeginSync(0x1000, serial, Control::Volume, -5000, false);
        Check(pending.needed, "sync in flight on the old buffer");
        Check(table.Created(0x1000), "address reused");
        Check(table.Lookup(0x1000, readBack) && readBack.serial != serial && readBack.volume.requested == 0 &&
              readBack.volume.inFlight == 0,
              "reused address starts fresh");
        table.EndSet(0x1000, serial, Control::Volume, SetOutcome::Succeeded, pending.value);
        Check(table.Lookup(0x1000, readBack) && readBack.volume.applied == 0, "late finish for the old buffer ignored");
        Check(!table.BeginSync(0x1000, serial, Control::Volume, -5000, false).needed,
              "late sync for the old buffer refused");
        SampleFormat stereo;
        stereo.formatTag = 1;
        stereo.channels = 2;
        stereo.bitsPerSample = 16;
        stereo.blockAlign = 4;
        table.SetFormat(0x1000, serial, stereo);
        Check(table.Lookup(0x1000, readBack) && !readBack.formatProbed, "late format for the old buffer ignored");
        table.SetFormat(0x1000, readBack.serial, stereo);
        Check(table.Lookup(0x1000, readBack) && readBack.formatProbed && CanDownmix(readBack.format),
              "format kept for the buffer it was read from");
        table.EraseIfSerial(0x1000, serial);
        Check(table.Lookup(0x1000, readBack), "late erase for the old buffer ignored");
        table.EraseIfSerial(0x1000, readBack.serial);
        Check(!table.Lookup(0x1000, readBack), "erase with the right serial");

        // A buffer older than the hooks is adopted on first use.
        BufferState discovered;
        discovered.volume.known = true;
        discovered.volume.requested = -700;
        discovered.volume.applied = -700;
        Check(table.Adopt(0x2000, discovered), "first-seen buffer added");
        Check(table.Lookup(0x2000, readBack) && readBack.serial != 0 && readBack.volume.requested == -700 &&
              !readBack.pan.known,
              "first-seen buffer keeps what was read");
        Check(!table.Adopt(0x2000, discovered), "a second adopt does not replace the entry");

        // Duplicates start with what the game asked of their source, and
        // are set once on their first sync whatever DirectSound copied.
        Check(table.Duplicated(0x2000, 0x3000), "duplicate of a known buffer tracked");
        BufferState duplicate;
        Check(table.Lookup(0x3000, duplicate) && duplicate.volume.requested == -700 &&
              duplicate.serial != readBack.serial,
              "duplicate copies the source's request under its own serial");
        Check(duplicate.volume.applied == kVolumeUnset && !duplicate.pan.known,
              "what the duplicate holds is not taken on trust");
        pending = table.BeginSync(0x3000, duplicate.serial, Control::Volume, half, false);
        Check(pending.needed && pending.value == CombineVolume(-700, half), "a duplicate's first sync sets its volume");
        table.EndSet(0x3000, duplicate.serial, Control::Volume, SetOutcome::Succeeded, pending.value);
        Check(table.Created(0x4000), "third entry fits");
        Check(table.Size() == 3, "three entries");
        Check(!table.Created(0x5000), "full table refuses a new buffer");
        Check(!table.Adopt(0x5000, discovered), "full table refuses a first-seen buffer");
        Check(table.Created(0x4000), "an address already tracked can still be replaced when full");
        // A duplicate of an unknown source is itself unknown, and clears
        // whatever was at its address.
        Check(!table.Duplicated(0x9000, 0x4000), "duplicate of an unknown buffer untracked");
        Check(!table.Lookup(0x4000, readBack), "stale entry at the duplicate's address cleared");

        Check(PanInRange(-10000) && PanInRange(10000) && !PanInRange(10001) && !PanInRange(-10001), "pan range");
        Check(!VolumeInRange(kVolumeUnset) && !PanInRange(kPanUnset), "the unset markers are never real values");
    }
}

int main()
{
    TestParseMaster();
    TestAttenuation();
    TestCombine();
    TestDownmix();
    TestCenterOnListener();
    TestBufferTable();
    if (OpenShimTest::FailureCount() == 0)
        std::printf("audio_output_policy_tests: all passed\n");
    return OpenShimTest::ExitCode();
}
