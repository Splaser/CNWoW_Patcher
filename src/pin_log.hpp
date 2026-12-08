#pragma once

#include <cstddef>
#include <string_view>

inline constexpr std::size_t pinLogMaxBytes = 4 * 1024 * 1024;
inline constexpr unsigned pinLogMaxSessions = 20;

inline std::size_t PinLogKeepOffset(std::string_view tail, bool partialFirstLine) {
    std::size_t first = 0;
    if (partialFirstLine) {
        const auto newline = tail.find('\n');
        if (newline == std::string_view::npos) return tail.size();
        first = newline + 1;
    }

    unsigned sessions = 0;
    for (std::size_t end = tail.size(); end > first;) {
        if (tail[end - 1] == '\n') --end;
        if (end <= first) break;
        const auto newline = tail.rfind('\n', end - 1);
        const auto start = newline == std::string_view::npos ? 0 : newline + 1;
        if (start < first) break;
        auto line = tail.substr(start, end - start);
        if (line.size() >= 13 && line[2] == ':' && line[5] == ':' && line[8] == '.' && line[12] == ' ')
            line.remove_prefix(13);
        if (line.starts_with("session start ") && ++sessions == pinLogMaxSessions - 1) return start;
        end = start;
    }
    return first;
}
