#include "runtime/mem/engine_malloc.h"

#include "core/clock.h"
#include "core/hooking.h"

#include <spdlog/spdlog.h>

#include <atomic>
#include <cstdio>

namespace mirage::mem::engine_malloc
{
    namespace
    {
        using MallocFn = void *(__thiscall *)(void *, std::uint32_t, std::uint32_t);
        using ReallocFn = void *(__thiscall *)(void *, void *, std::uint32_t, std::uint32_t);
        using FreeFn = void(__thiscall *)(void *, void *);

        MallocFn oMalloc = nullptr;
        ReallocFn oRealloc = nullptr;
        FreeFn oFree = nullptr;

        std::atomic<bool> g_installed{false};
        std::atomic<bool> g_active{false};
        std::atomic<std::size_t> g_largeThreshold{4u << 20};

        std::atomic<std::uint64_t> g_mallocCalls{0};
        std::atomic<std::uint64_t> g_reallocCalls{0};
        std::atomic<std::uint64_t> g_freeCalls{0};
        std::atomic<std::uint64_t> g_bytesReq{0};
        std::atomic<std::uint64_t> g_reallocBytesReq{0};
        std::atomic<std::uint64_t> g_largeCount{0};
        std::atomic<std::size_t> g_maxAlloc{0};
        std::atomic<std::uint64_t> g_sizeClass[kSizeClasses] = {};

        struct TimingAcc
        {
            std::atomic<std::uint64_t> samples{0}, sumNs{0}, maxNs{0};
            std::atomic<std::uint64_t> buckets[12] = {};

            void Add(double ns) noexcept
            {
                const auto n = static_cast<std::uint64_t>(ns < 0.0 ? 0.0 : ns);
                samples.fetch_add(1, std::memory_order_relaxed);
                sumNs.fetch_add(n, std::memory_order_relaxed);
                std::uint64_t m = maxNs.load(std::memory_order_relaxed);
                while (n > m && !maxNs.compare_exchange_weak(m, n, std::memory_order_relaxed)) {}
                int b = 0;
                for (std::uint64_t limit = 64; b < 11 && n >= limit; limit <<= 1) ++b;
                buckets[b].fetch_add(1, std::memory_order_relaxed);
            }

            void Reset() noexcept
            {
                samples.store(0, std::memory_order_relaxed);
                sumNs.store(0, std::memory_order_relaxed);
                maxNs.store(0, std::memory_order_relaxed);
                for (auto &b: buckets) b.store(0, std::memory_order_relaxed);
            }

            Timing Read() const noexcept
            {
                Timing t;
                t.samples = samples.load(std::memory_order_relaxed);
                t.averageNs = t.samples
                                  ? static_cast<double>(sumNs.load(std::memory_order_relaxed)) /
                                        static_cast<double>(t.samples)
                                  : 0.0;
                t.maxNs = static_cast<double>(maxNs.load(std::memory_order_relaxed));
                for (int i = 0; i < 12; ++i) t.buckets[i] = buckets[i].load(std::memory_order_relaxed);
                return t;
            }
        };

        TimingAcc g_mallocTiming, g_freeTiming;
        thread_local std::uint32_t t_sampleCounter = 0;
        constexpr std::uint32_t kSampleMask = 1023; // Time 1 in 1024 engine allocator calls

        bool SampleNow() noexcept { return (++t_sampleCounter & kSampleMask) == 0; }

        void *__fastcall MallocHook(void *self, void * /*edx*/, std::uint32_t size, std::uint32_t align)
        {
            if (!g_active.load(std::memory_order_relaxed)) return oMalloc(self, size, align);
            const bool timed = SampleNow();
            const clk::Ticks t0 = timed ? clk::Now() : 0;
            void *p = oMalloc(self, size, align);
            const double ns = timed ? clk::Seconds(clk::Now() - t0) * 1e9 : -1.0;
            RecordMalloc(size, ns);
            return p;
        }

        void *__fastcall ReallocHook(void *self, void * /*edx*/, void *orig, std::uint32_t count, std::uint32_t align)
        {
            if (!g_active.load(std::memory_order_relaxed)) return oRealloc(self, orig, count, align);
            const bool timed = SampleNow();
            const clk::Ticks t0 = timed ? clk::Now() : 0;
            void *p = oRealloc(self, orig, count, align);
            const double ns = timed ? clk::Seconds(clk::Now() - t0) * 1e9 : -1.0;
            RecordRealloc(count, ns);
            return p;
        }

        void __fastcall FreeHook(void *self, void * /*edx*/, void *orig)
        {
            if (!g_active.load(std::memory_order_relaxed))
            {
                oFree(self, orig);
                return;
            }
            const bool timed = SampleNow();
            const clk::Ticks t0 = timed ? clk::Now() : 0;
            oFree(self, orig);
            const double ns = timed ? clk::Seconds(clk::Now() - t0) * 1e9 : -1.0;
            RecordFree(ns);
        }
    } // namespace

    void RecordMalloc(std::size_t bytes, double ns) noexcept
    {
        g_mallocCalls.fetch_add(1, std::memory_order_relaxed);
        g_bytesReq.fetch_add(bytes, std::memory_order_relaxed);
        g_sizeClass[SizeClassOf(bytes)].fetch_add(1, std::memory_order_relaxed);
        std::size_t m = g_maxAlloc.load(std::memory_order_relaxed);
        while (bytes > m && !g_maxAlloc.compare_exchange_weak(m, bytes, std::memory_order_relaxed)) {}
        const std::size_t large = g_largeThreshold.load(std::memory_order_relaxed);
        if (large && bytes >= large) g_largeCount.fetch_add(1, std::memory_order_relaxed);
        if (ns >= 0.0) g_mallocTiming.Add(ns);
    }

    void RecordRealloc(std::size_t bytes, double ns) noexcept
    {
        g_reallocCalls.fetch_add(1, std::memory_order_relaxed);
        g_reallocBytesReq.fetch_add(bytes, std::memory_order_relaxed);
        if (bytes > 0)
        {
            g_sizeClass[SizeClassOf(bytes)].fetch_add(1, std::memory_order_relaxed);
            std::size_t m = g_maxAlloc.load(std::memory_order_relaxed);
            while (bytes > m && !g_maxAlloc.compare_exchange_weak(m, bytes, std::memory_order_relaxed)) {}
            const std::size_t large = g_largeThreshold.load(std::memory_order_relaxed);
            if (large && bytes >= large) g_largeCount.fetch_add(1, std::memory_order_relaxed);
        }
        if (ns >= 0.0) g_mallocTiming.Add(ns);
    }

    void RecordFree(double ns) noexcept
    {
        g_freeCalls.fetch_add(1, std::memory_order_relaxed);
        if (ns >= 0.0) g_freeTiming.Add(ns);
    }

    bool Install(void *fmallocInstance)
    {
        if (g_installed.load(std::memory_order_acquire)) return true;
        if (!fmallocInstance) return false;

        void **vtable = *reinterpret_cast<void ***>(fmallocInstance);
        if (!vtable || !vtable[1] || !vtable[2] || !vtable[3]) return false;

        const bool ok =
            hooking::Install(vtable[1], reinterpret_cast<void *>(&MallocHook), reinterpret_cast<void **>(&oMalloc),
                             "GMalloc->Malloc") &&
            hooking::Install(vtable[2], reinterpret_cast<void *>(&ReallocHook), reinterpret_cast<void **>(&oRealloc),
                             "GMalloc->Realloc") &&
            hooking::Install(vtable[3], reinterpret_cast<void *>(&FreeHook), reinterpret_cast<void **>(&oFree),
                             "GMalloc->Free");
        if (!ok)
        {
            spdlog::warn("Memory: could not instrument GMalloc vtable");
            return false;
        }
        g_installed.store(true, std::memory_order_release);
        spdlog::info("Memory: GMalloc read-only instrumentation ready (Malloc={}, Realloc={}, Free={})", vtable[1],
                     vtable[2], vtable[3]);
        return true;
    }

    bool Installed() { return g_installed.load(std::memory_order_acquire); }
    void SetActive(bool on) { g_active.store(on, std::memory_order_release); }
    bool Active() { return g_active.load(std::memory_order_relaxed); }
    void SetLargeThreshold(std::size_t bytes) { g_largeThreshold.store(bytes, std::memory_order_relaxed); }

    void Reset()
    {
        g_mallocCalls.store(0, std::memory_order_relaxed);
        g_reallocCalls.store(0, std::memory_order_relaxed);
        g_freeCalls.store(0, std::memory_order_relaxed);
        g_bytesReq.store(0, std::memory_order_relaxed);
        g_reallocBytesReq.store(0, std::memory_order_relaxed);
        g_largeCount.store(0, std::memory_order_relaxed);
        g_maxAlloc.store(0, std::memory_order_relaxed);
        for (auto &c: g_sizeClass) c.store(0, std::memory_order_relaxed);
        g_mallocTiming.Reset();
        g_freeTiming.Reset();
    }

    Stats ReadStats()
    {
        Stats s;
        s.installed = g_installed.load(std::memory_order_acquire);
        s.active = g_active.load(std::memory_order_relaxed);
        s.mallocCalls = g_mallocCalls.load(std::memory_order_relaxed);
        s.reallocCalls = g_reallocCalls.load(std::memory_order_relaxed);
        s.freeCalls = g_freeCalls.load(std::memory_order_relaxed);
        s.bytesRequested = g_bytesReq.load(std::memory_order_relaxed);
        s.reallocBytesRequested = g_reallocBytesReq.load(std::memory_order_relaxed);
        s.largeAllocations = g_largeCount.load(std::memory_order_relaxed);
        s.maxSingleAllocation = g_maxAlloc.load(std::memory_order_relaxed);
        for (int i = 0; i < kSizeClasses; ++i) s.sizeClass[i] = g_sizeClass[i].load(std::memory_order_relaxed);
        s.mallocTiming = g_mallocTiming.Read();
        s.freeTiming = g_freeTiming.Read();
        return s;
    }

    std::string ReportText()
    {
        const Stats s = ReadStats();
        char buf[320];
        std::snprintf(buf, sizeof buf,
                      "GMalloc (%s, %s): malloc=%llu (%.1f MB) realloc=%llu (%.1f MB) free=%llu | "
                      "max=%zu B | large=%llu | avg malloc=%.0f ns free=%.0f ns",
                      s.installed ? "hooked" : "unhooked", s.active ? "active" : "idle",
                      static_cast<unsigned long long>(s.mallocCalls),
                      static_cast<double>(s.bytesRequested) / (1024.0 * 1024.0),
                      static_cast<unsigned long long>(s.reallocCalls),
                      static_cast<double>(s.reallocBytesRequested) / (1024.0 * 1024.0),
                      static_cast<unsigned long long>(s.freeCalls), s.maxSingleAllocation,
                      static_cast<unsigned long long>(s.largeAllocations), s.mallocTiming.averageNs,
                      s.freeTiming.averageNs);
        return buf;
    }
} // namespace mirage::mem::engine_malloc
