#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <span>

struct ClientOffsets {
    std::uint32_t uncensor_rva{};
    std::uint32_t svc_rva{};
    std::uint32_t region_rva{};
    std::uint32_t sig_rva{};
    std::uint32_t svc_value_off{};
};

struct ResolvedOffsets {
    ClientOffsets offsets;
    std::uint32_t fallback_svc_rva{};
};

enum class ScanError { unreadable, invalid_image, no_match, ambiguous };

using MemoryReader = std::function<bool(std::uintptr_t, std::span<std::uint8_t>)>;

[[nodiscard]] std::expected<ResolvedOffsets, ScanError> ValidateConfiguredOffsets(
    const MemoryReader& read, std::uintptr_t base, const ClientOffsets& configured,
    std::span<const std::uint8_t> fileHeaders);

[[nodiscard]] std::expected<ResolvedOffsets, ScanError> ScanOffsets(
    const MemoryReader& read, std::uintptr_t base, const ClientOffsets& fallback,
    std::span<const std::uint8_t> fileHeaders = {});
