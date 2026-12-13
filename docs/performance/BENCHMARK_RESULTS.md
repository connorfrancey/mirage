# MIRAGE Benchmark Results & Baselines

All measurements record build configuration, hardware, command, and variance. Unmeasured items are explicitly marked **Pending**.

## 1. Test Environment

- **CPU**: 24 logical cores @ 4400 MHz (L1D 48 KiB ×12, L1I 32 KiB ×12, L2 1024 KiB ×12, L3 98304 KiB ×2)
- **Target**: 32-bit x86 MSVC Release (`cmake-build-x86-release\mirage_bench.exe`)
- **Date**: 2026-11-28

## 2. Offline Microbenchmarks (`uv run mirage bench`)

Command: `uv run mirage bench -- --benchmark_filter=BM_ProfZone --benchmark_repetitions=5`

| Benchmark | Mean | Median | Stddev | CV | Notes |
| --- | --- | --- | --- | --- | --- |
| `BM_ProfZone_Disabled` | 1.32 ns | **1.31 ns** | 0.039 ns | 2.94% | Single relaxed atomic load + predicted branch; zero allocations |
| `BM_ProfZone_Enabled` | 14.9 ns | **14.8 ns** | 0.260 ns | 1.74% | TSC `clk::Now()` + thread-local ring write; ~0.3 µs for 20 zones/tick |

## 3. In-Game Performance Baselines (Pending Live Capture)

Capture protocol: launch `MirrorsEdge.exe` (Release `Mirage.dll`, `MIRAGE_TRACY=0`, FPS cap noted), load target map/checkpoint, enable **Debug → Performance Telemetry**, close menu during 30 s capture window, re-open and click **Export Report** (`Logs/perf_report.txt` + `Logs/perf_report.json`).

| Scenario (Map / Checkpoint) | Render p50 / p95 / p99 (ms) | GameTick p50 / p95 / p99 (ms) | GC Max Pause (ms) | GMalloc Calls/s & Avg ns | D3D9 Draws/Frame & GPU p95 (ms) | Redundant `SetRenderState` % |
| --- | --- | --- | --- | --- | --- | --- |
| `convoy_p` (Atrium) — Baseline | *Pending* | *Pending* | *Pending* | *Pending* | *Pending* | *Pending* |
| `escape_p` — Baseline | *Pending* | *Pending* | *Pending* | *Pending* | *Pending* | *Pending* |
| `boat_p` — Baseline | *Pending* | *Pending* | *Pending* | *Pending* | *Pending* | *Pending* |
