#pragma once

#include <cstdint>

inline constexpr std::uint64_t patchWindowMs = 20000;
inline constexpr std::uint64_t fullWriteWindowMs = 10000;
inline constexpr std::uint64_t slowWriteIntervalMs = 50;
inline constexpr std::uint64_t serviceSettleMs = 500;
inline constexpr std::uint64_t pinRetryIntervalMs = 1000;

constexpr bool ShouldRetryPin(bool running, bool retryable, std::uint64_t sinceAttempt, std::uint64_t age) {
    return !running && retryable && sinceAttempt >= pinRetryIntervalMs && age < patchWindowMs;
}
