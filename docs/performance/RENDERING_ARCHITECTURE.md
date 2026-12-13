# MIRAGE Rendering Architecture & Vulkan Feasibility Assessment (P4)

Grounded in `MirrorsEdge.exe` (UE3 build 3716, D3D9) verified via Ghidra 12.1.4 and MIRAGE's `loader/src/hooks.cpp` + `loader/src/render/*`.

## 1. Confirmed `MirrorsEdge.exe` D3D9 RHI Structure (Ghidra)

| Symbol / Offset | Value | Confidence | Evidence |
| --- | --- | --- | --- |
| `FD3D9DynamicRHI::FD3D9DynamicRHI` | `0x018b0ff0` | **Confirmed** | Decompiled in Ghidra; sets vtable `0x01dbec20`, secondary vtable `0x01dbebe0` at `+0x40` |
| `FD3D9DynamicRHI::Direct3DDevice` | `this + 0x10` (`param_1[4]`) | **Confirmed** | `BeginDrawingViewport` (`0x018b9b30`) calls `BeginScene` (`+0xA4`, vtable[41]) and `SetSamplerState` (`+0x114`, vtable[69]) on `param_1[4]` |
| `FD3D9DynamicRHI::BeginDrawingViewport` | `0x018b9b30` | **Confirmed** | Decompiled in Ghidra: calls `BeginScene()`, resets `D3DSAMP_MAXANISOTROPY` across all 16 sampler stages, applies NVIDIA (`0x10DE`) vendor workaround |
| `FD3D9DynamicRHI::UpdateD3DDeviceFromViewports` | `0x018aef20` | **Strong** | REIA `source-strings` (0.90) |
| `D3D9CompileShader` | `0x018b3120` | **Strong** | REIA `source-strings` (0.90) |

## 2. MIRAGE Render Pipeline (`loader/src/hooks.cpp` & `loader/src/render/*`)

MIRAGE hooks the `IDirect3DDevice9` vtable directly (`EndScene` [42], `Reset` [16], `StretchRect` [34], `SetVertexShaderConstantF` [94]):
1. **`StretchRect`** → `debugrender::OnStretchRect` draws in-scene geometry while UE3's depth buffer is still bound.
2. **`EndScene`** (on backbuffer) → `postfx::Render(dev)` → `debugrender::Render(dev)` (overlay fallback) → `hooks::SetFrameCapture` (headless TAS FFmpeg capture) → `DrawMenu()` (ImGui) → `PROF_FRAME()`.
3. **`Reset`** → `g_onBeforeReset` callbacks → `debugrender::OnLostDevice()` / `postfx::OnLostDevice()` / `ImGui_ImplDX9_InvalidateDeviceObjects()` → `oReset` → recreate objects.
4. **New P4 Telemetry (`render/d3d9_stats.{h,cpp}`)**: opt-in read-only hooks on `DrawPrimitive` [81], `DrawIndexedPrimitive` [82], `SetRenderState` [57], `SetTexture` [65], `SetVertexShader` [92], `SetPixelShader` [107] + 3-frame buffered `D3DQUERYTYPE_TIMESTAMP` GPU timing ring to measure draw calls, primitive counts, GPU frame time, and **redundant D3D9 state-change rates**.

## 3. Incremental DX9 Optimizations (Before Any Backend Replacement)

1. **Measure first with `d3d9_stats`**: capture real draw-call counts, GPU ms vs CPU render-thread ms, and redundant `SetRenderState` / `SetTexture` / `Set*Shader` percentages in heavy levels (`convoy_p`, `escape_p`, `boat_p`).
2. **Redundant state-change filtering (conditional on measured >15% redundancy)**: UE3 build 3716 issues many redundant `SetRenderState` / `SetSamplerState` calls per frame; a validated render-thread state cache (invalidated on `Reset` and `StateBlock::Apply`) is low-risk and reversible.
3. **Shader/constant batching in MIRAGE's own `debug_renderer` and `postfx`**: keep ImGui and overlay draw calls minimal so MIRAGE adds <0.3 ms on the render thread.

## 4. Vulkan Backend Feasibility Assessment

**Conclusion: Do NOT rewrite UE3's RHI (`FD3D9DynamicRHI`) to Vulkan unless comparative benchmarks prove DX9 + DXVK cannot meet performance goals.**

- **Why a native UE3-RHI Vulkan backend is high-risk**: `FD3D9DynamicRHI` is tightly coupled to UE3 3716's compiled SM3.0 DXBC bytecode (`D3D9CompileShader`, `FShaderCache`, fixed D3D9 state blocks, `D3DFMT_*` render targets, PhysX/Bink/Scaleform direct D3D9 interop, and 100+ virtual `FDynamicRHI` entry points). Re-implementing it in-process would require translating every cooked SM3.0 shader, emulating D3D9 half-pixel offsets & fixed-function/vertex-declaration semantics, and maintaining parity with `MirrorsEdge.exe`'s stripped `FDynamicRHI` ABI.
- **Pragmatic Vulkan path**: **DXVK (`d3d9.dll` → Vulkan)** already implements full D3D9→Vulkan translation (including SM3.0 DXBC→SPIR-V, descriptor caching, and multi-threaded command submission) with zero UE3 RHI rewrite and full MIRAGE compatibility (MIRAGE hooks `IDirect3DDevice9` vtables dynamically).
- **Decision rule**: Benchmark native D3D9 vs D3D9 + state-cache vs DXVK using P1 (`core/profiler`) + P4 (`d3d9_stats`) on identical TAS demos (`tas-demos/`) before considering any custom Vulkan RHI work.
