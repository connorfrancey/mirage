#pragma once

// The link to the 64-bit companion process (companion/): heavy data and logic run there, outside the game's 32-bit
// address space. Telemetry goes through the shared ring (PublishTelemetry); requests and replies go over the named pipe
// (Request). Nothing here blocks the game or render thread, and the game runs the same without a companion.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>

#include "mirage/companion_protocol.h"

namespace mirage::companion
{
    // Creates the telemetry mapping and starts the link's worker. The worker connects to the pipe, and starts
    // kCompanionExe from `dir` when nothing answers (at most every few seconds). Returns false when the mapping cannot be
    // created: the link stays off.
    bool Start(const std::filesystem::path& dir);

    // Stops the worker, answers queued requests as unreachable, and ends a companion this process started (job object).
    void Stop();

    bool Connected(); // The pipe is open to a companion right now

    // Copies one sample into the shared ring. Safe on any thread; a no-op while the link is off.
    void PublishTelemetry(const TelemetrySample& sample);

    // Reply to a request: `status` is a kStatus* code, the payload is empty unless the status is kStatusOk.
    // Runs on the link's worker thread, never on the game or render thread: it must not touch engine objects.
    using Reply = std::function<void(std::uint32_t status, std::span<const std::byte> payload)>;

    // Queues a request without waiting for it. False when the link is off, the payload is too big, or the queue is full.
    bool Request(Op op, std::span<const std::byte> payload, Reply reply);
}
