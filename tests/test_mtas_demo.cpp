// Unit tests for MTAS .demo (v1/v2) and Mirage JSON replay parsing and serialization.
#include <gtest/gtest.h>
#include "tas/mtas_demo.h"

#include <filesystem>
#include <string>
#include <vector>

namespace
{
    std::filesystem::path DemosDir()
    {
        return std::filesystem::path(MIRAGE_TAS_DEMOS_DIR);
    }
} // namespace

TEST(MtasDemo, LoadsAllExampleDemos)
{
    const auto dir = DemosDir();
    ASSERT_TRUE(std::filesystem::is_directory(dir)) << "Missing tas-demos directory: " << dir.string();

    struct Expected
    {
        const char *file;
        std::size_t frames;
        bool hasCommand;
        bool hasPos;
    };
    const Expected cases[] = {
        {"6A_Start_kind_of_slow.demo", 604, false, false},
        {"Chapter_3C_chain.demo", 937, true, true},
        {"The Boat TAS.demo", 2394, true, false},
        {"flight inside beamer.demo", 884, true, true},
        {"flight wallbost fence.demo", 812, true, true},
    };

    for (const auto &c: cases)
    {
        tas::Demo d;
        std::string err;
        ASSERT_TRUE(d.Load(dir / c.file, &err)) << c.file << ": " << err;
        EXPECT_EQ(d.format, tas::DemoFormat::MtasV2) << c.file;
        EXPECT_EQ(d.FrameCount(), c.frames) << c.file;
        EXPECT_FLOAT_EQ(d.fixedHz, 62.0f) << c.file;
        EXPECT_TRUE(d.mtasFixedRand) << c.file;
        EXPECT_EQ(!d.command.empty(), c.hasCommand) << c.file;
        EXPECT_EQ(d.hasStartPosition, c.hasPos) << c.file;
        EXPECT_GT(d.events.size(), 0u) << c.file;
    }
}

TEST(MtasDemo, RoundTripsMtasAndJson)
{
    const auto src = DemosDir() / "Chapter_3C_chain.demo";
    tas::Demo orig;
    std::string err;
    ASSERT_TRUE(orig.Load(src, &err)) << err;

    const auto tmpDir = std::filesystem::temp_directory_path() / "mirage_test_mtas_demo";
    std::filesystem::create_directories(tmpDir);
    const auto tmpDemo = tmpDir / "roundtrip.demo";
    const auto tmpJson = tmpDir / "roundtrip.json";

    ASSERT_TRUE(orig.SaveMtas(tmpDemo, &err)) << err;
    tas::Demo reloaded;
    ASSERT_TRUE(reloaded.Load(tmpDemo, &err)) << err;
    EXPECT_EQ(reloaded.FrameCount(), orig.FrameCount());
    EXPECT_EQ(reloaded.command, orig.command);
    EXPECT_EQ(reloaded.events.size(), orig.events.size());

    ASSERT_TRUE(orig.ExportJson(tmpJson, &err)) << err;
    tas::Demo fromJson;
    ASSERT_TRUE(fromJson.Load(tmpJson, &err)) << err;
    EXPECT_EQ(fromJson.FrameCount(), orig.FrameCount());
    EXPECT_EQ(fromJson.command, orig.command);
    EXPECT_EQ(fromJson.events.size(), orig.events.size());

    std::error_code ec;
    std::filesystem::remove_all(tmpDir, ec);
}

TEST(MtasDemo, RejectsTruncatedOrInvalidData)
{
    tas::Demo d;
    std::string err;
    const std::uint8_t tiny[4] = {2, 0, 0, 0};
    EXPECT_FALSE(d.LoadMtasBytes(tiny, sizeof tiny, &err));
    EXPECT_FALSE(err.empty());

    std::vector<std::uint8_t> badVer(1024, 0);
    badVer[0] = 99;
    EXPECT_FALSE(d.LoadMtasBytes(badVer.data(), badVer.size(), &err));
    EXPECT_NE(err.find("unsupported"), std::string::npos);
}
