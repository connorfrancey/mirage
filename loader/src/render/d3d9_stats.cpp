#include "render/d3d9_stats.h"

#include "core/hooking.h"

#if MIRAGE_GAME
#include <d3d9.h>
#endif
#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <vector>

namespace render::d3d9_stats
{
    namespace
    {
        constexpr std::size_t kMaxRenderStates = 256;
        constexpr std::size_t kMaxStages = 16;
        constexpr std::size_t kHistoryFrames = 256;

        std::atomic<bool> g_installed{false};
        std::atomic<bool> g_installAttempted{false};
        std::atomic<bool> g_active{false};

        // Per-frame accumulator (render thread only)
        FrameMetrics g_cur{};
        std::array<bool, kMaxRenderStates> g_rsValid{};
        std::array<std::uint32_t, kMaxRenderStates> g_rsLast{};
        std::array<bool, kMaxStages> g_texValid{};
        std::array<const void *, kMaxStages> g_texLast{};
        bool g_vsValid = false, g_psValid = false;
        const void *g_vsLast = nullptr;
        const void *g_psLast = nullptr;

        // Rolling history (protected by g_mutex, updated once per frame)
        std::mutex g_mutex;
        std::uint64_t g_totalFrames = 0;
        FrameMetrics g_lastFrame{};
        std::array<FrameMetrics, kHistoryFrames> g_history{};

#if MIRAGE_GAME
        // 3-frame buffered D3D9 GPU timestamp query ring (never stalls the GPU)
        constexpr int kQueryRing = 3;
        struct GpuQuerySlot
        {
            IDirect3DQuery9 *begin = nullptr;
            IDirect3DQuery9 *end = nullptr;
            IDirect3DQuery9 *disjoint = nullptr;
            IDirect3DQuery9 *freq = nullptr;
            bool inFlight = false;
        };
        std::array<GpuQuerySlot, kQueryRing> g_queries{};
        int g_queryCursor = 0;
        bool g_queriesReady = false;
        double g_lastGpuMs = 0.0;

        void ReleaseQueries()
        {
            for (auto &q: g_queries)
            {
                if (q.begin) { q.begin->Release(); q.begin = nullptr; }
                if (q.end) { q.end->Release(); q.end = nullptr; }
                if (q.disjoint) { q.disjoint->Release(); q.disjoint = nullptr; }
                if (q.freq) { q.freq->Release(); q.freq = nullptr; }
                q.inFlight = false;
            }
            g_queriesReady = false;
            g_queryCursor = 0;
        }

        void EnsureQueries(IDirect3DDevice9 *dev)
        {
            if (g_queriesReady || !dev) return;
            for (auto &q: g_queries)
            {
                if (FAILED(dev->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &q.begin)) ||
                    FAILED(dev->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &q.end)) ||
                    FAILED(dev->CreateQuery(D3DQUERYTYPE_TIMESTAMPDISJOINT, &q.disjoint)) ||
                    FAILED(dev->CreateQuery(D3DQUERYTYPE_TIMESTAMPFREQ, &q.freq)))
                {
                    ReleaseQueries();
                    return;
                }
            }
            g_queriesReady = true;
        }

        double PollAndAdvanceGpuTimer(IDirect3DDevice9 *dev)
        {
            EnsureQueries(dev);
            if (!g_queriesReady) return 0.0;

            // Close current slot
            auto &cur = g_queries[g_queryCursor];
            if (cur.inFlight)
            {
                cur.end->Issue(D3DISSUE_END);
                cur.disjoint->Issue(D3DISSUE_END);
            }

            // Advance to oldest slot and non-blockingly poll it
            g_queryCursor = (g_queryCursor + 1) % kQueryRing;
            auto &next = g_queries[g_queryCursor];
            if (next.inFlight)
            {
                BOOL disjoint = TRUE;
                UINT64 t0 = 0, t1 = 0, freq = 0;
                if (next.disjoint->GetData(&disjoint, sizeof disjoint, 0) == S_OK &&
                    next.begin->GetData(&t0, sizeof t0, 0) == S_OK &&
                    next.end->GetData(&t1, sizeof t1, 0) == S_OK &&
                    next.freq->GetData(&freq, sizeof freq, 0) == S_OK &&
                    !disjoint && freq > 0 && t1 >= t0)
                {
                    g_lastGpuMs = static_cast<double>(t1 - t0) * 1000.0 / static_cast<double>(freq);
                }
            }

            // Begin next frame's measurement on this slot
            next.disjoint->Issue(D3DISSUE_BEGIN);
            next.freq->Issue(D3DISSUE_END);
            next.begin->Issue(D3DISSUE_END);
            next.inFlight = true;
            return g_lastGpuMs;
        }

        using DrawPrimitive_t = HRESULT(WINAPI *)(IDirect3DDevice9 *, D3DPRIMITIVETYPE, UINT, UINT);
        using DrawIndexedPrimitive_t = HRESULT(WINAPI *)(IDirect3DDevice9 *, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT);
        using SetRenderState_t = HRESULT(WINAPI *)(IDirect3DDevice9 *, D3DRENDERSTATETYPE, DWORD);
        using SetTexture_t = HRESULT(WINAPI *)(IDirect3DDevice9 *, DWORD, IDirect3DBaseTexture9 *);
        using SetVertexShader_t = HRESULT(WINAPI *)(IDirect3DDevice9 *, IDirect3DVertexShader9 *);
        using SetPixelShader_t = HRESULT(WINAPI *)(IDirect3DDevice9 *, IDirect3DPixelShader9 *);

        DrawPrimitive_t oDrawPrimitive = nullptr;
        DrawIndexedPrimitive_t oDrawIndexedPrimitive = nullptr;
        SetRenderState_t oSetRenderState = nullptr;
        SetTexture_t oSetTexture = nullptr;
        SetVertexShader_t oSetVertexShader = nullptr;
        SetPixelShader_t oSetPixelShader = nullptr;

        HRESULT WINAPI HookDrawPrimitive(IDirect3DDevice9 *dev, D3DPRIMITIVETYPE type, UINT start, UINT count)
        {
            if (g_active.load(std::memory_order_relaxed)) RecordDraw(count);
            return oDrawPrimitive(dev, type, start, count);
        }

        HRESULT WINAPI HookDrawIndexedPrimitive(IDirect3DDevice9 *dev, D3DPRIMITIVETYPE type, INT baseV, UINT minV,
                                                UINT numV, UINT startIdx, UINT primCount)
        {
            if (g_active.load(std::memory_order_relaxed)) RecordDraw(primCount);
            return oDrawIndexedPrimitive(dev, type, baseV, minV, numV, startIdx, primCount);
        }

        HRESULT WINAPI HookSetRenderState(IDirect3DDevice9 *dev, D3DRENDERSTATETYPE state, DWORD value)
        {
            if (g_active.load(std::memory_order_relaxed))
                RecordRenderState(static_cast<std::uint32_t>(state), static_cast<std::uint32_t>(value));
            return oSetRenderState(dev, state, value);
        }

        HRESULT WINAPI HookSetTexture(IDirect3DDevice9 *dev, DWORD stage, IDirect3DBaseTexture9 *tex)
        {
            if (g_active.load(std::memory_order_relaxed)) RecordTexture(stage, tex);
            return oSetTexture(dev, stage, tex);
        }

        HRESULT WINAPI HookSetVertexShader(IDirect3DDevice9 *dev, IDirect3DVertexShader9 *vs)
        {
            if (g_active.load(std::memory_order_relaxed)) RecordShader(false, vs);
            return oSetVertexShader(dev, vs);
        }

        HRESULT WINAPI HookSetPixelShader(IDirect3DDevice9 *dev, IDirect3DPixelShader9 *ps)
        {
            if (g_active.load(std::memory_order_relaxed)) RecordShader(true, ps);
            return oSetPixelShader(dev, ps);
        }
#endif

        void ResetPerFrameTrackers() noexcept
        {
            g_cur = FrameMetrics{};
            g_rsValid.fill(false);
            g_texValid.fill(false);
            g_vsValid = false;
            g_psValid = false;
        }

        double Percentile(const std::vector<double> &sorted, double p)
        {
            if (sorted.empty()) return 0.0;
            if (sorted.size() == 1) return sorted[0];
            const double rank = (p / 100.0) * static_cast<double>(sorted.size() - 1);
            const auto lo = static_cast<std::size_t>(std::floor(rank));
            const auto hi = std::min(lo + 1, sorted.size() - 1);
            return sorted[lo] + (sorted[hi] - sorted[lo]) * (rank - static_cast<double>(lo));
        }
    } // namespace

    void RecordDraw(std::uint32_t primitiveCount) noexcept
    {
        ++g_cur.drawCalls;
        g_cur.primitives += primitiveCount;
    }

    void RecordRenderState(std::uint32_t state, std::uint32_t value) noexcept
    {
        ++g_cur.renderStateCalls;
        if (state < kMaxRenderStates)
        {
            if (g_rsValid[state] && g_rsLast[state] == value) ++g_cur.redundantRenderStates;
            g_rsValid[state] = true;
            g_rsLast[state] = value;
        }
    }

    void RecordTexture(std::uint32_t stage, const void *texture) noexcept
    {
        ++g_cur.textureBinds;
        if (stage < kMaxStages)
        {
            if (g_texValid[stage] && g_texLast[stage] == texture) ++g_cur.redundantTextureBinds;
            g_texValid[stage] = true;
            g_texLast[stage] = texture;
        }
    }

    void RecordShader(bool pixelShader, const void *shader) noexcept
    {
        ++g_cur.shaderSwitches;
        if (pixelShader)
        {
            if (g_psValid && g_psLast == shader) ++g_cur.redundantShaderSwitches;
            g_psValid = true;
            g_psLast = shader;
        } else
        {
            if (g_vsValid && g_vsLast == shader) ++g_cur.redundantShaderSwitches;
            g_vsValid = true;
            g_vsLast = shader;
        }
    }

    void FinishFrame(double gpuMs) noexcept
    {
        g_cur.gpuMs = gpuMs;
        {
            std::lock_guard lock(g_mutex);
            g_lastFrame = g_cur;
            g_history[static_cast<std::size_t>(g_totalFrames % kHistoryFrames)] = g_cur;
            ++g_totalFrames;
        }
        ResetPerFrameTrackers();
    }

    bool Install(IDirect3DDevice9 *dev)
    {
#if MIRAGE_GAME
        if (g_installed.load(std::memory_order_acquire)) return true;
        if (!dev) return false;
        void **vt = *reinterpret_cast<void ***>(dev);
        if (!vt) return false;

        constexpr int kSetRenderState = 57, kSetTexture = 65, kDrawPrimitive = 81,
                      kDrawIndexedPrimitive = 82, kSetVertexShader = 92, kSetPixelShader = 107;

        const bool ok =
            hooking::Install(vt[kDrawPrimitive], reinterpret_cast<void *>(&HookDrawPrimitive),
                             reinterpret_cast<void **>(&oDrawPrimitive), "D3D9 DrawPrimitive") &&
            hooking::Install(vt[kDrawIndexedPrimitive], reinterpret_cast<void *>(&HookDrawIndexedPrimitive),
                             reinterpret_cast<void **>(&oDrawIndexedPrimitive), "D3D9 DrawIndexedPrimitive") &&
            hooking::Install(vt[kSetRenderState], reinterpret_cast<void *>(&HookSetRenderState),
                             reinterpret_cast<void **>(&oSetRenderState), "D3D9 SetRenderState") &&
            hooking::Install(vt[kSetTexture], reinterpret_cast<void *>(&HookSetTexture),
                             reinterpret_cast<void **>(&oSetTexture), "D3D9 SetTexture") &&
            hooking::Install(vt[kSetVertexShader], reinterpret_cast<void *>(&HookSetVertexShader),
                             reinterpret_cast<void **>(&oSetVertexShader), "D3D9 SetVertexShader") &&
            hooking::Install(vt[kSetPixelShader], reinterpret_cast<void *>(&HookSetPixelShader),
                             reinterpret_cast<void **>(&oSetPixelShader), "D3D9 SetPixelShader");
        if (!ok)
        {
            spdlog::warn("D3D9 stats: failed to hook one or more IDirect3DDevice9 draw/state methods");
            return false;
        }
        g_installed.store(true, std::memory_order_release);
        spdlog::info("D3D9 stats: draw/state hooks installed");
        return true;
#else
        (void) dev;
        return false;
#endif
    }

    bool Installed() { return g_installed.load(std::memory_order_acquire); }
    void SetActive(bool on) { g_active.store(on, std::memory_order_release); }
    bool Active() { return g_active.load(std::memory_order_relaxed); }

    void OnEndScene(IDirect3DDevice9 *dev)
    {
        if (!g_active.load(std::memory_order_relaxed)) return;
#if MIRAGE_GAME
        if (!g_installed.load(std::memory_order_acquire) &&
            !g_installAttempted.exchange(true, std::memory_order_acq_rel))
        {
            Install(dev);
        }
        const double gpuMs = PollAndAdvanceGpuTimer(dev);
        FinishFrame(gpuMs);
#else
        (void) dev;
#endif
    }

    void OnLostDevice()
    {
#if MIRAGE_GAME
        ReleaseQueries();
#endif
        ResetPerFrameTrackers();
    }

    void Reset()
    {
        std::lock_guard lock(g_mutex);
        g_totalFrames = 0;
        g_lastFrame = FrameMetrics{};
        ResetPerFrameTrackers();
    }

    Snapshot ReadSnapshot()
    {
        Snapshot s;
        s.installed = g_installed.load(std::memory_order_acquire);
        s.active = g_active.load(std::memory_order_relaxed);

        std::vector<double> gpus;
        std::uint64_t sumDraws = 0, maxDraws = 0, sumPrims = 0;
        std::uint64_t sumRS = 0, sumRedRS = 0, sumTex = 0, sumRedTex = 0, sumSh = 0, sumRedSh = 0;
        std::size_t n = 0;
        {
            std::lock_guard lock(g_mutex);
            s.frames = g_totalFrames;
            s.last = g_lastFrame;
            n = static_cast<std::size_t>(std::min<std::uint64_t>(g_totalFrames, kHistoryFrames));
            gpus.reserve(n);
            for (std::size_t i = 0; i < n; ++i)
            {
                const FrameMetrics &f = g_history[i];
                sumDraws += f.drawCalls;
                if (f.drawCalls > maxDraws) maxDraws = f.drawCalls;
                sumPrims += f.primitives;
                sumRS += f.renderStateCalls;
                sumRedRS += f.redundantRenderStates;
                sumTex += f.textureBinds;
                sumRedTex += f.redundantTextureBinds;
                sumSh += f.shaderSwitches;
                sumRedSh += f.redundantShaderSwitches;
                if (f.gpuMs > 0.0) gpus.push_back(f.gpuMs);
            }
        }
        if (n > 0)
        {
            s.avgDrawCalls = static_cast<double>(sumDraws) / static_cast<double>(n);
            s.maxDrawCalls = static_cast<double>(maxDraws);
            s.avgPrimitives = static_cast<double>(sumPrims) / static_cast<double>(n);
            if (sumRS > 0) s.redundantRenderStatePct = 100.0 * static_cast<double>(sumRedRS) / static_cast<double>(sumRS);
            if (sumTex > 0) s.redundantTexturePct = 100.0 * static_cast<double>(sumRedTex) / static_cast<double>(sumTex);
            if (sumSh > 0) s.redundantShaderPct = 100.0 * static_cast<double>(sumRedSh) / static_cast<double>(sumSh);
        }
        if (!gpus.empty())
        {
            double sum = 0.0;
            for (double v: gpus) sum += v;
            std::sort(gpus.begin(), gpus.end());
            s.avgGpuMs = sum / static_cast<double>(gpus.size());
            s.p95GpuMs = Percentile(gpus, 95.0);
            s.maxGpuMs = gpus.back();
        }
        return s;
    }

    std::string ReportText()
    {
        const Snapshot s = ReadSnapshot();
        char buf[320];
        std::snprintf(buf, sizeof buf,
                      "D3D9 (%s, %llu frames): draws avg=%.0f max=%.0f | prims avg=%.0f | "
                      "GPU avg=%.2fms p95=%.2fms max=%.2fms | redundant: RS=%.1f%% Tex=%.1f%% Shader=%.1f%%",
                      s.active ? "active" : "idle", static_cast<unsigned long long>(s.frames), s.avgDrawCalls,
                      s.maxDrawCalls, s.avgPrimitives, s.avgGpuMs, s.p95GpuMs, s.maxGpuMs, s.redundantRenderStatePct,
                      s.redundantTexturePct, s.redundantShaderPct);
        return buf;
    }
} // namespace render::d3d9_stats
