#include "tas/telemetry.h"

#include <algorithm>
#include <cmath>

namespace tas
{
    namespace
    {
        // Verified Mirror's Edge EMovement values from sdk/include/sdk/TdGame.hpp
        constexpr std::uint8_t kMoveWalking = 1;
        constexpr std::uint8_t kMoveFalling = 2;
        constexpr std::uint8_t kMoveWallRunningRight = 4;
        constexpr std::uint8_t kMoveWallRunningLeft = 5;
        constexpr std::uint8_t kMoveSpeedVaulting = 8;
        constexpr std::uint8_t kMoveVaultOver = 9;
        constexpr std::uint8_t kMoveJump = 11;
        constexpr std::uint8_t kMoveWallRunJump = 12;
        constexpr std::uint8_t kMoveGrabJump = 13;
        constexpr std::uint8_t kMoveCrouch = 15;
        constexpr std::uint8_t kMoveSlide = 16;
        constexpr std::uint8_t kMoveIntoZipLine = 27;
        constexpr std::uint8_t kMoveZipLine = 28;
        constexpr std::uint8_t kMoveDodgeJump = 33;
        constexpr std::uint8_t kMoveWallRunDodgeJump = 34;
        constexpr std::uint8_t kMoveRumpSlide = 38;
        constexpr std::uint8_t kMoveWallRun = 40;
        constexpr std::uint8_t kMoveMeleeSlide = 48;
        constexpr std::uint8_t kMoveMeleeVault = 53;
        constexpr std::uint8_t kMoveSwing = 60;
        constexpr std::uint8_t kMoveMeleeWallrun = 62;
        constexpr std::uint8_t kMoveMeleeCrouch = 63;
        constexpr std::uint8_t kMoveFallingUncontrolled = 72;
        constexpr std::uint8_t kMoveSwingJump = 73;
        constexpr std::uint8_t kMoveStumbleFalling = 77;

        // Verified UE3 EPhysics values from sdk/include/sdk/Engine.hpp
        constexpr std::uint8_t kPhysWalking = 1;
        constexpr std::uint8_t kPhysFalling = 2;
        constexpr std::uint8_t kPhysWallRunning = 12;

        bool IsJumpMove(std::uint8_t m)
        {
            return m == kMoveJump || m == kMoveWallRunJump || m == kMoveGrabJump ||
                   m == kMoveDodgeJump || m == kMoveWallRunDodgeJump || m == kMoveSwingJump;
        }
    } // namespace

    std::uint16_t ClassifyMovementFlags(std::uint8_t m, std::uint8_t phys, bool present)
    {
        if (!present) return 0;
        std::uint16_t f = TelemetryFlags::kPresent;

        if (phys == kPhysWalking || m == kMoveWalking)
            f |= TelemetryFlags::kGrounded;
        if (phys == kPhysFalling || m == kMoveFalling || m == kMoveFallingUncontrolled ||
            m == kMoveStumbleFalling || IsJumpMove(m))
            f |= TelemetryFlags::kAirborne;
        if (phys == kPhysWallRunning || m == kMoveWallRunningRight || m == kMoveWallRunningLeft ||
            m == kMoveWallRun || m == kMoveMeleeWallrun)
            f |= TelemetryFlags::kWallRunning;
        if (m == kMoveSpeedVaulting || m == kMoveVaultOver || m == kMoveMeleeVault)
            f |= TelemetryFlags::kVaulting;
        if (m == kMoveSlide || m == kMoveRumpSlide || m == kMoveMeleeSlide)
            f |= TelemetryFlags::kSliding;
        if (m == kMoveSwing)
            f |= TelemetryFlags::kSwinging;
        if (m == kMoveZipLine || m == kMoveIntoZipLine)
            f |= TelemetryFlags::kZipline;
        if (m == kMoveCrouch || m == kMoveMeleeCrouch)
            f |= TelemetryFlags::kCrouching;
        return f;
    }

    TelemetryBuffer::TelemetryBuffer(std::size_t capacity)
        : capacity_(std::max<std::size_t>(1, capacity)), ring_(capacity_)
    {
    }

    void TelemetryBuffer::Clear()
    {
        std::lock_guard lock(mutex_);
        write_ = 0;
        count_ = 0;
        hasPrev_ = false;
        prev_ = {};
    }

    void TelemetryBuffer::Record(TelemetrySample s)
    {
        std::lock_guard lock(mutex_);
        const bool present = (s.flags & TelemetryFlags::kPresent) != 0;
        s.flags |= ClassifyMovementFlags(s.movementState, s.physicsMode, present);
        s.horizontalSpeed = std::sqrt(s.vx * s.vx + s.vy * s.vy);
        s.verticalSpeed = s.vz;
        s.speed = std::sqrt(s.vx * s.vx + s.vy * s.vy + s.vz * s.vz);

        if (hasPrev_)
        {
            s.prevMovementState = prev_.movementState;
            if (s.movementState != prev_.movementState) s.flags |= TelemetryFlags::kTransition;
            if (s.dt > 1e-6f)
            {
                s.ax = (s.vx - prev_.vx) / s.dt;
                s.ay = (s.vy - prev_.vy) / s.dt;
                s.az = (s.vz - prev_.vz) / s.dt;
            }
            if ((s.flags & TelemetryFlags::kAirborne) != 0)
                s.airborneTime = prev_.airborneTime + s.dt;
            else
                s.airborneTime = 0.f;
        } else
        {
            s.prevMovementState = s.movementState;
            s.airborneTime = ((s.flags & TelemetryFlags::kAirborne) != 0) ? s.dt : 0.f;
        }

        ring_[write_] = s;
        write_ = (write_ + 1) % capacity_;
        if (count_ < capacity_) ++count_;
        prev_ = s;
        hasPrev_ = true;
    }

    std::size_t TelemetryBuffer::Size() const
    {
        std::lock_guard lock(mutex_);
        return count_;
    }

    std::optional<TelemetrySample> TelemetryBuffer::Latest() const
    {
        std::lock_guard lock(mutex_);
        if (count_ == 0) return std::nullopt;
        const std::size_t idx = (write_ + capacity_ - 1) % capacity_;
        return ring_[idx];
    }

    std::optional<TelemetrySample> TelemetryBuffer::AtFrame(std::uint32_t frame) const
    {
        std::lock_guard lock(mutex_);
        if (count_ == 0) return std::nullopt;
        const std::size_t start = (write_ + capacity_ - count_) % capacity_;
        for (std::size_t i = count_; i > 0; --i)
        {
            const TelemetrySample &s = ring_[(start + i - 1) % capacity_];
            if (s.frame == frame) return s;
        }
        return std::nullopt;
    }

    std::vector<TelemetrySample> TelemetryBuffer::CopyRecent(std::size_t maxCount) const
    {
        std::lock_guard lock(mutex_);
        const std::size_t n = std::min(count_, maxCount);
        std::vector<TelemetrySample> out;
        out.reserve(n);
        const std::size_t start = (write_ + capacity_ - n) % capacity_;
        for (std::size_t i = 0; i < n; ++i) out.push_back(ring_[(start + i) % capacity_]);
        return out;
    }

    std::vector<TelemetrySample> TelemetryBuffer::CopyFrameRange(std::uint32_t firstFrame,
                                                                 std::uint32_t lastFrame) const
    {
        std::lock_guard lock(mutex_);
        std::vector<TelemetrySample> out;
        if (count_ == 0 || lastFrame < firstFrame) return out;
        const std::size_t start = (write_ + capacity_ - count_) % capacity_;
        for (std::size_t i = 0; i < count_; ++i)
        {
            const TelemetrySample &s = ring_[(start + i) % capacity_];
            if (s.frame >= firstFrame && s.frame <= lastFrame) out.push_back(s);
        }
        return out;
    }

    TelemetrySummary TelemetryBuffer::Summarize() const
    {
        std::lock_guard lock(mutex_);
        TelemetrySummary sum;
        sum.sampleCount = count_;
        if (count_ == 0) return sum;

        double horizTotal = 0.0;
        const std::size_t start = (write_ + capacity_ - count_) % capacity_;
        for (std::size_t i = 0; i < count_; ++i)
        {
            const TelemetrySample &s = ring_[(start + i) % capacity_];
            sum.peakSpeed = std::max(sum.peakSpeed, s.speed);
            sum.peakHorizontalSpeed = std::max(sum.peakHorizontalSpeed, s.horizontalSpeed);
            horizTotal += static_cast<double>(s.horizontalSpeed);
            if ((s.flags & TelemetryFlags::kAirborne) != 0) sum.totalAirborneTime += static_cast<double>(s.dt);
            if ((s.flags & TelemetryFlags::kTransition) != 0)
            {
                ++sum.transitions;
                if (IsJumpMove(s.movementState)) ++sum.jumps;
            }
        }
        sum.avgHorizontalSpeed = static_cast<float>(horizTotal / static_cast<double>(count_));
        return sum;
    }
} // namespace tas
