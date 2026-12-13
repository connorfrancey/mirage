#include "tas/sync.h"

#include <cmath>
#include <cstdio>
#include <cstring>

namespace tas
{
    namespace
    {
        constexpr std::uint32_t kFnv32Offset = 2166136261u;
        constexpr std::uint32_t kFnv32Prime = 16777619u;

        std::uint32_t Fnv32(const void *data, std::size_t size, std::uint32_t h = kFnv32Offset)
        {
            const auto *p = static_cast<const std::uint8_t *>(data);
            for (std::size_t i = 0; i < size; ++i) h = (h ^ p[i]) * kFnv32Prime;
            return h;
        }

        bool SameFloat(float a, float b)
        {
            std::uint32_t ba = 0, bb = 0;
            std::memcpy(&ba, &a, sizeof ba);
            std::memcpy(&bb, &b, sizeof bb);
            return ba == bb;
        }

        std::string FormatVec3(float x, float y, float z)
        {
            char buf[96];
            std::snprintf(buf, sizeof buf, "(%.3f, %.3f, %.3f)", static_cast<double>(x), static_cast<double>(y),
                          static_cast<double>(z));
            return buf;
        }
    } // namespace

    const char *DesyncCategoryName(DesyncCategory category)
    {
        switch (category)
        {
            case DesyncCategory::None: return "None";
            case DesyncCategory::Presence: return "Presence";
            case DesyncCategory::MovementState: return "MovementState";
            case DesyncCategory::PhysicsMode: return "PhysicsMode";
            case DesyncCategory::Position: return "Position";
            case DesyncCategory::Velocity: return "Velocity";
            case DesyncCategory::Rotation: return "Rotation";
            case DesyncCategory::MoveTimer: return "MoveTimer";
            case DesyncCategory::RngState: return "RngState";
            case DesyncCategory::Flags: return "Flags";
        }
        return "Unknown";
    }

    std::uint32_t ComputeFingerprintHash(const SyncFingerprint &fp)
    {
        std::uint32_t h = kFnv32Offset;
        h = Fnv32(&fp.present, sizeof fp.present, h);
        h = Fnv32(&fp.movementState, sizeof fp.movementState, h);
        h = Fnv32(&fp.physicsMode, sizeof fp.physicsMode, h);
        h = Fnv32(&fp.flags, sizeof fp.flags, h);
        h = Fnv32(&fp.x, sizeof fp.x, h);
        h = Fnv32(&fp.y, sizeof fp.y, h);
        h = Fnv32(&fp.z, sizeof fp.z, h);
        h = Fnv32(&fp.vx, sizeof fp.vx, h);
        h = Fnv32(&fp.vy, sizeof fp.vy, h);
        h = Fnv32(&fp.vz, sizeof fp.vz, h);
        h = Fnv32(&fp.yaw, sizeof fp.yaw, h);
        h = Fnv32(&fp.pitch, sizeof fp.pitch, h);
        h = Fnv32(&fp.roll, sizeof fp.roll, h);
        h = Fnv32(&fp.moveTimer, sizeof fp.moveTimer, h);
        h = Fnv32(&fp.rngState, sizeof fp.rngState, h);
        return h;
    }

    DesyncReport CompareFingerprints(const SyncFingerprint &expected, const SyncFingerprint &actual)
    {
        DesyncReport r;
        r.frame = actual.frame;
        r.expected = expected;
        r.actual = actual;

        const float dx = actual.x - expected.x;
        const float dy = actual.y - expected.y;
        const float dz = actual.z - expected.z;
        r.positionDelta = std::sqrt(dx * dx + dy * dy + dz * dz);

        const float dvx = actual.vx - expected.vx;
        const float dvy = actual.vy - expected.vy;
        const float dvz = actual.vz - expected.vz;
        r.velocityDelta = std::sqrt(dvx * dvx + dvy * dvy + dvz * dvz);

        if (actual.present != expected.present)
        {
            r.category = DesyncCategory::Presence;
            r.expectedText = expected.present ? "pawn present" : "no pawn";
            r.actualText = actual.present ? "pawn present" : "no pawn";
            r.summary = "Player pawn presence diverged";
            r.explanation = "Level load timing, checkpoint restart, or death occurred on a different frame.";
            return r;
        }
        if (actual.movementState != expected.movementState)
        {
            r.category = DesyncCategory::MovementState;
            r.expectedText = "EMovement(" + std::to_string(expected.movementState) + ")";
            r.actualText = "EMovement(" + std::to_string(actual.movementState) + ")";
            r.summary = "Movement state mismatch (" + r.expectedText + " vs " + r.actualText + ")";
            r.explanation = "Faith entered a different move; check keybindings, frame dt, or gameplay tuning mods.";
            return r;
        }
        if (actual.physicsMode != expected.physicsMode)
        {
            r.category = DesyncCategory::PhysicsMode;
            r.expectedText = "EPhysics(" + std::to_string(expected.physicsMode) + ")";
            r.actualText = "EPhysics(" + std::to_string(actual.physicsMode) + ")";
            r.summary = "Physics mode mismatch (" + r.expectedText + " vs " + r.actualText + ")";
            r.explanation = "Grounded/falling/wallrun physics diverged; inspect the preceding 1-5 frames.";
            return r;
        }
        if (!SameFloat(actual.x, expected.x) || !SameFloat(actual.y, expected.y) || !SameFloat(actual.z, expected.z))
        {
            r.category = DesyncCategory::Position;
            r.expectedText = FormatVec3(expected.x, expected.y, expected.z);
            r.actualText = FormatVec3(actual.x, actual.y, actual.z);
            char buf[96];
            std::snprintf(buf, sizeof buf, "Position off by %.4f UU (vel delta %.4f)",
                          static_cast<double>(r.positionDelta), static_cast<double>(r.velocityDelta));
            r.summary = buf;
            r.explanation = "Spatial divergence; common causes are mouse sensitivity, sublevel streaming, or PhysX nondeterminism.";
            return r;
        }
        if (!SameFloat(actual.vx, expected.vx) || !SameFloat(actual.vy, expected.vy) || !SameFloat(actual.vz, expected.vz))
        {
            r.category = DesyncCategory::Velocity;
            r.expectedText = FormatVec3(expected.vx, expected.vy, expected.vz);
            r.actualText = FormatVec3(actual.vx, actual.vy, actual.vz);
            char buf[96];
            std::snprintf(buf, sizeof buf, "Velocity off by %.4f UU/s", static_cast<double>(r.velocityDelta));
            r.summary = buf;
            r.explanation = "Velocity diverged before position; likely input axis scaling or acceleration/gravity difference.";
            return r;
        }
        if (actual.yaw != expected.yaw || actual.pitch != expected.pitch || actual.roll != expected.roll)
        {
            r.category = DesyncCategory::Rotation;
            char expBuf[64], actBuf[64];
            std::snprintf(expBuf, sizeof expBuf, "(%d, %d, %d)", expected.yaw, expected.pitch, expected.roll);
            std::snprintf(actBuf, sizeof actBuf, "(%d, %d, %d)", actual.yaw, actual.pitch, actual.roll);
            r.expectedText = expBuf;
            r.actualText = actBuf;
            r.summary = "Player/view rotation mismatch";
            r.explanation = "Camera/pawn rotation diverged; verify mouse sensitivity, FOV, and camera keyframes.";
            return r;
        }
        if (!SameFloat(actual.moveTimer, expected.moveTimer))
        {
            r.category = DesyncCategory::MoveTimer;
            char expBuf[32], actBuf[32];
            std::snprintf(expBuf, sizeof expBuf, "%.5f s", static_cast<double>(expected.moveTimer));
            std::snprintf(actBuf, sizeof actBuf, "%.5f s", static_cast<double>(actual.moveTimer));
            r.expectedText = expBuf;
            r.actualText = actBuf;
            r.summary = "Move timer diverged";
            r.explanation = "Current move elapsed timer differs; check frame delta time consistency.";
            return r;
        }
        if (actual.rngState != expected.rngState)
        {
            r.category = DesyncCategory::RngState;
            r.expectedText = std::to_string(expected.rngState);
            r.actualText = std::to_string(actual.rngState);
            r.summary = "RNG state diverged";
            r.explanation = "Random number generator sequence differs; check seed restoration or background RNG consumers.";
            return r;
        }
        if (actual.flags != expected.flags)
        {
            r.category = DesyncCategory::Flags;
            r.expectedText = std::to_string(expected.flags);
            r.actualText = std::to_string(actual.flags);
            r.summary = "Movement flags diverged";
            r.explanation = "Grounded/crouch/walking flags differed despite matching coordinates.";
            return r;
        }
        return r;
    }

    void SyncTracker::Reset()
    {
        checked_ = 0;
        mismatches_ = 0;
        hasFirst_ = false;
        first_.reset();
        ringWrite_ = 0;
        ringCount_ = 0;
    }

    bool SyncTracker::Check(const SyncFingerprint &expected, const SyncFingerprint &actual)
    {
        ++checked_;
        const DesyncReport report = CompareFingerprints(expected, actual);
        if (!report.HasDesync()) return true;

        ++mismatches_;
        if (!hasFirst_)
        {
            hasFirst_ = true;
            first_ = report;
        }
        ring_[ringWrite_] = report;
        ringWrite_ = (ringWrite_ + 1) % kMaxRecentMismatches;
        if (ringCount_ < kMaxRecentMismatches) ++ringCount_;
        return false;
    }

    std::vector<DesyncReport> SyncTracker::RecentMismatches() const
    {
        std::vector<DesyncReport> out;
        out.reserve(ringCount_);
        const std::size_t start = (ringWrite_ + kMaxRecentMismatches - ringCount_) % kMaxRecentMismatches;
        for (std::size_t i = 0; i < ringCount_; ++i)
            out.push_back(ring_[(start + i) % kMaxRecentMismatches]);
        return out;
    }
} // namespace tas
