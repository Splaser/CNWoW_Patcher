#pragma once

#include "offset_scan.hpp"

#include <windows.h>

#include <cstdint>
#include <cwchar>
#include <filesystem>
#include <iterator>
#include <string_view>

enum class IniSource { embedded, cache, file };

constexpr IniSource SelectIniSource(std::uint64_t user, std::uint64_t exe, std::uint64_t cache) {
    if (user > exe && user > cache) return IniSource::file;
    return cache ? IniSource::cache : IniSource::embedded;
}

inline std::string_view EmbeddedIniValue(std::string_view ini, std::string_view section, std::string_view key) {
    auto trim = [](std::string_view value) {
        const auto first = value.find_first_not_of(" \t\r");
        if (first == std::string_view::npos) return std::string_view{};
        return value.substr(first, value.find_last_not_of(" \t\r") - first + 1);
    };
    if (ini.starts_with("\xEF\xBB\xBF")) ini.remove_prefix(3);
    bool inSection = false;
    while (!ini.empty()) {
        const auto newline = ini.find('\n');
        const auto line = trim(ini.substr(0, newline));
        ini.remove_prefix(newline == std::string_view::npos ? ini.size() : newline + 1);
        if (line.starts_with('[') && line.ends_with(']')) {
            inSection = trim(line.substr(1, line.size() - 2)) == section;
        } else if (inSection && !line.starts_with(';')) {
            const auto equals = line.find('=');
            if (equals != std::string_view::npos && trim(line.substr(0, equals)) == key)
                return trim(line.substr(equals + 1));
        }
    }
    return {};
}

struct OffsetIniField {
    const wchar_t* key;
    std::uint32_t ClientOffsets::*member;
};

inline constexpr OffsetIniField offsetIniFields[] = {
    {L"uncensor_rva", &ClientOffsets::uncensor_rva},
    {L"svc_rva", &ClientOffsets::svc_rva},
    {L"region_rva", &ClientOffsets::region_rva},
    {L"sig_rva", &ClientOffsets::sig_rva},
    {L"svc_value_off", &ClientOffsets::svc_value_off},
};

// Publish the complete section only after every key has been written successfully.
inline bool SaveIniOffsets(const std::filesystem::path& cache, const wchar_t* section, const ClientOffsets& offsets) {
    if (cache.empty()) return false;
    const auto directory = cache.parent_path();
    wchar_t temp[MAX_PATH]{};
    if (!GetTempFileNameW(directory.c_str(), L"rva", 0, temp)) return false;

    bool ok = CopyFileW(cache.c_str(), temp, FALSE) || GetLastError() == ERROR_FILE_NOT_FOUND;
    for (const auto& [key, member] : offsetIniFields) {
        if (!ok) break;
        wchar_t value[16]{};
        std::swprintf(value, std::size(value), L"0x%lX", static_cast<unsigned long>(offsets.*member));
        ok = WritePrivateProfileStringW(section, key, value, temp) != FALSE;
    }
    if (ok) ok = MoveFileExW(temp, cache.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
    if (!ok) DeleteFileW(temp);
    return ok;
}
