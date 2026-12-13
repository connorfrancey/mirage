#pragma once
// Mirage TAS 2.0 runtime session facade (driven by MirageApi::tas_* in mod_tas.cpp and internal callers).
// All public functions are thread-safe: commands execute on the game thread at simulation frame boundaries.

#include "tas/branch.h"
#include "tas/frame_controller.h"
#include "tas/replay.h"
#include "tas/sync.h"
#include "tas/telemetry.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace tas
{
    enum class AtEnd
    {
        Stop = 0,
        Pause = 1,
        Record = 2,
        Loop = 3,
    };

    enum class OnDeath
    {
        Nothing = 0,
        Restart = 1,
        Rewind = 2,
    };

    enum class OnDesync
    {
        Pause = 0,
        Correct = 1,
        Continue = 2,
        Stop = 3,
    };

    struct Options
    {
        float recordHz = 60.f;            // Fixed step for new recordings; 0 = variable/real time
        float realtimeCap = 62.f;         // Real-time recording cap (0 = uncapped)
        float speed = 1.f;                // Playback/fixed-step pacing (1 = 1x, 0 = max)
        OnDesync onDesync = OnDesync::Pause;
        float correctMax = 64.f;          // Max distance (UU) OnDesync::Correct will snap
        bool matchRecording = true;       // Match streaming/sensitivity/bindings on playback
        std::string gameplayMods;         // Active gameplay mods recorded in metadata
        bool blockStreaming = true;       // Deterministic sublevel streaming
        bool seekWithoutRendering = false;
        AtEnd atEnd = AtEnd::Pause;
        OnDeath onDeath = OnDeath::Rewind;
        float rewindSeconds = 2.f;
        int keyPause = 0, keyAdvance = 0, keyTakeOver = 0, keyStop = 0, keyRewind = 0, keyRestart = 0;
        int keyRecord = 0, keyPlay = 0;
        int keyBookmark = 0;
        int keyFrameBack = 0, keyPrevBookmark = 0, keyNextBookmark = 0;
        bool autoSplits = true;
        bool snapshots = true;
        int keyframeInterval = 60;
        int snapshotBudgetMB = 256;
        StartKind recordStart = StartKind::Now;
        std::string recordCommand;
        std::string recordMap;
        std::string recordCheckpoint;
    };

    struct Status
    {
        bool available = false;
        Mode mode = Mode::Idle;
        bool armed = false;
        bool paused = false;
        bool seeking = false;
        std::size_t frame = 0;
        std::size_t frames = 0;
        double time = 0.0;
        long long desyncFrame = -1;
        std::string desyncInfo;
        std::size_t corrections = 0;
        std::size_t syncChecked = 0;
        bool verified = false;
        std::string message;
        // Snapshot stats (populated by Snapshot Manager in Step 5)
        bool snapshots = false;
        std::string snapshotsOff;
        std::size_t keyframes = 0;
        std::uint64_t snapshotBytes = 0;
        double captureMs = 0.0, restoreMs = 0.0, snapshotBeginMs = 0.0;
        std::size_t snapped = 0;
        std::size_t snappedPages = 0;
        Sync player;
    };

    struct Issue
    {
        enum class Level
        {
            Info,
            Warning,
            Problem
        } level = Level::Info;
        std::string text;
        bool fixed = false;
    };

    bool Init();
    void Shutdown();
    bool Available();
    int SessionMode(); // 0: idle, 1: recording, 2: playing (for MirageApi::tas_session)

    void SetOptions(const Options &options);
    Status GetStatus();
    std::vector<Issue> Preflight();
    void ResetSync();
    std::optional<DesyncReport> GetFirstDesync();
    std::optional<TelemetrySample> LatestTelemetry();
    std::vector<TelemetrySample> CopyRecentTelemetry(std::size_t maxCount = 600);
    TelemetrySummary GetTelemetrySummary();

    // ---- Session commands ----
    void Record(StartKind start, const std::string &command, const std::string &map, const std::string &checkpoint);
    void Play();
    void Restart();
    void Stop();
    void TogglePause();
    void Advance(int frames = 1);
    void TakeOver();
    void Goto(std::size_t frame);
    void FrameBack(int frames = 1);
    void GotoBookmark(int step);
    void Rewind();
    void KeyCameraFromView(std::uint32_t frame);

    // ---- Replay & files ----
    void WithReplay(const std::function<void(Replay &)> &fn);
    std::uint64_t ReplayRevision();
    std::string ReplayBytes();
    bool SetReplayBytes(const std::string &data, std::string *error);
    bool LoadFile(const std::filesystem::path &path, std::string *error);
    bool SaveFile(const std::filesystem::path &path, std::string *error);
    void Clear();
    std::filesystem::path Folder();
    std::filesystem::path AutosaveFolder();
    constexpr int kAutosaves = 10;
    bool Unsaved();
} // namespace tas
