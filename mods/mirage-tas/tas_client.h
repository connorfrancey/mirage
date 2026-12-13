#pragma once
// Thin C++ client over MirageApi::tas_* for the first-party TAS Studio mod.

#include "mirage/mirage.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace tas_ui
{
    struct TasStatus
    {
        bool available = false;
        int mode = 0; // 0 idle, 1 recording, 2 playing
        bool armed = false;
        bool paused = false;
        bool seeking = false;
        std::uint64_t frame = 0;
        std::uint64_t frames = 0;
        double time = 0.0;
        std::int64_t desyncFrame = -1;
        std::string desyncInfo;
        std::uint64_t corrections = 0;
        std::uint64_t syncChecked = 0;
        bool verified = false;
        std::string message;
        bool snapshots = false;
        std::string snapshotsOff;
        std::uint64_t keyframes = 0;
        std::uint64_t snapshotBytes = 0;
        double captureMs = 0.0;
        double restoreMs = 0.0;
        float px = 0.f, py = 0.f, pz = 0.f;
        float vx = 0.f, vy = 0.f, vz = 0.f;
        int moveState = 0;
        bool playerPresent = false;
    };

    struct TasOptions
    {
        float recordHz = 60.f;
        float realtimeCap = 62.f;
        float speed = 1.f;
        int onDesync = 0; // 0 Pause, 1 Correct, 2 Continue, 3 Stop
        float correctMax = 64.f;
        bool matchRecording = true;
        bool blockStreaming = true;
        bool seekWithoutRendering = false;
        int atEnd = 1; // 0 Stop, 1 Pause, 2 Record, 3 Loop
        int onDeath = 2; // 0 Nothing, 1 Restart, 2 Rewind
        float rewindSeconds = 2.f;
        bool snapshots = true;
        int keyframeInterval = 60;
        int snapshotBudgetMB = 256;
    };

    struct PreflightIssue
    {
        int level = 0; // 0 Info, 1 Warning, 2 Problem
        std::string text;
        bool fixed = false;
    };

    bool Available();
    TasStatus GetStatus();
    void ApplyOptions(const TasOptions &opt);
    int32_t Command(int32_t cmd, int64_t arg = 0);
    void Record(int32_t startKind, const std::string &command, const std::string &map, const std::string &checkpoint);
    std::uint64_t ReplayRevision();
    std::string ReplayGet();
    bool ReplaySet(const std::string &bytes);
    bool FileOp(bool save, const std::string &path, std::string &errorOut);
    std::string Folder(bool autosaves);
    std::vector<PreflightIssue> Preflight();
} // namespace tas_ui
