#pragma once
// Opt-in, read-only instrumentation for UE3's GMalloc (FMalloc vtable slots +4 Malloc, +8 Realloc, +0xC Free).
//
// Strictly observational: never alters allocator behavior, alignment, ownership, or frees engine memory.
// Zero heap allocations; all counters are lock-free atomics and latency uses clk::Now() (TSC, immune to TAS QPC).
// Disabled fast path is a single relaxed atomic check.

#include "runtime/mem/heap.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace mirage::mem::engine_malloc
{
    struct Stats
    {
        bool installed = false;
        bool active = false;
        std::uint64_t mallocCalls = 0;
        std::uint64_t reallocCalls = 0;
        std::uint64_t freeCalls = 0;
        std::uint64_t bytesRequested = 0;
        std::uint64_t reallocBytesRequested = 0;
        std::uint64_t largeAllocations = 0;
        std::size_t maxSingleAllocation = 0;
        std::uint64_t sizeClass[kSizeClasses] = {};
        Timing mallocTiming;
        Timing freeTiming;
    };

    // Installs detours on FMalloc's Malloc/Realloc/Free (from `fmalloc` vtable, e.g. `*maps::GMallocVariable()`).
    // Safe to call once after maps::Install(). Recording starts disabled until SetActive(true).
    bool Install(void *fmallocInstance);
    bool Installed();

    // Enables/disables counter recording (any thread). Disabled cost is one relaxed atomic load per call.
    void SetActive(bool on);
    bool Active();

    void SetLargeThreshold(std::size_t bytes); // Default 4 MB
    void Reset();
    Stats ReadStats();
    std::string ReportText();

    // Direct observation hooks (also usable in unit tests without installing inline detours).
    void RecordMalloc(std::size_t bytes, double ns) noexcept;
    void RecordRealloc(std::size_t bytes, double ns) noexcept;
    void RecordFree(double ns) noexcept;
} // namespace mirage::mem::engine_malloc
