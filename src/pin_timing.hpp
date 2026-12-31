#pragma once

#include "offset_scan.hpp"

#include <cstdint>

inline constexpr std::uint64_t patchWindowMs = 20000;
inline constexpr std::uint64_t fullWriteWindowMs = 10000;
inline constexpr std::uint64_t slowWriteIntervalMs = 50;
inline constexpr std::uint64_t processPollMs = 25;
inline constexpr std::uint64_t serviceProbeMs = patchWindowMs;

constexpr bool TightServiceProbe(std::uint64_t elapsed) {
    return elapsed >= 400 && elapsed < 1200;
}

inline constexpr std::uint64_t serviceSettleMs = 500;
inline constexpr std::uint64_t pinRetryIntervalMs = 1000;
inline constexpr std::uint64_t standardScanMs = 2500;

constexpr bool ShouldRetryScan(ScanError error, std::uint64_t age) {
    return age < patchWindowMs && (error == ScanError::unreadable || error == ScanError::no_match);
}

constexpr bool ShouldRetryPin(bool running, bool retryable, std::uint64_t sinceAttempt, std::uint64_t age) {
    return !running && retryable && sinceAttempt >= pinRetryIntervalMs && age < patchWindowMs;
}
