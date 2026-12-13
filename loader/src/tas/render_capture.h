#pragma once
// Headless TAS demo renderer using D3D9 backbuffer capture piped directly to FFmpeg.
//
// Triggered at startup by a `tas-render.json` job file next to Mirage.dll (written by `mirage tas render ...`),
// deleted immediately on read so a crash never loops. Progress and final status are written to `tas-render-result.json`.
// Supports MTAS binary demos (.demo v1/v2) and Mirage JSON replays (.json) at arbitrary resolution, FPS, and UE3
// graphics settings.

#include <string>

namespace tas::render
{
    // Reads (and deletes) `tas-render.json` next to Mirage.dll. Call once after logging::Init().
    bool Requested();

    // Runs the requested headless render job to completion (blocking the menu thread until done or unload requested).
    void Run();

    // Stops any in-flight capture, closes the FFmpeg pipe, and releases D3D9 capture surfaces.
    void Shutdown();
} // namespace tas::render
