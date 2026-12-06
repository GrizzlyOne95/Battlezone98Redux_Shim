#include "offline_display_message_policy.h"
#include "test_check.h"

#include <cstring>
#include <string_view>

using namespace BZROpenShim::OfflineDisplayMessage;

int main()
{
    using OpenShimTest::Check;

    // Sanitization
    {
        char out[kMaxLineChars + 1] = {};
        Check(!SanitizeText(nullptr, out), "null text rejected");
        Check(!SanitizeText("   \t\r\n  ", out), "whitespace-only text rejected");
        Check(SanitizeText("  Reactor online!\r\n", out) && std::string_view(out) == "Reactor online!",
              "trims surrounding whitespace and normalizes CR/LF");
        Check(SanitizeText("Line1\nLine2\tEnd", out) && std::string_view(out) == "Line1 Line2 End",
              "converts internal newlines and tabs to spaces");
    }

    // Sender colors
    Check(ColorForSender(0) == kDefaultRgb, "sender 0 uses default HUD color");
    Check(ColorForSender(1) == kSenderRgb, "non-zero sender uses sender color");

    // Alpha and fade curve
    Check(AlphaFor(1000, 999) == 0, "backward clock expires entry");
    Check(AlphaFor(1000, 1000) == 255, "full opacity at creation");
    Check(AlphaFor(1000, 1000 + kDisplayDurationMs - kFadeDurationMs) == 255, "full opacity up to fade start");
    const uint8_t midFade = AlphaFor(1000, 1000 + kDisplayDurationMs - (kFadeDurationMs / 2));
    Check(midFade > 100 && midFade < 160, "halfway through fade is ~50% alpha");
    Check(AlphaFor(1000, 1000 + kDisplayDurationMs) == 0, "expired at display duration");

    // Feed ring buffer & pruning
    {
        Feed feed;
        Check(!feed.Push("", kDefaultRgb, 1000), "empty message ignored");
        Check(feed.count == 0, "empty push leaves feed empty");

        for (size_t i = 0; i < kMaxLines + 2; ++i)
        {
            char msg[32] = {};
            msg[0] = 'M';
            msg[1] = static_cast<char>('0' + i);
            Check(feed.Push(msg, kDefaultRgb, 1000 + i * 100), "valid message pushed");
        }
        Check(feed.count == kMaxLines, "feed caps at kMaxLines");
        Check(std::string_view(feed.lines[0].text) == "M2", "oldest lines dropped first");
        Check(std::string_view(feed.lines[kMaxLines - 1].text) == "M7", "newest line kept at tail");

        // Advance past expiry of M2 (created at 1200) but before M7 (created at 1700)
        feed.Prune(1200 + kDisplayDurationMs);
        Check(feed.count == kMaxLines - 1 && std::string_view(feed.lines[0].text) == "M3",
              "prune removes expired head entries");

        feed.Reset();
        Check(feed.count == 0, "reset clears feed");
    }

    return OpenShimTest::ExitCode();
}
