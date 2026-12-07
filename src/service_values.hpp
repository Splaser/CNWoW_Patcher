#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <span>

inline constexpr std::array<std::uint32_t, 3> serviceOne{0x3f800000, 1, 1};
inline constexpr std::array<std::uint32_t, 3> serviceZero{};

inline bool IsServiceBoolean(std::span<const std::uint32_t, 3> values) {
    for (std::size_t i = 0; i < values.size(); ++i)
        if (values[i] != serviceZero[i] && values[i] != serviceOne[i]) return false;
    return true;
}

enum class ServiceLiteralError { no_match, ambiguous };

inline std::expected<std::size_t, ServiceLiteralError> FindServiceZero(
    std::span<const std::uint8_t> bytes, std::size_t source) {
    constexpr std::array<std::uint8_t, 16> one{'1'};
    constexpr std::array<std::uint8_t, 16> zero{'0'};
    if (source > bytes.size() || bytes.size() - source < one.size() ||
        !std::ranges::equal(bytes.subspan(source, one.size()), one))
        return std::unexpected(ServiceLiteralError::no_match);

    std::size_t match = 0;
    for (std::size_t i = 1; i + zero.size() <= bytes.size(); ++i) {
        if (bytes[i - 1] || bytes[i] != '0' || !std::ranges::equal(bytes.subspan(i, zero.size()), zero))
            continue;
        if (match) return std::unexpected(ServiceLiteralError::ambiguous);
        match = i;
    }
    if (!match) return std::unexpected(ServiceLiteralError::no_match);
    return match;
}
