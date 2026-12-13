#include "core/profiler/recorder.h"
#include "util/glz_compat.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace prof::recorder
{
    std::atomic<bool> g_active{false};

    namespace
    {
        constexpr std::size_t kZoneRingCapacity = 4096;
        constexpr std::size_t kFrameWindow = 1024;
        constexpr std::size_t kMaxHitches = 128;
        constexpr std::size_t kMaxDynName = 48;

        struct ZoneSample
        {
            const char *literalName = nullptr;
            char dynName[kMaxDynName]{};
            clk::Ticks duration = 0;
        };

        struct ThreadRing
        {
            std::mutex lock; // Held briefly only on TakeSnapshot / Reset; writer uses try_lock or atomic index
            std::array<ZoneSample, kZoneRingCapacity> samples{};
            std::atomic<std::uint64_t> writeCount{0};
            std::uint64_t generation = 0;

            void Push(const char *literal, const char *dyn, std::size_t len, clk::Ticks dur) noexcept
            {
                const std::uint64_t idx = writeCount.fetch_add(1, std::memory_order_relaxed);
                ZoneSample &slot = samples[static_cast<std::size_t>(idx % kZoneRingCapacity)];
                slot.literalName = literal;
                if (!literal && dyn)
                {
                    const std::size_t n = std::min(len, kMaxDynName - 1);
                    std::memcpy(slot.dynName, dyn, n);
                    slot.dynName[n] = '\0';
                } else
                {
                    slot.dynName[0] = '\0';
                }
                slot.duration = dur;
            }
        };

        struct FrameRing
        {
            std::mutex lock;
            std::array<double, kFrameWindow> samplesMs{};
            std::uint64_t totalCount = 0;
            clk::Ticks lastMark = 0;

            void Reset()
            {
                std::lock_guard g(lock);
                totalCount = 0;
                lastMark = 0;
            }
        };

        std::mutex g_registryMutex;
        std::vector<ThreadRing *> g_rings;
        std::atomic<std::uint64_t> g_generation{1};
        std::atomic<clk::Ticks> g_startedAt{0};
        std::atomic<double> g_hitchThresholdMs{20.0};

        FrameRing g_renderFrames;
        FrameRing g_gameTickFrames;

        std::mutex g_hitchMutex;
        std::array<HitchEvent, kMaxHitches> g_hitches{};
        std::size_t g_hitchCount = 0;
        std::size_t g_hitchHead = 0;

        struct ThreadRingHolder
        {
            ThreadRing ring;

            ThreadRingHolder()
            {
                std::lock_guard g(g_registryMutex);
                ring.generation = g_generation.load(std::memory_order_relaxed);
                g_rings.push_back(&ring);
            }

            ~ThreadRingHolder()
            {
                std::lock_guard g(g_registryMutex);
                auto it = std::find(g_rings.begin(), g_rings.end(), &ring);
                if (it != g_rings.end()) g_rings.erase(it);
            }
        };

        ThreadRing &LocalRing()
        {
            thread_local ThreadRingHolder holder;
            const std::uint64_t gen = g_generation.load(std::memory_order_relaxed);
            if (holder.ring.generation != gen)
            {
                holder.ring.writeCount.store(0, std::memory_order_relaxed);
                holder.ring.generation = gen;
            }
            return holder.ring;
        }

        double Percentile(const std::vector<double> &sorted, double p)
        {
            if (sorted.empty()) return 0.0;
            if (sorted.size() == 1) return sorted[0];
            const double rank = (p / 100.0) * static_cast<double>(sorted.size() - 1);
            const auto lo = static_cast<std::size_t>(std::floor(rank));
            const auto hi = std::min(lo + 1, sorted.size() - 1);
            const double frac = rank - static_cast<double>(lo);
            return sorted[lo] + (sorted[hi] - sorted[lo]) * frac;
        }

        FrameStats ComputeFrameStats(FrameRing &ring)
        {
            std::vector<double> vals;
            std::uint64_t count = 0;
            {
                std::lock_guard g(ring.lock);
                count = ring.totalCount;
                const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(count, kFrameWindow));
                vals.reserve(n);
                for (std::size_t i = 0; i < n; ++i) vals.push_back(ring.samplesMs[i]);
            }
            FrameStats s;
            s.count = count;
            if (vals.empty()) return s;
            double sum = 0.0;
            for (double v: vals) sum += v;
            std::sort(vals.begin(), vals.end());
            s.avgMs = sum / static_cast<double>(vals.size());
            s.p50Ms = Percentile(vals, 50.0);
            s.p95Ms = Percentile(vals, 95.0);
            s.p99Ms = Percentile(vals, 99.0);
            s.maxMs = vals.back();
            return s;
        }
    } // namespace

    void Start(double hitchThresholdMs)
    {
        g_hitchThresholdMs.store(hitchThresholdMs > 0.0 ? hitchThresholdMs : 20.0, std::memory_order_relaxed);
        Reset();
        g_startedAt.store(clk::Now(), std::memory_order_relaxed);
        g_active.store(true, std::memory_order_release);
    }

    void Stop()
    {
        g_active.store(false, std::memory_order_release);
    }

    void Reset()
    {
        g_generation.fetch_add(1, std::memory_order_acq_rel);
        {
            std::lock_guard g(g_registryMutex);
            for (ThreadRing *r: g_rings)
            {
                r->writeCount.store(0, std::memory_order_relaxed);
                r->generation = g_generation.load(std::memory_order_relaxed);
            }
        }
        g_renderFrames.Reset();
        g_gameTickFrames.Reset();
        {
            std::lock_guard g(g_hitchMutex);
            g_hitchCount = 0;
            g_hitchHead = 0;
        }
        g_startedAt.store(clk::Now(), std::memory_order_relaxed);
    }

    void RecordZone(const char *literalName, clk::Ticks start, clk::Ticks end) noexcept
    {
        if (!literalName || end < start) return;
        LocalRing().Push(literalName, nullptr, 0, end - start);
    }

    void RecordZoneDynamic(const char *name, std::size_t len, clk::Ticks start, clk::Ticks end) noexcept
    {
        if (!name || len == 0 || end < start) return;
        LocalRing().Push(nullptr, name, len, end - start);
    }

    void RecordFrame(FrameTrack track) noexcept
    {
        if (!Active()) return;
        const clk::Ticks now = clk::Now();
        FrameRing &ring = track == FrameTrack::Render ? g_renderFrames : g_gameTickFrames;

        double dtMs = 0.0;
        std::uint64_t frameIdx = 0;
        bool hasSample = false;
        {
            std::lock_guard g(ring.lock);
            if (ring.lastMark != 0 && now >= ring.lastMark)
            {
                dtMs = clk::Seconds(now - ring.lastMark) * 1000.0;
                ring.samplesMs[static_cast<std::size_t>(ring.totalCount % kFrameWindow)] = dtMs;
                frameIdx = ring.totalCount;
                ++ring.totalCount;
                hasSample = true;
            }
            ring.lastMark = now;
        }

        if (hasSample && dtMs >= g_hitchThresholdMs.load(std::memory_order_relaxed))
        {
            const clk::Ticks started = g_startedAt.load(std::memory_order_relaxed);
            const double atSec = started && now >= started ? clk::Seconds(now - started) : 0.0;
            std::lock_guard g(g_hitchMutex);
            g_hitches[g_hitchHead] = {track, frameIdx, dtMs, atSec};
            g_hitchHead = (g_hitchHead + 1) % kMaxHitches;
            if (g_hitchCount < kMaxHitches) ++g_hitchCount;
        }
    }

    void RecordFrameNamed(const char *name) noexcept
    {
        if (!Active() || !name) return;
        if (std::strcmp(name, "EngineTick") == 0 || std::strcmp(name, "GameTick") == 0)
            RecordFrame(FrameTrack::GameTick);
        else
            RecordFrame(FrameTrack::Render);
    }

    Snapshot TakeSnapshot()
    {
        Snapshot snap;
        snap.recording = Active();
        snap.hitchThresholdMs = g_hitchThresholdMs.load(std::memory_order_relaxed);
        const clk::Ticks started = g_startedAt.load(std::memory_order_relaxed);
        const clk::Ticks now = clk::Now();
        if (started && now >= started) snap.elapsedSeconds = clk::Seconds(now - started);

        snap.render = ComputeFrameStats(g_renderFrames);
        snap.gameTick = ComputeFrameStats(g_gameTickFrames);

        {
            std::lock_guard g(g_hitchMutex);
            snap.hitches.reserve(g_hitchCount);
            const std::size_t startIdx = g_hitchCount < kMaxHitches ? 0 : g_hitchHead;
            for (std::size_t i = 0; i < g_hitchCount; ++i)
                snap.hitches.push_back(g_hitches[(startIdx + i) % kMaxHitches]);
        }

        std::unordered_map<std::string, std::vector<double>> byZone;
        const std::uint64_t gen = g_generation.load(std::memory_order_acquire);
        {
            std::lock_guard g(g_registryMutex);
            for (ThreadRing *r: g_rings)
            {
                if (r->generation != gen) continue;
                const std::uint64_t total = r->writeCount.load(std::memory_order_acquire);
                const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(total, kZoneRingCapacity));
                for (std::size_t i = 0; i < n; ++i)
                {
                    const ZoneSample &s = r->samples[i];
                    const char *name = s.literalName ? s.literalName : s.dynName;
                    if (!name || name[0] == '\0') continue;
                    byZone[name].push_back(clk::Seconds(s.duration) * 1000.0);
                }
            }
        }

        snap.zones.reserve(byZone.size());
        for (auto &[name, vals]: byZone)
        {
            if (vals.empty()) continue;
            double sum = 0.0;
            for (double v: vals) sum += v;
            std::sort(vals.begin(), vals.end());
            ZoneStats z;
            z.name = name;
            z.calls = vals.size();
            z.totalMs = sum;
            z.avgMs = sum / static_cast<double>(vals.size());
            z.p50Ms = Percentile(vals, 50.0);
            z.p95Ms = Percentile(vals, 95.0);
            z.p99Ms = Percentile(vals, 99.0);
            z.maxMs = vals.back();
            snap.zones.push_back(std::move(z));
        }

        std::sort(snap.zones.begin(), snap.zones.end(), [](const ZoneStats &a, const ZoneStats &b)
        {
            return a.totalMs > b.totalMs;
        });
        return snap;
    }

    std::string ReportText(std::size_t maxZones)
    {
        const Snapshot s = TakeSnapshot();
        std::string out;
        char buf[256];
        std::snprintf(buf, sizeof buf, "Profiler (%s, %.2f s, hitch >= %.1f ms, %zu hitches)\n",
                      s.recording ? "recording" : "stopped", s.elapsedSeconds, s.hitchThresholdMs, s.hitches.size());
        out += buf;

        auto addTrack = [&](const char *label, const FrameStats &f)
        {
            std::snprintf(buf, sizeof buf,
                          "  %-10s: %llu frames | avg %.2f ms | p50 %.2f | p95 %.2f | p99 %.2f | max %.2f\n",
                          label, static_cast<unsigned long long>(f.count), f.avgMs, f.p50Ms, f.p95Ms, f.p99Ms, f.maxMs);
            out += buf;
        };
        addTrack("Render", s.render);
        addTrack("GameTick", s.gameTick);

        const std::size_t limit = std::min(maxZones, s.zones.size());
        if (limit > 0)
        {
            out += "  Top zones:\n";
            for (std::size_t i = 0; i < limit; ++i)
            {
                const ZoneStats &z = s.zones[i];
                std::snprintf(buf, sizeof buf,
                              "    %-28s calls=%6llu total=%7.2fms avg=%6.3fms p95=%6.3fms p99=%6.3fms max=%6.3fms\n",
                              z.name.c_str(), static_cast<unsigned long long>(z.calls), z.totalMs, z.avgMs, z.p95Ms,
                              z.p99Ms, z.maxMs);
                out += buf;
            }
        }
        return out;
    }

    std::string ReportJson(std::size_t maxZones)
    {
        const Snapshot s = TakeSnapshot();
        auto trackJson = [](const FrameStats &f)
        {
            jc::json j = jc::new_object();
            j["count"] = static_cast<int>(f.count);
            j["avgMs"] = f.avgMs;
            j["p50Ms"] = f.p50Ms;
            j["p95Ms"] = f.p95Ms;
            j["p99Ms"] = f.p99Ms;
            j["maxMs"] = f.maxMs;
            return j;
        };

        jc::json root = jc::new_object();
        root["recording"] = s.recording;
        root["elapsedSeconds"] = s.elapsedSeconds;
        root["hitchThresholdMs"] = s.hitchThresholdMs;
        root["render"] = trackJson(s.render);
        root["gameTick"] = trackJson(s.gameTick);

        jc::json hitches = jc::new_array();
        for (const HitchEvent &h: s.hitches)
        {
            jc::json hj = jc::new_object();
            hj["track"] = h.track == FrameTrack::Render ? "render" : "gameTick";
            hj["frame"] = static_cast<int>(h.frameIndex);
            hj["durationMs"] = h.durationMs;
            hj["atSeconds"] = h.atSeconds;
            jc::push(hitches, std::move(hj));
        }
        root["hitches"] = std::move(hitches);

        jc::json zones = jc::new_array();
        const std::size_t limit = std::min(maxZones, s.zones.size());
        for (std::size_t i = 0; i < limit; ++i)
        {
            const ZoneStats &z = s.zones[i];
            jc::json zj = jc::new_object();
            zj["name"] = z.name;
            zj["calls"] = static_cast<int>(z.calls);
            zj["totalMs"] = z.totalMs;
            zj["avgMs"] = z.avgMs;
            zj["p50Ms"] = z.p50Ms;
            zj["p95Ms"] = z.p95Ms;
            zj["p99Ms"] = z.p99Ms;
            zj["maxMs"] = z.maxMs;
            jc::push(zones, std::move(zj));
        }
        root["zones"] = std::move(zones);
        return jc::dump(root, true);
    }
} // namespace prof::recorder
