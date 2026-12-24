// Received ally/whisper chat lines stay inside the stock 100-byte buffer (#1835).
#include "private_chat_bounds.h"

#include <cstdio>
#include <cstring>
#include <string>

namespace
{
    using namespace BZROpenShim::PrivateChatBounds;

    int g_failures = 0;

    void Check(bool ok, const char* what)
    {
        if (!ok)
        {
            std::printf("FAIL: %s\n", what);
            ++g_failures;
        }
    }

    struct Guarded
    {
        char line[kStockLineBytes];
        char guard[32];
        Guarded() { std::memset(this, 0x7E, sizeof(*this)); }
        bool GuardIntact() const
        {
            for (char c : guard)
                if (c != 0x7E)
                    return false;
            return true;
        }
    };
}

int main()
{
    // Every name and text length the chat box can produce.
    for (int nameLen = 0; nameLen <= 40; ++nameLen)
    {
        for (int textLen = 0; textLen <= 300; ++textLen)
        {
            const std::string name(nameLen, 'n');
            const std::string text(textLen, 't');
            const std::string full = "<From: " + name.substr(0, 32) + "> " + text;
            Guarded g;
            const bool cut = FormatLine(g.line, sizeof(g.line), 32, name.c_str(), textLen, text.data());
            const bool fits = full.size() < kStockLineBytes;
            if (!g.GuardIntact() || cut == fits || full.substr(0, kStockLineBytes - 1) != g.line)
            {
                std::printf("FAIL: name %d text %d\n", nameLen, textLen);
                return 1;
            }
        }
    }

    // The text length is the message length, not a terminator.
    {
        Guarded g;
        Check(!FormatLine(g.line, sizeof(g.line), 32, "Bob", 2, "hiXX"), "short line is not cut");
        Check(std::strcmp(g.line, "<From: Bob> hi") == 0, "text stops at its length");
        Check(!FormatLine(g.line, sizeof(g.line), 32, "Bob", -1, "hi"), "negative length");
        Check(std::strcmp(g.line, "<From: Bob> ") == 0, "negative length prints no text");
        Check(!FormatLine(g.line, sizeof(g.line), 32, "%s%n", 4, "%s%n"), "percent signs");
        Check(std::strcmp(g.line, "<From: %s%n> %s%n") == 0, "percent signs are plain text");
    }

    // A cut never leaves part of a UTF-8 character ("<From: B> " is 10 bytes).
    for (const char* ch : { "\xC3\x98", "\xE2\x82\xAC", "\xF0\x9F\x98\x80" })
    {
        const std::size_t size = std::strlen(ch);
        for (std::size_t pad = 0; pad < size; ++pad)
        {
            std::string text(pad, 't');
            while (text.size() < 200)
                text += ch;
            Guarded g;
            Check(FormatLine(g.line, sizeof(g.line), 32, "B", static_cast<int>(text.size()), text.data()), "long line is cut");
            const std::size_t body = std::strlen(g.line) - 10 - pad;
            Check(g.GuardIntact() && body % size == 0 && body + size > kStockLineBytes - 1 - 10 - pad,
                  "cut on a character boundary");
        }
    }

    if (g_failures == 0)
        std::printf("private_chat_bounds_tests: ok\n");
    return g_failures ? 1 : 0;
}
