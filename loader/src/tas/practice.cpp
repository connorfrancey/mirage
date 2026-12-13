#include "tas/practice.h"

#include <algorithm>
#include <cmath>

namespace tas
{
    GhostSample SampleGhost(const Replay &reference, std::uint32_t frame, std::int32_t frameOffset,
                            const Sync *livePlayer)
    {
        GhostSample out;
        if (reference.sync.empty()) return out;

        const std::int64_t shifted = static_cast<std::int64_t>(frame) + static_cast<std::int64_t>(frameOffset);
        if (shifted < 0) return out;
        const std::size_t idx = std::min<std::size_t>(static_cast<std::size_t>(shifted), reference.sync.size() - 1);
        const Sync &gs = reference.sync[idx];
        if (!gs.present) return out;

        out.valid = true;
        out.frame = static_cast<std::uint32_t>(idx);
        out.x = gs.x;
        out.y = gs.y;
        out.z = gs.z;
        out.vx = gs.vx;
        out.vy = gs.vy;
        out.vz = gs.vz;
        out.horizontalSpeed = std::sqrt(gs.vx * gs.vx + gs.vy * gs.vy);
        out.movementState = gs.state;

        if (livePlayer && livePlayer->present)
        {
            const float dx = livePlayer->x - gs.x;
            const float dy = livePlayer->y - gs.y;
            const float dz = livePlayer->z - gs.z;
            out.distanceToPlayer = std::sqrt(dx * dx + dy * dy + dz * dz);
            const float liveHoriz = std::sqrt(livePlayer->vx * livePlayer->vx + livePlayer->vy * livePlayer->vy);
            out.speedDelta = liveHoriz - out.horizontalSpeed;
        }
        return out;
    }

    std::vector<GhostPoint> ExtractGhostTrail(const Replay &reference, std::uint32_t firstFrame,
                                              std::uint32_t lastFrame, std::uint32_t stride)
    {
        std::vector<GhostPoint> out;
        if (reference.sync.empty() || lastFrame < firstFrame) return out;
        stride = std::max<std::uint32_t>(1, stride);
        const std::size_t end = std::min<std::size_t>(lastFrame, reference.sync.size() - 1);
        for (std::size_t fi = firstFrame; fi <= end; fi += stride)
        {
            const Sync &s = reference.sync[fi];
            if (!s.present) continue;
            out.push_back({
                static_cast<std::uint32_t>(fi),
                s.x, s.y, s.z,
                std::sqrt(s.vx * s.vx + s.vy * s.vy),
                s.state
            });
        }
        return out;
    }

    std::vector<SplitDelta> CompareSplits(const Replay &current, const Replay &reference)
    {
        std::vector<SplitDelta> out;
        for (const Split &cur: current.splits)
        {
            auto it = std::find_if(reference.splits.begin(), reference.splits.end(),
                                   [&](const Split &ref) { return ref.name == cur.name; });
            if (it == reference.splits.end()) continue;
            SplitDelta d;
            d.name = cur.name;
            d.currentFrame = cur.frame;
            d.referenceFrame = it->frame;
            d.frameDelta = static_cast<std::int64_t>(cur.frame) - static_cast<std::int64_t>(it->frame);
            d.currentTime = cur.time > 0.0 ? cur.time : current.TimeAtFrame(cur.frame);
            d.referenceTime = it->time > 0.0 ? it->time : reference.TimeAtFrame(it->frame);
            d.timeDelta = d.currentTime - d.referenceTime;
            out.push_back(std::move(d));
        }
        return out;
    }

    RunComparison CompareRuns(const Replay &current, const Replay &reference)
    {
        RunComparison cmp;
        cmp.frameDiff = static_cast<std::int64_t>(current.FrameCount()) -
                        static_cast<std::int64_t>(reference.FrameCount());
        cmp.durationDiff = current.Duration() - reference.Duration();

        const std::size_t sharedFrames = std::min(current.FrameCount(), reference.FrameCount());
        for (std::size_t fi = 0; fi < sharedFrames; ++fi)
        {
            const Frame &fa = current.frames[fi];
            const Frame &fb = reference.frames[fi];
            bool same = (fa.count == fb.count) && (std::fabs(fa.dt - fb.dt) <= 1e-7f);
            for (std::uint32_t j = 0; same && j < fa.count; ++j)
            {
                const Event &ea = current.events[fa.first + j];
                const Event &eb = reference.events[fb.first + j];
                same = (current.Name(ea.name) == reference.Name(eb.name)) &&
                       (ea.kind == eb.kind) &&
                       (ea.gamepad == eb.gamepad) &&
                       (std::fabs(ea.value - eb.value) <= 1e-6f) &&
                       (std::fabs(ea.value2 - eb.value2) <= 1e-6f);
            }
            if (!same)
            {
                cmp.firstInputDiff = static_cast<std::int64_t>(fi);
                break;
            }
        }

        const std::size_t sharedSync = std::min(current.sync.size(), reference.sync.size());
        for (std::size_t fi = 0; fi < sharedSync; ++fi)
        {
            const Sync &sa = current.sync[fi];
            const Sync &sb = reference.sync[fi];
            if (sa != sb && cmp.firstSyncDiff < 0) cmp.firstSyncDiff = static_cast<std::int64_t>(fi);
            if (sa.present && sb.present)
            {
                const float dx = sa.x - sb.x;
                const float dy = sa.y - sb.y;
                const float dz = sa.z - sb.z;
                const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (dist > cmp.maxPositionDelta)
                {
                    cmp.maxPositionDelta = dist;
                    cmp.maxPositionFrame = static_cast<std::int64_t>(fi);
                }
            }
        }

        cmp.splits = CompareSplits(current, reference);
        return cmp;
    }
} // namespace tas
