#pragma once

#include "offset_scan.hpp"

#include <windows.h>

#include <array>
#include <cstdint>
#include <cwchar>
#include <filesystem>
#include <iterator>
#include <optional>
#include <string_view>

using ClientVersion = std::array<std::uint32_t, 4>;

inline std::optional<ClientVersion> ParseClientVersion(std::wstring_view text) {
    const auto first = text.find_first_not_of(L" \t\r\n");
    if (first == text.npos) return std::nullopt;
    text = text.substr(first, text.find_last_not_of(L" \t\r\n") - first + 1);
    ClientVersion version{};
    for (std::size_t i = 0; i < version.size(); ++i) {
        const auto delimiter = text.find(L'.');
        const auto digits = text.substr(0, delimiter);
        if (digits.empty() || digits.size() > 10 || (delimiter == text.npos) != (i + 1 == version.size()))
            return std::nullopt;
        std::uint64_t value = 0;
        for (const auto digit : digits) {
            if (digit < L'0' || digit > L'9') return std::nullopt;
            value = value * 10 + (digit - L'0');
        }
        if (value > 0x7FFFFFFF) return std::nullopt;
        version[i] = static_cast<std::uint32_t>(value);
        if (delimiter != text.npos) text.remove_prefix(delimiter + 1);
    }
    return version.front() ? std::optional(version) : std::nullopt;
}

inline std::optional<ClientVersion> FindBuildInfoVersion(std::string_view data, std::string_view product) {
    if (data.starts_with("\xEF\xBB\xBF")) data.remove_prefix(3);
    const auto nextLine = [&]() {
        const auto newline = data.find('\n');
        auto line = data.substr(0, newline);
        data.remove_prefix(newline == data.npos ? data.size() : newline + 1);
        if (line.ends_with('\r')) line.remove_suffix(1);
        return line;
    };
    const auto visitColumns = [](std::string_view row, auto visit) {
        for (std::size_t i = 0;; ++i) {
            const auto end = row.find('|');
            visit(i, row.substr(0, end));
            if (end == row.npos) return;
            row.remove_prefix(end + 1);
        }
    };
    std::size_t versionColumn = data.npos, productColumn = data.npos;
    visitColumns(nextLine(), [&](std::size_t column, std::string_view value) {
        const auto type = value.find('!');
        if (value.substr(0, type) == "Version") versionColumn = column;
        if (value.substr(0, type) == "Product") productColumn = column;
    });
    if (versionColumn == data.npos || productColumn == data.npos) return std::nullopt;
    while (!data.empty()) {
        std::string_view name, version;
        visitColumns(nextLine(), [&](std::size_t column, std::string_view value) {
            if (column == productColumn) name = value;
            if (column == versionColumn) version = value;
        });
        if (name == product && version.size() <= 48) {
            wchar_t text[49]{};
            for (std::size_t i = 0; i < version.size(); ++i) text[i] = static_cast<unsigned char>(version[i]);
            if (const auto parsed = ParseClientVersion(std::wstring_view(text, version.size()))) return parsed;
        }
    }
    return std::nullopt;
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

inline bool CanReadIniCache(const std::filesystem::path& path) {
    if (path.empty()) return false;
    const auto file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    char byte{};
    DWORD count{};
    const bool readable = ReadFile(file, &byte, 1, &count, nullptr) != FALSE;
    CloseHandle(file);
    return readable;
}

// Publish the updated INI only after all writes succeed, preserving unrelated keys.
template<class Update>
inline bool UpdateIniFile(const std::filesystem::path& cache, Update update) {
    if (cache.empty()) return false;
    const auto directory = cache.parent_path();
    wchar_t temp[MAX_PATH]{};
    if (!GetTempFileNameW(directory.c_str(), L"rva", 0, temp)) return false;

    bool ok = CopyFileW(cache.c_str(), temp, FALSE) || GetLastError() == ERROR_FILE_NOT_FOUND;
    if (ok) ok = update(temp);
    if (ok) ok = MoveFileExW(temp, cache.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
    if (!ok) DeleteFileW(temp);
    return ok;
}

struct IniCacheWriter {
    bool readable = false;
    std::optional<bool> pendingExit;

    template<class Update>
    bool save(const std::filesystem::path& cache, const wchar_t* appVersion, Update update) {
        if (!readable) return false;
        const bool saved = UpdateIniFile(cache, [&](const wchar_t* temp) {
            if (pendingExit && !WritePrivateProfileStringW(L"settings", L"exit_after_game", *pendingExit ? L"1" : L"0", temp))
                return false;
            return WritePrivateProfileStringW(L"settings", L"app_ver", appVersion, temp) && update(temp);
        });
        if (saved) pendingExit.reset();
        return saved;
    }
};

inline bool WriteIniOffsets(const wchar_t* temp, const wchar_t* section, const ClientOffsets& offsets,
                            const std::optional<ClientVersion>& version = std::nullopt) {
    for (const auto& [key, member] : offsetIniFields) {
        wchar_t value[16]{};
        std::swprintf(value, std::size(value), L"0x%lX", static_cast<unsigned long>(offsets.*member));
        if (!WritePrivateProfileStringW(section, key, value, temp)) return false;
    }
    if (!version) return WritePrivateProfileStringW(section, L"version", nullptr, temp) != FALSE;
    wchar_t value[48]{};
    const auto& [major, minor, patch, build] = *version;
    std::swprintf(value, std::size(value), L"%u.%u.%u.%u", unsigned(major), unsigned(minor),
                  unsigned(patch), unsigned(build));
    return WritePrivateProfileStringW(section, L"version", value, temp) != FALSE;
}
