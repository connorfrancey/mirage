#include "tas/branch.h"
#include "tas/history.h"
#include "tas/mtas_demo.h"
#include "tas/replay.h"

#include <gtest/gtest.h>

#include <cmath>
#include <cstring>
#include <filesystem>

namespace
{
    tas::Replay MakeSampleReplay()
    {
        tas::Replay r;
        r.start = tas::StartKind::Command;
        r.command = "open edge_p";
        r.map = "Edge";
        r.checkpoint = "Roof";
        r.fixedHz = 60.f;
        r.seed = 0x12345678u;
        r.author = "Faith";
        r.description = "TAS 2.0 unit test run";
        r.botName = "Mirage TAS";
        r.botVersion = "2.0.0";
        r.gameStamp = 0x4918019Cu;
        r.rerecords = 7;
        r.created = 1760000000ull;

        const std::uint16_t kW = r.NameIndex("W");
        const std::uint16_t kSpace = r.NameIndex("SpaceBar");
        const std::uint16_t kMouseX = r.NameIndex("MouseX");

        for (int i = 0; i < 5; ++i)
        {
            r.BeginFrame(1.f / 60.f);
            if (i == 0) r.AddEvent({kW, tas::EventKind::Pressed, 0, 1.f, 0.f}, 0);
            if (i == 1)
            {
                r.AddEvent({kSpace, tas::EventKind::Pressed, 0, 1.f, 0.f}, 0);
                r.AddEvent({kMouseX, tas::EventKind::Axis, 0, 12.5f, 1.f / 60.f}, 1);
            }
            if (i == 3) r.AddEvent({kSpace, tas::EventKind::Released, 0, 0.f, 0.f}, 0);

            tas::Sync s{};
            s.x = static_cast<float>(i * 10);
            s.y = 2.f;
            s.z = 100.f + static_cast<float>(i);
            s.vx = 600.f;
            s.state = 1;
            s.present = 1;
            r.sync.push_back(s);
        }
        r.syncValidUntil = 5;

        tas::SyncFingerprint fp{};
        fp.frame = 1;
        fp.x = 10.f;
        fp.y = 2.f;
        fp.z = 101.f;
        fp.vx = 600.f;
        fp.yaw = 16384;
        fp.pitch = -512;
        fp.moveTimer = 0.25f;
        fp.rngState = 42u;
        fp.movementState = 1;
        fp.physicsMode = 1;
        fp.present = 1;
        fp.flags = 0x05;
        fp.stateHash = 0xCAFEBABEu;
        r.fingerprints.push_back(fp);

        r.camera.push_back({1, 90.f, -5.f, tas::Ease::Smooth});
        r.SetMarker(1, "Jump start");
        r.SetMarker(4, "Landing");
        r.AddNote(1, 3, "Hold jump through wallkick window");
        r.AddSplit(4, "First Roof", "manual");
        r.mods.push_back({"mirage-menu", "1.0.0", "abcd1234"});
        r.branch = {2, 1, 1, 9, "alt-jump"};
        r.extensions["custom.tag"] = "value";
        return r;
    }
} // namespace

TEST(TasReplay, BinaryRoundTripV2PreservesAllChunks)
{
    const tas::Replay orig = MakeSampleReplay();
    std::string err;
    ASSERT_TRUE(orig.Validate(&err)) << err;

    const std::string bytes = orig.Serialize();
    ASSERT_GT(bytes.size(), 32u);

    tas::Replay loaded;
    ASSERT_TRUE(loaded.Deserialize(bytes, &err)) << err;
    EXPECT_EQ(loaded.start, orig.start);
    EXPECT_EQ(loaded.command, orig.command);
    EXPECT_EQ(loaded.map, orig.map);
    EXPECT_EQ(loaded.checkpoint, orig.checkpoint);
    EXPECT_FLOAT_EQ(loaded.fixedHz, orig.fixedHz);
    EXPECT_EQ(loaded.seed, orig.seed);
    EXPECT_EQ(loaded.author, orig.author);
    EXPECT_EQ(loaded.description, orig.description);
    EXPECT_EQ(loaded.rerecords, orig.rerecords);
    EXPECT_EQ(loaded.FrameCount(), orig.FrameCount());
    EXPECT_EQ(loaded.events.size(), orig.events.size());
    EXPECT_EQ(loaded.ControllerOf(2), 1u);
    EXPECT_EQ(loaded.InputHash(), orig.InputHash());
    EXPECT_EQ(loaded.SyncHash(), orig.SyncHash());

    ASSERT_EQ(loaded.sync.size(), orig.sync.size());
    EXPECT_EQ(loaded.sync[1], orig.sync[1]);
    ASSERT_EQ(loaded.fingerprints.size(), 1u);
    EXPECT_EQ(loaded.fingerprints[0], orig.fingerprints[0]);
    ASSERT_EQ(loaded.camera.size(), 1u);
    EXPECT_FLOAT_EQ(loaded.camera[0].yaw, 90.f);
    ASSERT_EQ(loaded.markers.size(), 2u);
    EXPECT_EQ(loaded.MarkerAt(1)->name, "Jump start");
    ASSERT_EQ(loaded.notes.size(), 1u);
    EXPECT_EQ(loaded.notes[0].text, "Hold jump through wallkick window");
    ASSERT_EQ(loaded.splits.size(), 1u);
    EXPECT_EQ(loaded.splits[0].name, "First Roof");
    ASSERT_EQ(loaded.mods.size(), 1u);
    EXPECT_EQ(loaded.mods[0].id, "mirage-menu");
    EXPECT_EQ(loaded.branch.branchId, 2u);
    EXPECT_EQ(loaded.branch.parentBranchId, 1u);
    EXPECT_EQ(loaded.branch.name, "alt-jump");
    EXPECT_EQ(loaded.extensions.at("custom.tag"), "value");
}

TEST(TasReplay, RejectsCorruptAndMalformedFiles)
{
    tas::Replay r;
    std::string err;

    EXPECT_FALSE(r.Deserialize("NOPE1234", &err));
    EXPECT_NE(err.find("magic"), std::string::npos);

    std::string valid = MakeSampleReplay().Serialize();
    ASSERT_TRUE(r.Deserialize(valid, &err)) << err;

    // Flip a byte inside the payload to trigger checksum mismatch
    std::string badChecksum = valid;
    badChecksum[24] ^= 0xFF;
    EXPECT_FALSE(r.Deserialize(badChecksum, &err));
    EXPECT_NE(err.find("checksum"), std::string::npos);

    // Truncated file
    std::string truncated = valid.substr(0, valid.size() - 10);
    EXPECT_FALSE(r.Deserialize(truncated, &err));

    // Future unsupported version
    std::string futureVer = valid;
    std::uint16_t v99 = 99;
    std::memcpy(&futureVer[4], &v99, sizeof v99);
    EXPECT_FALSE(r.Deserialize(futureVer, &err));
    EXPECT_NE(err.find("version"), std::string::npos);
}

TEST(TasReplay, EditingMaintainsInvariantsAndInvalidatesSync)
{
    tas::Replay r = MakeSampleReplay();
    std::string err;

    // Insert 2 frames at index 1 -> markers/notes/splits at >=1 shift by +2
    r.InsertFrames(1, 2, 1.f / 60.f);
    EXPECT_TRUE(r.Validate(&err)) << err;
    EXPECT_EQ(r.FrameCount(), 7u);
    EXPECT_EQ(r.syncValidUntil, 1u);
    ASSERT_NE(r.MarkerAt(3), nullptr);
    EXPECT_EQ(r.MarkerAt(3)->name, "Jump start");
    EXPECT_EQ(r.notes[0].startFrame, 3u);
    EXPECT_EQ(r.notes[0].endFrame, 5u);

    // Copy and paste frames [3, 5) at the end
    const tas::FrameSlice slice = r.CopyRange(3, 2);
    r.PasteRange(r.FrameCount(), slice, false);
    EXPECT_TRUE(r.Validate(&err)) << err;
    EXPECT_EQ(r.FrameCount(), 9u);

    // RenameKey
    const std::size_t renamed = r.RenameKey("SpaceBar", "LeftAlt");
    EXPECT_GT(renamed, 0u);
    EXPECT_TRUE(r.Validate(&err)) << err;

    // Erase frames and truncate
    r.EraseFrames(1, 2);
    EXPECT_TRUE(r.Validate(&err)) << err;
    EXPECT_EQ(r.FrameCount(), 7u);

    r.Truncate(3);
    EXPECT_TRUE(r.Validate(&err)) << err;
    EXPECT_EQ(r.FrameCount(), 3u);
}

TEST(TasReplay, JsonAndMtasDemoBridgeRoundTrip)
{
    const tas::Replay orig = MakeSampleReplay();
    const auto tmpDir = std::filesystem::temp_directory_path() / "mirage_test_tas_replay";
    std::filesystem::create_directories(tmpDir);
    const auto jsonPath = tmpDir / "sample.json";

    std::string err;
    ASSERT_TRUE(orig.ExportJson(jsonPath, &err)) << err;

    tas::Replay fromJson;
    ASSERT_TRUE(fromJson.ImportJson(jsonPath, &err)) << err;
    EXPECT_EQ(fromJson.FrameCount(), orig.FrameCount());
    EXPECT_EQ(fromJson.events.size(), orig.events.size());
    EXPECT_EQ(fromJson.ControllerOf(2), 1u);
    EXPECT_EQ(fromJson.markers.size(), orig.markers.size());
    EXPECT_EQ(fromJson.splits.size(), orig.splits.size());

    const tas::Demo demo = orig.ToMtasDemo();
    EXPECT_EQ(demo.FrameCount(), orig.FrameCount());
    EXPECT_EQ(demo.events.size(), orig.events.size());
    const tas::Replay fromDemo = tas::Replay::FromMtasDemo(demo);
    EXPECT_TRUE(fromDemo.Validate(&err)) << err;
    EXPECT_EQ(fromDemo.FrameCount(), orig.FrameCount());
    EXPECT_EQ(fromDemo.events.size(), orig.events.size());

    std::error_code ec;
    std::filesystem::remove_all(tmpDir, ec);
}

TEST(TasHistory, UndoRedoAndGrouping)
{
    tas::Replay r = MakeSampleReplay();
    tas::History h(4);

    h.Push(r, "Insert frame");
    r.InsertFrames(0, 1, 1.f / 60.f);
    EXPECT_EQ(r.FrameCount(), 6u);
    EXPECT_TRUE(h.CanUndo());
    EXPECT_EQ(h.NextUndoLabel(), "Insert frame");

    // Grouped edits collapse into one undo step
    h.BeginGroup(r, "Batch edit");
    h.Push(r, "inner 1");
    r.InsertFrames(0, 1, 1.f / 60.f);
    h.Push(r, "inner 2");
    r.InsertFrames(0, 1, 1.f / 60.f);
    h.EndGroup();
    EXPECT_EQ(r.FrameCount(), 8u);
    EXPECT_EQ(h.UndoCount(), 2u);

    ASSERT_TRUE(h.Undo(r));
    EXPECT_EQ(r.FrameCount(), 6u);
    ASSERT_TRUE(h.Undo(r));
    EXPECT_EQ(r.FrameCount(), 5u);
    EXPECT_FALSE(h.CanUndo());
    ASSERT_TRUE(h.Redo(r));
    EXPECT_EQ(r.FrameCount(), 6u);
}

TEST(TasBranch, CopyOnWriteNonDestructiveBranchingAndComparison)
{
    tas::BranchManager bm;
    bm.Reset(MakeSampleReplay(), "main");
    const std::uint32_t mainId = bm.ActiveId();
    const auto mainBefore = bm.Find(mainId);
    ASSERT_NE(mainBefore, nullptr);

    const std::uint32_t altId = bm.CreateBranch("late-jump", 1, mainId, false);
    ASSERT_NE(altId, 0u);
    ASSERT_TRUE(bm.SwitchBranch(altId));
    EXPECT_TRUE(bm.IsDirty(altId));

    // Mutate alt branch; main must remain untouched
    {
        tas::Replay &alt = bm.ActiveMut("Delay jump");
        alt.InsertFrames(1, 2, 1.f / 60.f);
    }
    EXPECT_EQ(bm.Find(mainId)->FrameCount(), 5u);
    EXPECT_EQ(bm.Find(altId)->FrameCount(), 7u);

    const tas::BranchComparison cmp = bm.Compare(mainId, altId);
    EXPECT_TRUE(cmp.valid);
    EXPECT_EQ(cmp.frameDiff, 2);
    EXPECT_EQ(cmp.firstInputDiff, 1);

    // Undo on alt restores its frame count without touching main
    ASSERT_TRUE(bm.Undo());
    EXPECT_EQ(bm.Find(altId)->FrameCount(), 5u);
    EXPECT_EQ(bm.Find(mainId)->FrameCount(), 5u);

    // Cannot delete last branch, can delete alt
    EXPECT_TRUE(bm.DeleteBranch(altId));
    EXPECT_EQ(bm.Count(), 1u);
    EXPECT_FALSE(bm.DeleteBranch(mainId));
}
