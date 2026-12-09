#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <emmintrin.h>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

inline constexpr std::size_t localeWideRadius = 0x4000;
inline constexpr std::size_t localeDescriptorSize = 0x70;
inline constexpr std::uint64_t localeEmpty = 0xFFFFFFFE;
inline constexpr std::uint64_t localePair65 = (5ULL << 32) | 6;
inline constexpr std::uint64_t localePair84 = (4ULL << 32) | 8;
inline constexpr std::uint64_t localePair91 = (1ULL << 32) | 9;
inline constexpr std::uint64_t localePair161 = (1ULL << 32) | 16;

enum class LocaleLayout { raw, nearby, descriptor };
enum class LocaleAnchor { entry, descriptor };
using LocalePrefixes = std::array<std::array<std::uint8_t, 2>, 2>;

inline std::optional<LocalePrefixes> ParseLocalePrefixes(std::wstring_view text) {
    std::array<unsigned, 4> numbers{};
    std::size_t count = 0;
    const auto separator = [](wchar_t ch) { return ch == L',' || ch == L' ' || ch == L'\t'; };
    while (!text.empty()) {
        if (separator(text.front())) {
            text.remove_prefix(1);
            continue;
        }
        if (text.front() == L';') break;
        if (count == numbers.size()) return std::nullopt;
        if (text.starts_with(L"0x") || text.starts_with(L"0X")) text.remove_prefix(2);
        unsigned value = 0;
        std::size_t digits = 0;
        while (!text.empty() && !separator(text.front()) && text.front() != L';') {
            const auto ch = text.front();
            const int nibble = ch >= L'0' && ch <= L'9' ? ch - L'0' :
                               ch >= L'a' && ch <= L'f' ? ch - L'a' + 10 :
                               ch >= L'A' && ch <= L'F' ? ch - L'A' + 10 : -1;
            if (nibble < 0 || ++digits > 4) return std::nullopt;
            value = value * 16 + static_cast<unsigned>(nibble);
            text.remove_prefix(1);
        }
        if (!digits) return std::nullopt;
        numbers[count++] = value;
    }
    if (count == 2)
        return LocalePrefixes{{{static_cast<std::uint8_t>(numbers[0] >> 8), static_cast<std::uint8_t>(numbers[0])},
                               {static_cast<std::uint8_t>(numbers[1] >> 8), static_cast<std::uint8_t>(numbers[1])}}};
    if (count == 4 && std::ranges::all_of(numbers, [](unsigned value) { return value <= 0xFF; }))
        return LocalePrefixes{{{static_cast<std::uint8_t>(numbers[0]), static_cast<std::uint8_t>(numbers[1])},
                               {static_cast<std::uint8_t>(numbers[2]), static_cast<std::uint8_t>(numbers[3])}}};
    return std::nullopt;
}

template<class T>
inline T LocaleField(std::span<const std::uint8_t> bytes, std::size_t offset) {
    T value{};
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
}

inline bool ContainsLocalePair(std::span<const std::uint8_t> bytes, std::uint64_t pair) {
    const auto* anchor = reinterpret_cast<const std::uint8_t*>(&pair);
    return std::ranges::search(bytes, std::span(anchor, sizeof(pair))).begin() != bytes.end();
}

inline bool LocalePairCluster(std::span<const std::uint8_t> bytes, std::uint64_t first, std::uint64_t second) {
    for (std::size_t i = 0; i + 8 <= bytes.size(); ++i) {
        if (bytes[i] != (first & 0xFF) || LocaleField<std::uint64_t>(bytes, i) != first) continue;
        const auto begin = i > 56 ? i - 56 : 0;
        const auto window = bytes.subspan(begin, std::min(i + 64, bytes.size()) - begin);
        if (ContainsLocalePair(window, second) && ContainsLocalePair(window, localeEmpty)) return true;
    }
    return false;
}

inline bool ExactLocaleTable(std::span<const std::uint8_t> bytes, std::size_t at) {
    std::size_t empty = 0;
    for (auto i = at; i >= 8 && empty < 7 && LocaleField<std::uint64_t>(bytes, i - 8) == localeEmpty; i -= 8)
        ++empty;
    for (auto i = at + 8; i + 8 <= bytes.size() && empty < 7 && LocaleField<std::uint64_t>(bytes, i) == localeEmpty; i += 8)
        ++empty;
    return empty == 7;
}

inline std::optional<std::uint32_t> MatchLocaleEntry(
    std::span<const std::uint8_t> bytes, std::size_t at, LocaleLayout layout) {
    if (at >= bytes.size()) return std::nullopt;
    const auto entry = bytes.subspan(at);
    if (entry.size() < 12 || LocaleField<std::uint32_t>(entry, 0) != 6) return std::nullopt;
    const auto value = LocaleField<std::uint32_t>(entry, 4);
    if (value > 11) return std::nullopt;
    if (layout == LocaleLayout::raw) {
        if (entry.size() >= 24 && LocaleField<std::uint64_t>(entry, 8) == localePair91 &&
            LocaleField<std::uint64_t>(entry, 16) == localePair161) return value;
        return std::nullopt;
    }
    if (LocaleField<std::uint32_t>(entry, 8) != localeEmpty) return std::nullopt;
    const auto context = [&](std::size_t radius) {
        const auto begin = at > radius ? at - radius : 0;
        return bytes.subspan(begin, std::min(at + radius, bytes.size()) - begin);
    };
    const auto nearby = context(0x100);
    if (ContainsLocalePair(nearby, localePair65) && ContainsLocalePair(nearby, localePair84)) return value;
    if (ExactLocaleTable(bytes, at)) {
        const auto wide = context(localeWideRadius);
        if (LocalePairCluster(wide, localePair161, localePair91) || LocalePairCluster(wide, localePair84, localePair65))
            return value;
    }
    return std::nullopt;
}

template<class ReadMap>
inline std::optional<std::pair<std::uintptr_t, std::uint32_t>> MatchLocaleDescriptor(
    std::span<const std::uint8_t> bytes, ReadMap readMap) {
    if (bytes.size() < localeDescriptorSize) return std::nullopt;
    for (const auto at : {0, 0x28, 0x50})
        if (LocaleField<std::uint32_t>(bytes, at) != 0x3F400000) return std::nullopt;
    std::array<std::uintptr_t, 3> addresses{};
    std::optional<std::pair<std::uintptr_t, std::uint32_t>> match;
    for (std::size_t i = 0; i < addresses.size(); ++i) {
        const auto desc = bytes.subspan(i * 0x28);
        const auto cap = LocaleField<std::uint64_t>(desc, 8);
        const auto ptr = LocaleField<std::uint64_t>(desc, 16);
        const auto count = LocaleField<std::uint64_t>(desc, 24);
        if (cap < 4 || cap > 64 || !std::has_single_bit(cap) || count < (i == 0 ? 1u : 2u) || count > cap ||
            !ptr || std::ranges::find(addresses, ptr) != addresses.end()) return std::nullopt;
        addresses[i] = ptr;
        std::array<std::uint64_t, 64> buckets{};
        auto map = std::span(buckets).first(cap);
        if (!readMap(ptr, map) || static_cast<std::uint64_t>(std::ranges::count(map, localeEmpty)) != cap - count)
            return std::nullopt;
        if (i > 0) {
            const auto first = i == 1 ? localePair161 : localePair84;
            const auto second = i == 1 ? localePair91 : localePair65;
            if (std::ranges::find(map, first) == map.end() || std::ranges::find(map, second) == map.end())
                return std::nullopt;
            continue;
        }
        for (std::size_t slot = 0; slot < map.size(); ++slot) {
            if (static_cast<std::uint32_t>(map[slot]) != 6) continue;
            const auto value = static_cast<std::uint32_t>(map[slot] >> 32);
            if (match || value > 11) return std::nullopt;
            match = std::pair{ptr + slot * 8, value};
        }
        if (!match) return std::nullopt;
    }
    return match;
}

template<class Visit>
inline void VisitLocaleAnchors(std::span<const std::uint8_t> bytes, std::size_t scan,
                               const std::optional<LocalePrefixes>& prefixes, Visit visit) {
    const auto entry = _mm_set1_epi8(prefixes ? (*prefixes)[0][0] : 0x06);
    const auto desc = _mm_set1_epi8(prefixes ? (*prefixes)[1][0] : 0x40);
    std::size_t i = 0;
    scan = std::min(scan, bytes.size() - (prefixes && !bytes.empty()));
    for (; i + 16 <= scan; i += 16) {
        const auto block = _mm_loadu_si128(reinterpret_cast<const __m128i*>(bytes.data() + i));
        auto a = _mm_cmpeq_epi8(block, entry);
        auto b = _mm_cmpeq_epi8(block, desc);
        if (prefixes) {
            const auto next = _mm_loadu_si128(reinterpret_cast<const __m128i*>(bytes.data() + i + 1));
            a = _mm_and_si128(a, _mm_cmpeq_epi8(next, _mm_set1_epi8((*prefixes)[0][1])));
            b = _mm_and_si128(b, _mm_cmpeq_epi8(next, _mm_set1_epi8((*prefixes)[1][1])));
        }
        const auto entries = static_cast<unsigned>(_mm_movemask_epi8(a));
        const auto descriptors = static_cast<unsigned>(_mm_movemask_epi8(b));
        for (auto mask = entries | descriptors; mask; mask &= mask - 1) {
            const auto shift = std::countr_zero(mask);
            if (entries & (1u << shift)) visit(i + shift, LocaleAnchor::entry);
            if (descriptors & (1u << shift)) visit(i + shift, LocaleAnchor::descriptor);
        }
    }
    for (; i < scan; ++i) {
        if (prefixes) {
            if (bytes[i] == (*prefixes)[0][0] && bytes[i + 1] == (*prefixes)[0][1]) visit(i, LocaleAnchor::entry);
            if (bytes[i] == (*prefixes)[1][0] && bytes[i + 1] == (*prefixes)[1][1]) visit(i, LocaleAnchor::descriptor);
        } else {
            if (bytes[i] == 0x06) visit(i, LocaleAnchor::entry);
            if (bytes[i] == 0x40) visit(i, LocaleAnchor::descriptor);
        }
    }
}
