#pragma once

#include <span>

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
