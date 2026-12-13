#pragma once
// Read-only telemetry for UE3's garbage collector (UObject::CollectGarbage and UObject::IncrementalPurgeGarbage).
// Times every GC run and incremental purge slice with clk::Now() (TSC) and feeds PROF_ZONE("UE3::CollectGarbage") /
// PROF_ZONE("UE3::IncrementalPurgeGarbage"). Never modifies GC behavior or flags.

#include <cstdint>
#include <string>

namespace mirage::gc
{
    struct Stats
    {
        bool installed = false;
        std::uint64_t collectRuns = 0;
        std::uint64_t fullPurgeRuns = 0;
        std::uint64_t purgeSlices = 0;
        double totalCollectMs = 0.0;
        double maxCollectMs = 0.0;
        double lastCollectMs = 0.0;
        double totalPurgeMs = 0.0;
        double maxPurgeMs = 0.0;
        double lastPurgeMs = 0.0;
        std::uint32_t lastObjectsBefore = 0;
        std::uint32_t lastObjectsAfter = 0;
    };

    // Hooks UObject::CollectGarbage and UObject::IncrementalPurgeGarbage via symbols.toml. Call after game::Init().
    bool Install();
    bool Installed();

    void Reset();
    Stats ReadStats();
    std::string ReportText();

    // Direct recording hooks (used internally and by offline unit tests).
    void RecordCollect(double ms, bool fullPurge, std::uint32_t objectsBefore, std::uint32_t objectsAfter) noexcept;
    void RecordPurge(double ms) noexcept;
} // namespace mirage::gc
