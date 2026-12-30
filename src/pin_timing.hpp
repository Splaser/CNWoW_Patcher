#pragma once

#include "offset_scan.hpp"

#include <cstdint>

inline constexpr std::uint64_t patchWindowMs = 20000;
inline constexpr std::uint64_t fullWriteWindowMs = 10000;
inline constexpr std::uint64_t slowWriteIntervalMs = 50;
inline constexpr std::uint64_t processPollMs = 25;
inline constexpr std::uint64_t serviceProbeMs = 3000;

constexpr bool TightServiceProbe(std::uint64_t elapsed) {
    return elapsed >= 400 && elapsed < 1200;
}

inline constexpr std::uint64_t serviceSettleMs = 500;
inline constexpr std::uint64_t pinRetryIntervalMs = 1000;
inline constexpr std::uint64_t standardScanMs = 2500;

// The caller also bounds the entire scan loop by its per-attempt deadline.
constexpr bool ShouldRetryScan(ScanError error, bool forever, bool retail, std::uint64_t age) {
    if (error == ScanError::unreadable) return true;
    if (error != ScanError::no_match) return false;
    return forever || age < (retail ? standardScanMs : 1000);
}

constexpr bool ShouldRetryPin(bool running, bool retryable, std::uint64_t sinceAttempt, std::uint64_t age) {
    return !running && retryable && sinceAttempt >= pinRetryIntervalMs && age < patchWindowMs;
}
