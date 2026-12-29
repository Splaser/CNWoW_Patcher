#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <span>

inline constexpr std::array<std::uint32_t, 3> serviceOne{0x3f800000, 1, 1};
inline constexpr std::array<std::uint32_t, 3> serviceZero{};
inline constexpr std::uint32_t serviceValueBegin = 0x98;
inline constexpr std::uint32_t serviceValueEnd = 0x160 - sizeof(serviceOne);

inline bool IsServiceBoolean(std::span<const std::uint32_t, 3> values) {
    for (std::size_t i = 0; i < values.size(); ++i)
        if (values[i] != serviceZero[i] && values[i] != serviceOne[i]) return false;
    return true;
}

inline bool IsStableServiceBoolean(std::span<const std::uint32_t, 3> values) {
    return std::ranges::equal(values, serviceOne) || std::ranges::equal(values, serviceZero);
}

enum class ServiceValueError { not_ready, ambiguous };

template<class ValidSlot>
inline std::expected<std::uint32_t, ServiceValueError> FindServiceValueOffset(
    std::span<const std::uint32_t> object, std::uint32_t knownOffset, ValidSlot validSlot) {
    const auto contains = [&](std::uint32_t offset) {
        return offset >= serviceValueBegin && offset <= serviceValueEnd &&
               offset % sizeof(std::uint32_t) == 0 && offset + sizeof(serviceOne) <= object.size_bytes();
    };
    const auto value = [&](std::uint32_t offset) {
        return object.subspan(offset / sizeof(std::uint32_t)).first<serviceOne.size()>();
    };
    if (knownOffset && (!contains(knownOffset) || !validSlot(knownOffset))) knownOffset = 0;
    if (knownOffset && !IsStableServiceBoolean(value(knownOffset)))
        return std::unexpected(ServiceValueError::not_ready);

    auto match = knownOffset;
    for (auto offset = serviceValueBegin; contains(offset); offset += sizeof(std::uint32_t)) {
        if (!std::ranges::equal(value(offset), serviceOne) || !validSlot(offset)) continue;
        if (match && match != offset) return std::unexpected(ServiceValueError::ambiguous);
        match = offset;
    }
    if (!match) return std::unexpected(ServiceValueError::not_ready);
    return match;
}

inline auto FindServiceValueOffset(std::span<const std::uint32_t> object, std::uint32_t knownOffset) {
    return FindServiceValueOffset(object, knownOffset, [](std::uint32_t) { return true; });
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
