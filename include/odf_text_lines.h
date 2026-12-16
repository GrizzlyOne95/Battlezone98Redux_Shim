#pragma once

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <string>

namespace BZROpenShim
{
    // Copies the next line of an ODF's text into `line`, without its line
    // break, and moves `pos` past it. A line that does not fit is cut. False at
    // the end of the text. The buffer is writable so the key=value parsers can
    // split it in place.
    template <size_t N>
    bool NextOdfTextLine(const std::string& text, size_t& pos, char (&line)[N])
    {
        static_assert(N > 1);
        if (pos >= text.size())
            return false;
        const size_t end = (std::min)(text.find('\n', pos), text.size());
        size_t length = (std::min)(end - pos, N - 1);
        std::memcpy(line, text.data() + pos, length);
        if (length > 0 && line[length - 1] == '\r')
            --length;
        line[length] = '\0';
        pos = end + 1;
        return true;
    }
}
