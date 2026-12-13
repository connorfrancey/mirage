#include "runtime/engine/gc_monitor.h"

#include "core/clock.h"
#include "core/hooking.h"
#include "core/profile.h"
#include "runtime/engine/symbols.h"
#if MIRAGE_GAME
#include "sdk/SDK.hpp"
#endif

#include <spdlog/spdlog.h>

#include <atomic>
#include <cstdio>
#include <mutex>

namespace mirage::gc
{
    namespace
    {
        using CollectGarbageFn = void(__cdecl *)(std::uint64_t keepFlags, std::int32_t fullPurge);
        using IncrementalPurgeFn = void(__cdecl *)(std::int32_t useTimeLimit, float timeLimit);

        CollectGarbageFn oCollectGarbage = nullptr;
        IncrementalPurgeFn oIncrementalPurge = nullptr;

        std::atomic<bool> g_installed{false};
        std::mutex g_mutex;
        Stats g_stats;

        std::uint32_t ObjectCount()
        {
#if MIRAGE_GAME
            const auto &objs = Classes::UObject::GetGlobalObjects();
            return static_cast<std::uint32_t>(objs.Num());
#else
            return 0;
#endif
        }

        void __cdecl CollectGarbageHook(std::uint64_t keepFlags, std::int32_t fullPurge)
        {
            PROF_ZONE("UE3::CollectGarbage");
            const std::uint32_t before = ObjectCount();
            const clk::Ticks t0 = clk::Now();
            oCollectGarbage(keepFlags, fullPurge);
            const double ms = clk::Seconds(clk::Now() - t0) * 1000.0;
            const std::uint32_t after = ObjectCount();
            RecordCollect(ms, fullPurge != 0, before, after);
        }

        void __cdecl IncrementalPurgeHook(std::int32_t useTimeLimit, float timeLimit)
        {
            PROF_ZONE("UE3::IncrementalPurgeGarbage");
            const clk::Ticks t0 = clk::Now();
            oIncrementalPurge(useTimeLimit, timeLimit);
            const double ms = clk::Seconds(clk::Now() - t0) * 1000.0;
            RecordPurge(ms);
        }
    } // namespace

    void RecordCollect(double ms, bool fullPurge, std::uint32_t objectsBefore, std::uint32_t objectsAfter) noexcept
    {
        std::lock_guard lock(g_mutex);
        ++g_stats.collectRuns;
        if (fullPurge) ++g_stats.fullPurgeRuns;
        g_stats.totalCollectMs += ms;
        g_stats.lastCollectMs = ms;
        if (ms > g_stats.maxCollectMs) g_stats.maxCollectMs = ms;
        g_stats.lastObjectsBefore = objectsBefore;
        g_stats.lastObjectsAfter = objectsAfter;
    }

    void RecordPurge(double ms) noexcept
    {
        std::lock_guard lock(g_mutex);
        ++g_stats.purgeSlices;
        g_stats.totalPurgeMs += ms;
        g_stats.lastPurgeMs = ms;
        if (ms > g_stats.maxPurgeMs) g_stats.maxPurgeMs = ms;
    }

    bool Install()
    {
        if (g_installed.load(std::memory_order_acquire)) return true;

        void *collect = symbols::Find<void>("UObject::CollectGarbage");
        void *purge = symbols::Find<void>("UObject::IncrementalPurgeGarbage");
        if (!collect)
        {
            spdlog::warn("GC monitor: UObject::CollectGarbage pattern not found");
            return false;
        }
        if (!hooking::Install(collect, reinterpret_cast<void *>(&CollectGarbageHook),
                              reinterpret_cast<void **>(&oCollectGarbage), "UObject::CollectGarbage"))
            return false;

        if (purge)
            hooking::Install(purge, reinterpret_cast<void *>(&IncrementalPurgeHook),
                             reinterpret_cast<void **>(&oIncrementalPurge), "UObject::IncrementalPurgeGarbage");

        g_installed.store(true, std::memory_order_release);
        spdlog::info("GC monitor: hooked CollectGarbage={} IncrementalPurgeGarbage={}", collect, purge);
        return true;
    }

    bool Installed() { return g_installed.load(std::memory_order_acquire); }

    void Reset()
    {
        std::lock_guard lock(g_mutex);
        const bool inst = g_installed.load(std::memory_order_acquire);
        g_stats = Stats{};
        g_stats.installed = inst;
    }

    Stats ReadStats()
    {
        std::lock_guard lock(g_mutex);
        Stats s = g_stats;
        s.installed = g_installed.load(std::memory_order_acquire);
        return s;
    }

    std::string ReportText()
    {
        const Stats s = ReadStats();
        const double avgCollect = s.collectRuns ? s.totalCollectMs / static_cast<double>(s.collectRuns) : 0.0;
        const double avgPurge = s.purgeSlices ? s.totalPurgeMs / static_cast<double>(s.purgeSlices) : 0.0;
        char buf[280];
        std::snprintf(buf, sizeof buf,
                      "UE3 GC (%s): %llu runs (%llu full), avg %.2f ms, max %.2f ms, total %.1f ms | "
                      "purge slices=%llu (avg %.2f ms, max %.2f ms) | GObjects %u -> %u",
                      s.installed ? "hooked" : "unhooked", static_cast<unsigned long long>(s.collectRuns),
                      static_cast<unsigned long long>(s.fullPurgeRuns), avgCollect, s.maxCollectMs, s.totalCollectMs,
                      static_cast<unsigned long long>(s.purgeSlices), avgPurge, s.maxPurgeMs, s.lastObjectsBefore,
                      s.lastObjectsAfter);
        return buf;
    }
} // namespace mirage::gc
