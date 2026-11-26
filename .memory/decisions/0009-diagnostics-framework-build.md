# 0009 One Tracy path, MIRAGE_PROFILING as the diagnostics switch, hwinfo for hardware details

- Date 2026-11-26
- Status Accepted

The diagnostics framework ([spec](../../docs/diagnostics/README.md)) needs one way to build its optional parts. Before this, Tracy had two setups: a live block in `cmake/Libraries.cmake` (`MIRAGE_TRACY`, `v0.14.1`) and an unused `cmake/dependencies/Diagnostics.cmake` (`MIRAGE_WITH_TRACY`, `v0.15.0`) that nothing included. `MIRAGE_PROFILING` gated fetching `imgui_flame_graph`, but the DLL linked it unconditionally.

Decisions:
- Tracy lives only in `Diagnostics.cmake`, still behind `MIRAGE_TRACY`, pinned by `TRACY_VERSION` in `Versions.cmake`. `MIRAGE_WITH_TRACY` is gone.
- `MIRAGE_PROFILING` is the master switch for the framework's dependencies and windows. It is passed to the code as `MIRAGE_PROFILING=0/1`. `imgui_flame_graph` and hwinfo link only when it is on. Building with `mirage configure -D MIRAGE_PROFILING=OFF` works.
- hwinfo (lfreist/hwinfo, pinned by commit `HWINFO_GIT_COMMIT`: the repository has no release tags) supplies the hardware details `hw::` doesn't read: RAM modules, disks, mainboard, battery, and GPU through DXGI. It builds static. `HWINFO_GPU_BACKENDS` is off, so it never loads NVML, CUDA, Level Zero or OpenCL into the game. Its own tests and examples are off, because its tests fetch a second googletest, which clashes with ours in `_deps/googletest-build`. Its generated headers go to `_hwinfo/`. Its WMI queries take tens of milliseconds and initialise COM on the calling thread, so it is queried on a worker, never on the game or render thread.

Rejected alternatives:
- Keeping Tracy `v0.15.0`: the client must match the profiler viewer the developer has installed, and `v0.14.1` is the one in use.
- Extending `hw::` instead of adding hwinfo: the user asked for hwinfo. `hw::` stays the fast path for CPU features, memory and OS, which the clock and the menu read at startup.

[Diagnostics.cmake](../../cmake/dependencies/Diagnostics.cmake) · [Versions](../../cmake/Versions.cmake) · [hw::](../../loader/src/core/hardware.h)
