#pragma once
// Speedrun practice tools: repeatable section loops, ghost trajectory sampling, and split/run comparisons.
// Pure C++ (no Windows/UE3 dependencies) so it compiles in both Mirage.dll and offline unit tests.

#include "tas/replay.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace tas
{
    struct PracticeSection
    {
        bool enabled = false;
        std::uint32_t startFrame = 0;
        std::uint32_t endFrame = 0;
        bool restartOnDeath = true;
        std::uint32_t attempts = 0;
        std::uint32_t completions = 0;
        std::uint32_t bestFrames = 0; // 0 = none yet
    };

    struct GhostSample
    {
        bool valid = false;
        std::uint32_t frame = 0;
        float x = 0.f, y = 0.f, z = 0.f;
        float vx = 0.f, vy = 0.f, vz = 0.f;
        float horizontalSpeed = 0.f;
        std::uint8_t movementState = 0;
        float distanceToPlayer = 0.f;
        float speedDelta = 0.f; // playerHorizontalSpeed - ghostHorizontalSpeed
    };

    struct SplitDelta
    {
        std::string name;
        std::uint32_t currentFrame = 0;
        std::uint32_t referenceFrame = 0;
        std::int64_t frameDelta = 0; // current - reference (negative = ahead/faster)
        double currentTime = 0.0;
        double referenceTime = 0.0;
        double timeDelta = 0.0; // negative = ahead/faster
    };

    struct RunComparison
    {
        std::int64_t frameDiff = 0;
        double durationDiff = 0.0;
        std::int64_t firstInputDiff = -1;
        std::int64_t firstSyncDiff = -1;
        float maxPositionDelta = 0.f;
        std::int64_t maxPositionFrame = -1;
        std::vector<SplitDelta> splits;
    };

    // Samples a reference replay's recorded player state at `frame + frameOffset` (clamped to valid sync range).
    GhostSample SampleGhost(const Replay &reference, std::uint32_t frame, std::int32_t frameOffset = 0,
                            const Sync *livePlayer = nullptr);

    // Extracts a 3D trail of ghost positions around `centerFrame` (for 3D debug rendering).
    struct GhostPoint
    {
        std::uint32_t frame = 0;
        float x = 0.f, y = 0.f, z = 0.f;
        float horizontalSpeed = 0.f;
        std::uint8_t movementState = 0;
    };
    std::vector<GhostPoint> ExtractGhostTrail(const Replay &reference, std::uint32_t firstFrame,
                                              std::uint32_t lastFrame, std::uint32_t stride = 2);

    // Compares splits by matching split name (or index if names match).
    std::vector<SplitDelta> CompareSplits(const Replay &current, const Replay &reference);

    // Full run comparison between `current` and `reference`.
    RunComparison CompareRuns(const Replay &current, const Replay &reference);
} // namespace tas
