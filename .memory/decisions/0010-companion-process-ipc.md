# 0010 Heavy data and logic run in a 64-bit companion process, linked by a named pipe and a shared ring

- Date 2026-11-26
- Status Accepted

The game DLL is 32-bit and shares MirrorsEdge.exe's 4 GB address space. Large caches, saved data and background work
should not live there. Telemetry (positions, velocities, timers) is high-frequency and small, and must not wait on a
round trip.

Decisions:
- A separate project, `companion/`, builds `MirageCompanion.exe` as x64. It is not part of the x86 build; `uv run mirage`
  does not build it yet.
- The wire layout is one header, `loader/include/mirage/companion_protocol.h`. Fixed-width types only, no pointers and no
  `size_t`. Static asserts pin the sizes. The header is append-only once shipped; a layout change bumps `kVersion`.
- Requests and replies go over `\\.\pipe\MirrorsEdgeModIPC` in message mode. Each message is a 32-byte header and at most
  64 KiB of payload.
- Telemetry goes through `Local\MirrorsEdgeModTelemetry`: a header and a ring of 1024 samples, 64 bytes each, about 64 KiB.
  The loader writes, the companion reads. A torn read is possible when the writer laps a reader; the frame number tells
  which sample it got.
- The loader's link (`loader/src/companion/`) runs one worker thread. It owns the pipe, launches the companion at most
  every 5 s when no pipe answers, and times out an exchange after 2 s. The game thread only enqueues requests and writes the
  ring. Replies run on the worker thread and must not touch engine objects.
- The companion is in a kill-on-close job object: it ends with the game, even if the game crashes.
- Store keys are `[A-Za-z0-9_-]`, 1 to 63 characters, checked on both sides. Blobs are written to a temporary file and
  renamed over the old one.

Rejected alternatives:
- Shared memory for bulk data: a fixed mapping must be sized up front and read by the 32-bit side. The requirement is that
  big buffers stay out of the 32-bit process, so the companion holds them and the pipe carries only what is asked for.
- Pipe for telemetry: a round trip per sample costs more than the sample. Telemetry is one-way into a ring.
- Launching the companion from the installer: the game must run the same without it, so the loader starts it only if it is
  next to `Mirage.dll`.

Not done, on purpose:
- No gameplay code publishes telemetry yet. The API is there; the producer is the next step.
- The companion is not built by `uv run mirage`. Wiring it in needs an x64 toolchain step in the CLI.
- No spawn-database or replay operations: the store and `Echo` are the generic scaffold.

Consequences:
- Security: the pipe is created with the default security descriptor, not a reviewed DACL. Who can connect is not yet
  verified on this machine; a DACL limited to the current user is the follow-up. The companion validates every key and
  frame either way.

[Protocol](../../loader/include/mirage/companion_protocol.h) · [Client](../../loader/src/companion/companion.cpp) ·
[Companion](../../companion/src/main.cpp) · [Tests](../../tests/test_companion_protocol.cpp)
