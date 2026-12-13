#pragma once
// Adaptive Snapshot Index & Memory Budget Manager for Mirage TAS 2.0.
// Supports Tier 1 (lightweight player/checkpoint state, always available) and Tier 2 (full memory page-diff)
// keyframes with zstd compression, strict 32-bit memory budgeting, and distance-aware thinning.
// Pure C++ (no Windows/UE3 dependencies) so it compiles in both Mirage.dll and offline unit tests.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace tas
{
    enum class SnapshotTier : std::uint8_t
    {
        PlayerState = 1, // Tier 1: player_state + virtual clock + seed (always available, tiny)
        FullMemory = 2,  // Tier 2: dirty-page engine memory snapshot (opt-in when write-watch available)
    };

    struct SnapshotEntry
    {
        std::uint32_t frame = 0;
        double simTime = 0.0;
        std::uint32_t seed = 0;
        SnapshotTier tier = SnapshotTier::PlayerState;
        std::uint32_t uncompressedBytes = 0;
        std::vector<std::uint8_t> compressed; // zstd-compressed payload
        bool pinned = false;                  // Practice checkpoints are pinned and never auto-evicted
    };

    struct SnapshotStats
    {
        std::size_t count = 0;
        std::uint64_t storedBytes = 0;
        std::uint64_t uncompressedBytes = 0;
        std::uint64_t budgetBytes = 0;
        std::size_t evictions = 0;
        double lastCaptureMs = 0.0;
        double lastRestoreMs = 0.0;
    };

    // Zstd compression helpers (returns empty vector on failure).
    std::vector<std::uint8_t> CompressSnapshotPayload(const void *data, std::size_t size, int level = 1);
    bool DecompressSnapshotPayload(const std::vector<std::uint8_t> &compressed, std::size_t expectedSize,
                                   std::string &out);

    class SnapshotIndex
    {
    public:
        explicit SnapshotIndex(std::uint64_t budgetBytes = 64ull * 1024ull * 1024ull);

        void Clear();
        void SetBudgetBytes(std::uint64_t budgetBytes);
        void SetBaseInterval(std::uint32_t frames);

        // Adaptive keyframe scheduler: returns true when a new keyframe should be captured at `frame`.
        bool ShouldCapture(std::uint32_t frame, double lastCaptureMs = 0.0) const;

        // Stores (or replaces) a keyframe at `frame`, compressing `rawPayload` with zstd and enforcing budget.
        bool Store(std::uint32_t frame, double simTime, std::uint32_t seed, SnapshotTier tier,
                   const std::string &rawPayload, bool pinned = false, double captureMs = 0.0);

        // Restores and decompresses the exact keyframe at `frame`.
        bool Load(std::uint32_t frame, std::string &rawPayloadOut, SnapshotEntry *metaOut = nullptr,
                  double *restoreMsOut = nullptr);

        // Finds the newest keyframe with entry.frame <= `frame`.
        std::optional<std::uint32_t> NearestAtOrBefore(std::uint32_t frame) const;
        bool Has(std::uint32_t frame) const;

        // Drops all keyframes strictly after `frame` (e.g. after TakeOver or input edit).
        void DropAfter(std::uint32_t frame);

        // Enforces budgetBytes by evicting the least-valuable unpinned keyframes far from `focusFrame`.
        std::size_t EvictToBudget(std::uint32_t focusFrame);

        void RecordRestoreMs(double ms) { lastRestoreMs_ = ms; }
        SnapshotStats Stats() const;
        std::vector<std::uint32_t> KeyframeFrames() const;

    private:
        std::uint64_t budgetBytes_ = 64ull * 1024ull * 1024ull;
        std::uint32_t baseInterval_ = 60;
        std::uint64_t storedBytes_ = 0;
        std::uint64_t uncompressedBytes_ = 0;
        std::size_t evictions_ = 0;
        double lastCaptureMs_ = 0.0;
        double lastRestoreMs_ = 0.0;
        std::vector<SnapshotEntry> entries_; // Sorted ascending by frame
    };
} // namespace tas
