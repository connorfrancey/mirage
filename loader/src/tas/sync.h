#pragma once
// Deterministic state fingerprinting and desynchronization diagnostics for Mirage TAS 2.0.
// Pure C++ (no Windows/UE3 dependencies) so it compiles in both Mirage.dll and offline unit tests.

#include "tas/replay.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace tas
{
    enum class DesyncCategory : std::uint8_t
    {
        None = 0,
        Presence = 1,
        MovementState = 2,
        PhysicsMode = 3,
        Position = 4,
        Velocity = 5,
        Rotation = 6,
        MoveTimer = 7,
        RngState = 8,
        Flags = 9,
    };

    const char *DesyncCategoryName(DesyncCategory category);

    struct DesyncReport
    {
        std::uint32_t frame = 0;
        DesyncCategory category = DesyncCategory::None;
        float positionDelta = 0.f;
        float velocityDelta = 0.f;
        std::string expectedText;
        std::string actualText;
        std::string summary;
        std::string explanation;
        SyncFingerprint expected{};
        SyncFingerprint actual{};

        bool HasDesync() const { return category != DesyncCategory::None; }
    };

    // Deterministic FNV-1a hash over stable gameplay fields (excludes transient pointers/addresses).
    std::uint32_t ComputeFingerprintHash(const SyncFingerprint &fp);

    // Compares two fingerprints and produces a structured diagnostic report.
    DesyncReport CompareFingerprints(const SyncFingerprint &expected, const SyncFingerprint &actual);

    // Tracks per-playback verification state with zero per-frame heap allocations on the hot path.
    class SyncTracker
    {
    public:
        static constexpr std::size_t kMaxRecentMismatches = 32;

        void Reset();

        // Checks `actual` against `expected`. Returns true if identical, false on mismatch.
        bool Check(const SyncFingerprint &expected, const SyncFingerprint &actual);

        std::size_t CheckedCount() const { return checked_; }
        std::size_t MismatchCount() const { return mismatches_; }
        bool HasDesync() const { return hasFirst_; }
        const std::optional<DesyncReport> &FirstDesync() const { return first_; }
        std::vector<DesyncReport> RecentMismatches() const;

    private:
        std::size_t checked_ = 0;
        std::size_t mismatches_ = 0;
        bool hasFirst_ = false;
        std::optional<DesyncReport> first_;
        std::array<DesyncReport, kMaxRecentMismatches> ring_{};
        std::size_t ringWrite_ = 0;
        std::size_t ringCount_ = 0;
    };
} // namespace tas
