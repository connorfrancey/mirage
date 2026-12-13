#pragma once
// Lightweight in-process frame-time and zone profiler recorder (P1 of docs/performance/PERFORMANCE_ROADMAP.md).
//
// Design constraints:
//   - Uses clk::Now() (TSC) exclusively, never QueryPerformanceCounter (TAS virtualizes QPC on the game thread).
//   - Disabled fast path is a single relaxed atomic load + predicted branch (~1 ns, zero allocations, zero locks).
//   - Bounded per-thread ring buffers (fixed capacity, zero hot-path heap allocations) safe for 32-bit x86 VA space.
//   - Backend has no ImGui, D3D9, or UE3 dependencies so it builds in Mirage.dll, mirage_tests, and mirage_bench.

#include "core/clock.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace prof::recorder
{
    enum class FrameTrack : std::uint8_t
    {
        Render = 0,
        GameTick = 1,
    };

    struct FrameStats
    {
        std::uint64_t count = 0;
        double avgMs = 0.0;
        double p50Ms = 0.0;
        double p95Ms = 0.0;
        double p99Ms = 0.0;
        double maxMs = 0.0;
    };

    struct HitchEvent
    {
        FrameTrack track = FrameTrack::Render;
        std::uint64_t frameIndex = 0;
        double durationMs = 0.0;
        double atSeconds = 0.0; // Seconds since recording started
    };

    struct ZoneStats
    {
        std::string name;
        std::uint64_t calls = 0;
        double totalMs = 0.0;
        double avgMs = 0.0;
        double p50Ms = 0.0;
        double p95Ms = 0.0;
        double p99Ms = 0.0;
        double maxMs = 0.0;
    };

    struct Snapshot
    {
        bool recording = false;
        double elapsedSeconds = 0.0;
        double hitchThresholdMs = 20.0;
        FrameStats render;
        FrameStats gameTick;
        std::vector<HitchEvent> hitches;
        std::vector<ZoneStats> zones; // Sorted by totalMs descending
    };

    // Global recording gate: checked on every PROF_ZONE / PROF_FRAME via a single relaxed atomic load.
    extern std::atomic<bool> g_active;

    inline bool Active() noexcept { return g_active.load(std::memory_order_relaxed); }

    // Controls recording (any thread). Start() resets previous samples and begins capturing.
    void Start(double hitchThresholdMs = 20.0);
    void Stop();
    void Reset();

    // Hot-path recording hooks (called by PROF_* macros only when Active() is true).
    void RecordZone(const char *literalName, clk::Ticks start, clk::Ticks end) noexcept;
    void RecordZoneDynamic(const char *name, std::size_t len, clk::Ticks start, clk::Ticks end) noexcept;
    void RecordFrame(FrameTrack track) noexcept;
    void RecordFrameNamed(const char *name) noexcept;

    // RAII scope helper for PROF_ZONE / PROF_ZONE_NAMED.
    class ScopedZone
    {
    public:
        explicit ScopedZone(const char *literalName) noexcept
            : literal_(literalName), active_(Active())
        {
            if (active_) start_ = clk::Now();
        }

        ScopedZone(const char *name, std::size_t len) noexcept
            : dynamic_(name), len_(len), active_(Active())
        {
            if (active_) start_ = clk::Now();
        }

        ~ScopedZone() noexcept
        {
            if (!active_) return;
            const clk::Ticks end = clk::Now();
            if (literal_) RecordZone(literal_, start_, end);
            else if (dynamic_) RecordZoneDynamic(dynamic_, len_, start_, end);
        }

        ScopedZone(const ScopedZone &) = delete;
        ScopedZone &operator=(const ScopedZone &) = delete;

    private:
        const char *literal_ = nullptr;
        const char *dynamic_ = nullptr;
        std::size_t len_ = 0;
        clk::Ticks start_ = 0;
        bool active_ = false;
    };

    // Aggregation & reporting (safe from any thread).
    Snapshot TakeSnapshot();
    std::string ReportText(std::size_t maxZones = 20);
    std::string ReportJson(std::size_t maxZones = 32);
} // namespace prof::recorder
