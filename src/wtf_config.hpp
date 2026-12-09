#pragma once

#include <cstring>
#include <optional>
#include <string_view>

inline std::optional<std::string_view> FindWtfValue(std::string_view config, std::string_view key) {
    if (config.starts_with("\xEF\xBB\xBF")) config.remove_prefix(3);
    const auto trim = [](std::string_view text) {
        const auto first = text.find_first_not_of(" \t");
        return first == text.npos ? std::string_view{} : text.substr(first);
    };
    const auto startsWithToken = [](std::string_view text, std::string_view token) {
        return text.size() >= token.size() && !_strnicmp(text.data(), token.data(), token.size()) &&
               (text.size() == token.size() || text[token.size()] == ' ' || text[token.size()] == '\t');
    };
    std::optional<std::string_view> value;
    while (!config.empty()) {
        const auto end = config.find('\n');
        auto line = trim(config.substr(0, end));
        config.remove_prefix(end == config.npos ? config.size() : end + 1);
        if (line.ends_with('\r')) line.remove_suffix(1);
        if (!startsWithToken(line, "SET")) continue;
        line = trim(line.substr(3));
        if (!startsWithToken(line, key)) continue;
        line = trim(line.substr(key.size()));
        value.reset();
        if (line.starts_with('"')) {
            const auto quote = line.find('"', 1);
            if (quote == line.npos) continue;
            line = line.substr(1, quote - 1);
        } else {
            line = line.substr(0, line.find_first_of(" \t"));
        }
        if (!line.empty() && line.find('\0') == line.npos) value = line;
    }
    return value;
}
