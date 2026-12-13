#include "tas/practice.h"
#include "tas/snapshot_index.h"

#include <gtest/gtest.h>

#include <string>

TEST(TasSnapshotIndex, ZstdRoundTripAndNearestLookup)
{
    tas::SnapshotIndex idx(4ull * 1024ull * 1024ull);
    idx.SetBaseInterval(30);

    const std::string payload(8192, 'A');
    ASSERT_TRUE(idx.ShouldCapture(0));
    ASSERT_TRUE(idx.Store(0, 0.0, 1u, tas::SnapshotTier::PlayerState, payload, false, 0.5));
    EXPECT_FALSE(idx.ShouldCapture(10));
    EXPECT_TRUE(idx.ShouldCapture(30));
    ASSERT_TRUE(idx.Store(30, 0.5, 1u, tas::SnapshotTier::PlayerState, payload, false, 0.5));
    ASSERT_TRUE(idx.Store(60, 1.0, 1u, tas::SnapshotTier::PlayerState, payload, true, 0.5));

    // Compressed bytes should be dramatically smaller than raw 3 * 8192
    const auto st = idx.Stats();
    EXPECT_EQ(st.count, 3u);
    EXPECT_LT(st.storedBytes, st.uncompressedBytes / 4);

    // NearestAtOrBefore
    EXPECT_EQ(idx.NearestAtOrBefore(0), 0u);
    EXPECT_EQ(idx.NearestAtOrBefore(45), 30u);
    EXPECT_EQ(idx.NearestAtOrBefore(99), 60u);

    // Decompression roundtrip
    std::string restored;
    tas::SnapshotEntry meta;
    ASSERT_TRUE(idx.Load(30, restored, &meta));
    EXPECT_EQ(restored, payload);
    EXPECT_DOUBLE_EQ(meta.simTime, 0.5);

    // DropAfter
    idx.DropAfter(30);
    EXPECT_EQ(idx.Stats().count, 2u);
    EXPECT_FALSE(idx.Has(60));
}

TEST(TasSnapshotIndex, BudgetEvictionPreservesBaseAndPinnedCheckpoints)
{
    // Small 1 MiB budget, store pseudo-random incompressible payloads so budget triggers
    tas::SnapshotIndex idx(1024ull * 1024ull);
    std::string noisy(300 * 1024, '\0');
    std::uint32_t rng = 0x12345678u;
    for (char &c: noisy)
    {
        rng = rng * 1664525u + 1013904223u;
        c = static_cast<char>(rng >> 24);
    }

    ASSERT_TRUE(idx.Store(0, 0.0, 1u, tas::SnapshotTier::PlayerState, noisy, false));
    ASSERT_TRUE(idx.Store(60, 1.0, 1u, tas::SnapshotTier::PlayerState, noisy, true)); // pinned
    ASSERT_TRUE(idx.Store(120, 2.0, 1u, tas::SnapshotTier::PlayerState, noisy, false));
    ASSERT_TRUE(idx.Store(180, 3.0, 1u, tas::SnapshotTier::PlayerState, noisy, false));
    ASSERT_TRUE(idx.Store(240, 4.0, 1u, tas::SnapshotTier::PlayerState, noisy, false));

    const auto st = idx.Stats();
    EXPECT_GT(st.evictions, 0u);
    EXPECT_TRUE(idx.Has(0));  // Session base preserved
    EXPECT_TRUE(idx.Has(60)); // Pinned practice checkpoint preserved
    EXPECT_LE(st.storedBytes, st.budgetBytes);
}

TEST(TasPractice, GhostSamplingAndRunComparison)
{
    tas::Replay ref;
    ref.fixedHz = 60.f;
    for (int i = 0; i < 10; ++i)
    {
        ref.BeginFrame(1.f / 60.f);
        tas::Sync s{};
        s.x = static_cast<float>(i * 10);
        s.y = 0.f;
        s.z = 50.f;
        s.vx = 600.f;
        s.state = 1;
        s.present = 1;
        ref.sync.push_back(s);
    }
    ref.AddSplit(5, "Roof", "manual");

    tas::Replay cur = ref;
    cur.EraseFrames(8, 2); // 2 frames faster
    cur.splits.clear();
    cur.AddSplit(4, "Roof", "manual"); // 1 frame faster split

    tas::Sync live{};
    live.x = 53.f;
    live.y = 4.f;
    live.z = 50.f;
    live.vx = 650.f;
    live.present = 1;

    const auto ghost = tas::SampleGhost(ref, 5, 0, &live);
    ASSERT_TRUE(ghost.valid);
    EXPECT_FLOAT_EQ(ghost.x, 50.f);
    EXPECT_NEAR(ghost.distanceToPlayer, 5.f, 1e-4f); // sqrt(3^2 + 4^2) = 5
    EXPECT_NEAR(ghost.speedDelta, 50.f, 1e-3f);

    const auto trail = tas::ExtractGhostTrail(ref, 0, 9, 3);
    EXPECT_EQ(trail.size(), 4u); // frames 0, 3, 6, 9

    const auto cmp = tas::CompareRuns(cur, ref);
    EXPECT_EQ(cmp.frameDiff, -2);
    ASSERT_EQ(cmp.splits.size(), 1u);
    EXPECT_EQ(cmp.splits[0].frameDelta, -1);
    EXPECT_LT(cmp.splits[0].timeDelta, 0.0);
}
