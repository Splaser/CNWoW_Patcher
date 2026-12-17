#pragma once

#include <span>
#include <cstdint>
#include <optional>

enum class ClientPatchProgress { waiting, finished, applied };

constexpr bool ShouldAutoExit(std::span<const ClientPatchProgress> clients, bool localeWorkerBusy) {
    if (localeWorkerBusy) return false;
    bool applied = false;
    for (const auto client : clients) {
        if (client == ClientPatchProgress::waiting) return false;
        applied |= client == ClientPatchProgress::applied;
    }
    return applied;
}

constexpr std::uint64_t UpdateAutoExitDeadline(std::uint64_t deadline, std::uint64_t now,
                                              std::uint64_t delay, bool enabled, std::optional<bool> ready) {
    if (!enabled || ready == false) return 0;
    if (ready == true && !deadline) return now + delay;
    return deadline;
}
