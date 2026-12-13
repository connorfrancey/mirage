#pragma once
// Zero-allocation per-frame movement telemetry ring buffer for Mirror's Edge TAS 2.0.
// Pure C++ (no Windows/UE3 dependencies) so it compiles in both Mirage.dll and offline unit tests.

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <vector>

namespace tas
{
    namespace TelemetryFlags
    {
        constexpr std::uint16_t kPresent = 1u << 0;
        constexpr std::uint16_t kGrounded = 1u << 1;
        constexpr std::uint16_t kAirborne = 1u << 2;
        constexpr std::uint16_t kWallRunning = 1u << 3;
        constexpr std::uint16_t kVaulting = 1u << 4;
        constexpr std::uint16_t kSliding = 1u << 5;
        constexpr std::uint16_t kSwinging = 1u << 6;
        constexpr std::uint16_t kZipline = 1u << 7;
        constexpr std::uint16_t kCrouching = 1u << 8;
        constexpr std::uint16_t kTransition = 1u << 9; // True on exact frame movementState changed
    } // namespace TelemetryFlags

    struct TelemetrySample
    {
        std::uint32_t frame = 0;
        double simTime = 0.0;
        float dt = 0.f;

        // Player state
        float x = 0.f, y = 0.f, z = 0.f;
        float vx = 0.f, vy = 0.f, vz = 0.f;
        float ax = 0.f, ay = 0.f, az = 0.f;
        float speed = 0.f;           // 3D speed magnitude (UU/s)
        float horizontalSpeed = 0.f; // XY speed magnitude (UU/s)
        float verticalSpeed = 0.f;   // Z velocity (UU/s)

        float yaw = 0.f, pitch = 0.f, roll = 0.f; // Pawn rotation (degrees)
        float viewYaw = 0.f, viewPitch = 0.f;     // Camera/controller rotation (degrees)

        std::uint8_t movementState = 0;     // Mirror's Edge EMovement
        std::uint8_t prevMovementState = 0; // Previous frame's EMovement
        std::uint8_t physicsMode = 0;       // UE3 EPhysics
        std::uint8_t reserved = 0;
        std::uint16_t flags = 0;
        std::uint16_t reserved2 = 0;

        float moveTimer = 0.f;
        float airborneTime = 0.f; // Continuous airborne duration (seconds)
    };

    struct TelemetrySummary
    {
        std::size_t sampleCount = 0;
        float peakSpeed = 0.f;
        float peakHorizontalSpeed = 0.f;
        float avgHorizontalSpeed = 0.f;
        double totalAirborneTime = 0.0;
        std::uint32_t transitions = 0;
        std::uint32_t jumps = 0;
    };

    // Classifies Mirror's Edge EMovement & EPhysics into TelemetryFlags bits (verified against TdGame.hpp/Engine.hpp).
    std::uint16_t ClassifyMovementFlags(std::uint8_t movementState, std::uint8_t physicsMode, bool present);

    // Preallocated fixed-capacity ring buffer: zero heap allocations during Record().
    class TelemetryBuffer
    {
    public:
        static constexpr std::size_t kDefaultCapacity = 18000; // 5 min @ 60 Hz (~1.6 MB)

        explicit TelemetryBuffer(std::size_t capacity = kDefaultCapacity);

        void Clear();
        void Record(TelemetrySample sample);

        std::size_t Size() const;
        std::size_t Capacity() const { return capacity_; }
        std::optional<TelemetrySample> Latest() const;
        std::optional<TelemetrySample> AtFrame(std::uint32_t frame) const;
        std::vector<TelemetrySample> CopyRecent(std::size_t maxCount) const;
        std::vector<TelemetrySample> CopyFrameRange(std::uint32_t firstFrame, std::uint32_t lastFrame) const;
        TelemetrySummary Summarize() const;

    private:
        mutable std::mutex mutex_;
        std::size_t capacity_ = kDefaultCapacity;
        std::vector<TelemetrySample> ring_;
        std::size_t write_ = 0;
        std::size_t count_ = 0;
        bool hasPrev_ = false;
        TelemetrySample prev_{};
    };
} // namespace tas
