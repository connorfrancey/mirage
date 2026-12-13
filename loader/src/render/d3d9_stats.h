#pragma once
// Opt-in D3D9 draw-call, redundant-state, and non-blocking GPU timestamp telemetry (P4).
//
// Strictly observational: never filters or alters D3D9 calls. Disabled fast path is a single relaxed atomic load.
// GPU timestamps use a 3-frame query ring so polling never stalls the pipeline; call OnLostDevice() before Reset.

#include <cstdint>
#include <string>

struct IDirect3DDevice9;

namespace render::d3d9_stats
{
    struct FrameMetrics
    {
        std::uint64_t drawCalls = 0;
        std::uint64_t primitives = 0;
        std::uint64_t renderStateCalls = 0;
        std::uint64_t redundantRenderStates = 0;
        std::uint64_t textureBinds = 0;
        std::uint64_t redundantTextureBinds = 0;
        std::uint64_t shaderSwitches = 0;
        std::uint64_t redundantShaderSwitches = 0;
        double gpuMs = 0.0;
    };

    struct Snapshot
    {
        bool installed = false;
        bool active = false;
        std::uint64_t frames = 0;
        FrameMetrics last;
        double avgDrawCalls = 0.0;
        double maxDrawCalls = 0.0;
        double avgPrimitives = 0.0;
        double avgGpuMs = 0.0;
        double p95GpuMs = 0.0;
        double maxGpuMs = 0.0;
        double redundantRenderStatePct = 0.0;
        double redundantTexturePct = 0.0;
        double redundantShaderPct = 0.0;
    };

    // Hooks IDirect3DDevice9 draw/state vtable slots from a live device. Safe to call once on render thread.
    bool Install(IDirect3DDevice9 *dev);
    bool Installed();

    void SetActive(bool on);
    bool Active();

    // Render-thread frame boundary and device-reset hooks.
    void OnEndScene(IDirect3DDevice9 *dev);
    void OnLostDevice();

    void Reset();
    Snapshot ReadSnapshot();
    std::string ReportText();

    // Direct recording helpers (used internally by hooks and by offline unit tests).
    void RecordDraw(std::uint32_t primitiveCount) noexcept;
    void RecordRenderState(std::uint32_t state, std::uint32_t value) noexcept;
    void RecordTexture(std::uint32_t stage, const void *texture) noexcept;
    void RecordShader(bool pixelShader, const void *shader) noexcept;
    void FinishFrame(double gpuMs) noexcept;
} // namespace render::d3d9_stats
