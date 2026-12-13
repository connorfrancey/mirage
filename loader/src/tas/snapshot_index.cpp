#include "tas/snapshot_index.h"

#include <zstd.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace tas
{
    std::vector<std::uint8_t> CompressSnapshotPayload(const void *data, std::size_t size, int level)
    {
        if (!data || size == 0) return {};
        const std::size_t bound = ZSTD_compressBound(size);
        std::vector<std::uint8_t> out(bound);
        const std::size_t written = ZSTD_compress(out.data(), out.size(), data, size, level);
        if (ZSTD_isError(written)) return {};
        out.resize(written);
        return out;
    }

    bool DecompressSnapshotPayload(const std::vector<std::uint8_t> &compressed, std::size_t expectedSize,
                                   std::string &out)
    {
        if (compressed.empty() || expectedSize == 0) return false;
        out.resize(expectedSize);
        const std::size_t res = ZSTD_decompress(out.data(), expectedSize, compressed.data(), compressed.size());
        if (ZSTD_isError(res) || res != expectedSize)
        {
            out.clear();
            return false;
        }
        return true;
    }

    SnapshotIndex::SnapshotIndex(std::uint64_t budgetBytes)
        : budgetBytes_(std::max<std::uint64_t>(1024 * 1024, budgetBytes))
    {
    }

    void SnapshotIndex::Clear()
    {
        entries_.clear();
        storedBytes_ = 0;
        uncompressedBytes_ = 0;
        evictions_ = 0;
        lastCaptureMs_ = 0.0;
        lastRestoreMs_ = 0.0;
    }

    void SnapshotIndex::SetBudgetBytes(std::uint64_t budgetBytes)
    {
        budgetBytes_ = std::max<std::uint64_t>(1024 * 1024, budgetBytes);
        if (!entries_.empty()) EvictToBudget(entries_.back().frame);
    }

    void SnapshotIndex::SetBaseInterval(std::uint32_t frames)
    {
        baseInterval_ = std::max<std::uint32_t>(1, frames);
    }

    bool SnapshotIndex::ShouldCapture(std::uint32_t frame, double lastCaptureMs) const
    {
        if (entries_.empty()) return true;
        const std::uint32_t last = entries_.back().frame;
        if (frame <= last) return false;

        std::uint32_t interval = baseInterval_;
        // Widen interval gently under memory pressure or slow captures
        if (budgetBytes_ > 0 && storedBytes_ * 10 >= budgetBytes_ * 8) interval *= 2;
        if (lastCaptureMs > 4.0) interval *= 2;
        return (frame - last) >= interval;
    }

    bool SnapshotIndex::Store(std::uint32_t frame, double simTime, std::uint32_t seed, SnapshotTier tier,
                              const std::string &rawPayload, bool pinned, double captureMs)
    {
        if (rawPayload.empty()) return false;
        std::vector<std::uint8_t> comp = CompressSnapshotPayload(rawPayload.data(), rawPayload.size(), 1);
        if (comp.empty()) return false;

        SnapshotEntry entry;
        entry.frame = frame;
        entry.simTime = simTime;
        entry.seed = seed;
        entry.tier = tier;
        entry.uncompressedBytes = static_cast<std::uint32_t>(rawPayload.size());
        entry.compressed = std::move(comp);
        entry.pinned = pinned;

        auto it = std::lower_bound(entries_.begin(), entries_.end(), frame,
                                   [](const SnapshotEntry &e, std::uint32_t f) { return e.frame < f; });
        if (it != entries_.end() && it->frame == frame)
        {
            storedBytes_ -= it->compressed.size();
            uncompressedBytes_ -= it->uncompressedBytes;
            storedBytes_ += entry.compressed.size();
            uncompressedBytes_ += entry.uncompressedBytes;
            *it = std::move(entry);
        } else
        {
            storedBytes_ += entry.compressed.size();
            uncompressedBytes_ += entry.uncompressedBytes;
            entries_.insert(it, std::move(entry));
        }
        lastCaptureMs_ = captureMs;
        EvictToBudget(frame);
        return true;
    }

    bool SnapshotIndex::Load(std::uint32_t frame, std::string &rawPayloadOut, SnapshotEntry *metaOut,
                             double *restoreMsOut)
    {
        auto it = std::lower_bound(entries_.begin(), entries_.end(), frame,
                                   [](const SnapshotEntry &e, std::uint32_t f) { return e.frame < f; });
        if (it == entries_.end() || it->frame != frame) return false;
        if (!DecompressSnapshotPayload(it->compressed, it->uncompressedBytes, rawPayloadOut)) return false;
        if (metaOut)
        {
            metaOut->frame = it->frame;
            metaOut->simTime = it->simTime;
            metaOut->seed = it->seed;
            metaOut->tier = it->tier;
            metaOut->uncompressedBytes = it->uncompressedBytes;
            metaOut->pinned = it->pinned;
        }
        if (restoreMsOut) *restoreMsOut = lastRestoreMs_;
        return true;
    }

    std::optional<std::uint32_t> SnapshotIndex::NearestAtOrBefore(std::uint32_t frame) const
    {
        if (entries_.empty()) return std::nullopt;
        auto it = std::upper_bound(entries_.begin(), entries_.end(), frame,
                                   [](std::uint32_t f, const SnapshotEntry &e) { return f < e.frame; });
        if (it == entries_.begin()) return std::nullopt;
        return (it - 1)->frame;
    }

    bool SnapshotIndex::Has(std::uint32_t frame) const
    {
        auto it = std::lower_bound(entries_.begin(), entries_.end(), frame,
                                   [](const SnapshotEntry &e, std::uint32_t f) { return e.frame < f; });
        return it != entries_.end() && it->frame == frame;
    }

    void SnapshotIndex::DropAfter(std::uint32_t frame)
    {
        auto it = std::upper_bound(entries_.begin(), entries_.end(), frame,
                                   [](std::uint32_t f, const SnapshotEntry &e) { return f < e.frame; });
        for (auto cur = it; cur != entries_.end(); ++cur)
        {
            storedBytes_ -= cur->compressed.size();
            uncompressedBytes_ -= cur->uncompressedBytes;
        }
        entries_.erase(it, entries_.end());
    }

    std::size_t SnapshotIndex::EvictToBudget(std::uint32_t focusFrame)
    {
        std::size_t evicted = 0;
        while (storedBytes_ > budgetBytes_ && entries_.size() > 2)
        {
            // Never evict index 0 (session base), pinned checkpoints, or the newest entry at/before focusFrame.
            const auto protectedFrame = NearestAtOrBefore(focusFrame);
            std::size_t bestIdx = entries_.size();
            double bestEvictScore = -1.0;

            for (std::size_t i = 1; i + 1 < entries_.size(); ++i)
            {
                const SnapshotEntry &e = entries_[i];
                if (e.pinned) continue;
                if (protectedFrame && e.frame == *protectedFrame) continue;

                // Prefer evicting keyframes that are (a) far from focusFrame and (b) tightly clustered with neighbors.
                const double distFromFocus = std::fabs(static_cast<double>(focusFrame) - static_cast<double>(e.frame));
                const double neighborGap = static_cast<double>(entries_[i + 1].frame - entries_[i - 1].frame);
                const double score = (distFromFocus + 1.0) / std::max(1.0, neighborGap);
                if (score > bestEvictScore)
                {
                    bestEvictScore = score;
                    bestIdx = i;
                }
            }
            if (bestIdx >= entries_.size()) break;

            storedBytes_ -= entries_[bestIdx].compressed.size();
            uncompressedBytes_ -= entries_[bestIdx].uncompressedBytes;
            entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(bestIdx));
            ++evicted;
            ++evictions_;
        }
        return evicted;
    }

    SnapshotStats SnapshotIndex::Stats() const
    {
        SnapshotStats s;
        s.count = entries_.size();
        s.storedBytes = storedBytes_;
        s.uncompressedBytes = uncompressedBytes_;
        s.budgetBytes = budgetBytes_;
        s.evictions = evictions_;
        s.lastCaptureMs = lastCaptureMs_;
        s.lastRestoreMs = lastRestoreMs_;
        return s;
    }

    std::vector<std::uint32_t> SnapshotIndex::KeyframeFrames() const
    {
        std::vector<std::uint32_t> out;
        out.reserve(entries_.size());
        for (const SnapshotEntry &e: entries_) out.push_back(e.frame);
        return out;
    }
} // namespace tas
