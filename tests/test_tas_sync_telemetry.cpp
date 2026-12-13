#include "tas/sync.h"
#include "tas/telemetry.h"

#include <gtest/gtest.h>

#include <cmath>

TEST(TasSync, FingerprintHashIsDeterministicAndDetectsCategories)
{
    tas::SyncFingerprint a{};
    a.frame = 42;
    a.x = 100.f;
    a.y = 200.f;
    a.z = 50.f;
    a.vx = 650.f;
    a.vy = 0.f;
    a.vz = 0.f;
    a.yaw = 16384;
    a.movementState = 1;
    a.physicsMode = 1;
    a.present = 1;
    a.rngState = 12345u;
    a.stateHash = tas::ComputeFingerprintHash(a);

    tas::SyncFingerprint b = a;
    EXPECT_EQ(tas::ComputeFingerprintHash(b), a.stateHash);
    EXPECT_FALSE(tas::CompareFingerprints(a, b).HasDesync());

    // Position mismatch
    b.x += 0.5f;
    const auto posRep = tas::CompareFingerprints(a, b);
    EXPECT_TRUE(posRep.HasDesync());
    EXPECT_EQ(posRep.category, tas::DesyncCategory::Position);
    EXPECT_NEAR(posRep.positionDelta, 0.5f, 1e-5f);

    // Movement state mismatch takes precedence
    b.movementState = 11; // MOVE_Jump
    const auto moveRep = tas::CompareFingerprints(a, b);
    EXPECT_EQ(moveRep.category, tas::DesyncCategory::MovementState);

    // SyncTracker captures first mismatch and bounded recent ring
    tas::SyncTracker tracker;
    EXPECT_TRUE(tracker.Check(a, a));
    EXPECT_FALSE(tracker.HasDesync());
    EXPECT_FALSE(tracker.Check(a, b));
    EXPECT_TRUE(tracker.HasDesync());
    ASSERT_TRUE(tracker.FirstDesync().has_value());
    EXPECT_EQ(tracker.FirstDesync()->frame, 42u);
    EXPECT_EQ(tracker.CheckedCount(), 2u);
    EXPECT_EQ(tracker.MismatchCount(), 1u);
}

TEST(TasTelemetry, RingBufferComputesSpeedAccelerationAirborneAndTransitions)
{
    tas::TelemetryBuffer buf(4);
    EXPECT_EQ(buf.Size(), 0u);

    // Frame 0: walking at 600 UU/s
    tas::TelemetrySample s0{};
    s0.frame = 0;
    s0.dt = 0.05f;
    s0.vx = 600.f;
    s0.movementState = 1; // MOVE_Walking
    s0.physicsMode = 1;   // PHYS_Walking
    s0.flags = tas::TelemetryFlags::kPresent;
    buf.Record(s0);

    // Frame 1: jump transition at 700 UU/s horizontal, +400 vertical
    tas::TelemetrySample s1{};
    s1.frame = 1;
    s1.dt = 0.05f;
    s1.vx = 700.f;
    s1.vz = 400.f;
    s1.movementState = 11; // MOVE_Jump
    s1.physicsMode = 2;    // PHYS_Falling
    s1.flags = tas::TelemetryFlags::kPresent;
    buf.Record(s1);

    // Frame 2: wallrun
    tas::TelemetrySample s2{};
    s2.frame = 2;
    s2.dt = 0.05f;
    s2.vx = 720.f;
    s2.vz = 100.f;
    s2.movementState = 4; // MOVE_WallRunningRight
    s2.physicsMode = 12;  // PHYS_WallRunning
    s2.flags = tas::TelemetryFlags::kPresent;
    buf.Record(s2);

    const auto at1 = buf.AtFrame(1);
    ASSERT_TRUE(at1.has_value());
    EXPECT_NEAR(at1->horizontalSpeed, 700.f, 1e-3f);
    EXPECT_NEAR(at1->ax, 2000.f, 1e-2f); // (700 - 600) / 0.05
    EXPECT_NE(at1->flags & tas::TelemetryFlags::kTransition, 0u);
    EXPECT_NE(at1->flags & tas::TelemetryFlags::kAirborne, 0u);
    EXPECT_NEAR(at1->airborneTime, 0.05f, 1e-5f);

    const auto at2 = buf.AtFrame(2);
    ASSERT_TRUE(at2.has_value());
    EXPECT_NE(at2->flags & tas::TelemetryFlags::kWallRunning, 0u);

    const auto summary = buf.Summarize();
    EXPECT_EQ(summary.sampleCount, 3u);
    EXPECT_NEAR(summary.peakHorizontalSpeed, 720.f, 1e-3f);
    EXPECT_EQ(summary.transitions, 2u);
    EXPECT_EQ(summary.jumps, 1u);

    // Ring wrap-around respects fixed capacity (4)
    for (std::uint32_t f = 3; f < 8; ++f)
    {
        tas::TelemetrySample sf = s0;
        sf.frame = f;
        buf.Record(sf);
    }
    EXPECT_EQ(buf.Size(), 4u);
    EXPECT_FALSE(buf.AtFrame(0).has_value());
    ASSERT_TRUE(buf.Latest().has_value());
    EXPECT_EQ(buf.Latest()->frame, 7u);
}
