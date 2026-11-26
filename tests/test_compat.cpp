// Mirror's Edge Tweaks' leftovers in a game folder (loader/src/compat/tweaks.h), on synthetic PE images and folders:
// the code cave, the scripts package, the Direct3D 9 runtimes.
#include "compatibility/tweaks/tweaks.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <tuple>
#include <vector>

namespace fs = std::filesystem;
using namespace mirage::compat;

namespace
{
	struct Sec
	{
		std::string name;
		std::uint32_t rva = 0, virtualSize = 0, rawSize = 0;
		std::vector<std::uint8_t> data;		// Written at the start of the section's raw data
		std::vector<std::pair<std::size_t, std::vector<std::uint8_t>>> patches;	// ... and more at offsets in it
	};

	void Put32(std::vector<std::uint8_t>& b, std::size_t at, std::uint32_t v) { std::memcpy(b.data() + at, &v, 4); }
	void Put16(std::vector<std::uint8_t>& b, std::size_t at, std::uint16_t v) { std::memcpy(b.data() + at, &v, 2); }

	// A 32-bit PE image: 0x400 bytes of headers, then each section's raw data on a 0x200 boundary
	std::vector<std::uint8_t> BuildPe(const std::vector<Sec>& sections, bool largeAddressAware = false)
	{
		std::vector<std::uint8_t> b(0x400, 0);
		b[0] = 'M';
		b[1] = 'Z';
		Put32(b, 0x3C, 0x80);
		std::memcpy(b.data() + 0x80, "PE\0\0", 4);
		Put16(b, 0x84, 0x14C);										// i386
		Put16(b, 0x86, static_cast<std::uint16_t>(sections.size()));
		Put16(b, 0x94, 0xE0);										// Size of the optional header
		Put16(b, 0x96, static_cast<std::uint16_t>(0x0102 | (largeAddressAware ? 0x0020 : 0)));
		const std::size_t table = 0x98 + 0xE0;
		std::uint32_t raw = 0x400;
		for (std::size_t i = 0; i < sections.size(); ++i) {
			const Sec& s = sections[i];
			const std::size_t at = table + i * 40;
			std::memcpy(b.data() + at, s.name.data(), std::min<std::size_t>(s.name.size(), 8));
			Put32(b, at + 8, s.virtualSize);
			Put32(b, at + 12, s.rva);
			Put32(b, at + 16, s.rawSize);
			Put32(b, at + 20, raw);
			b.resize(raw + s.rawSize, 0);
			std::copy(s.data.begin(), s.data.end(), b.begin() + raw);
			for (const auto& [offset, bytes] : s.patches) std::copy(bytes.begin(), bytes.end(), b.begin() + raw + offset);
			raw += s.rawSize;
		}
		return b;
	}

	std::vector<std::uint8_t> Header(std::uint32_t watermark, const char* tag)
	{
		std::vector<std::uint8_t> h(12, 0);
		std::memcpy(h.data(), &watermark, 4);
		std::memcpy(h.data() + 4, tag, std::min<std::size_t>(std::strlen(tag), 8));
		return h;
	}

	Sec Text() { return {".text", 0x1000, 0x3000, 0x3000, {}, {}}; }
	Sec Rdata() { return {".rdata", 0x4000, 0x1000, 0x400, {}, {}}; }

	// A game folder in the temp folder
	class Game : public ::testing::Test
	{
	protected:
		fs::path dir, binaries, exe;

		void SetUp() override
		{
			dir = fs::temp_directory_path() / ("mirage-compat-" + std::to_string(std::random_device{}()));
			binaries = dir / "Binaries";
			fs::create_directories(binaries);
			fs::create_directories(dir / "TdGame" / "CookedPC");
			exe = binaries / "MirrorsEdge.exe";
		}
		void TearDown() override
		{
			std::error_code ec;
			fs::remove_all(dir, ec);
		}
		static void Write(const fs::path& file, const std::vector<std::uint8_t>& bytes)
		{
			fs::create_directories(file.parent_path());
			std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()),
														static_cast<std::streamsize>(bytes.size()));
		}
		static void Write(const fs::path& file, const std::string& text) { Write(file, std::vector<std::uint8_t>(text.begin(), text.end())); }
	};
}

TEST_F(Game, StockExeHasNoCave)
{
	Write(exe, BuildPe({Text(), Rdata()}));
	const ExeState s = InspectExe(exe);
	EXPECT_TRUE(s.readable);
	EXPECT_FALSE(s.cave);
	EXPECT_FALSE(s.largeAddressAware);
	EXPECT_TRUE(s.tag.empty());
}

TEST_F(Game, ReadsTheLargeAddressAwareFlagToo)
{
	Write(exe, BuildPe({Text()}, true));
	EXPECT_TRUE(InspectExe(exe).largeAddressAware);
}

TEST_F(Game, CaveSectionWithTheVersionTag)
{
	Sec cave{".cave", 0x5000, 0x1000, 0x200, Header(0x40, "steam"), {}};
	Write(exe, BuildPe({Text(), Rdata(), cave}));
	const ExeState s = InspectExe(exe);
	EXPECT_TRUE(s.readable);
	EXPECT_TRUE(s.cave);
	EXPECT_TRUE(s.caveIsSection);
	EXPECT_EQ(s.caveRva, 0x5000u);
	EXPECT_EQ(s.caveSize, 0x1000u);		// The whole section: the virtual size is the larger
	EXPECT_EQ(s.tag, "steam");
}

TEST_F(Game, CaveSectionWithoutAReadableTagStillCounts)
{
	Sec cave{".cave", 0x5000, 0x100, 0x200, Header(0x40, "ab"), {}};
	cave.data[5] = 0x01;			// A control character in the tag: not a tag
	Write(exe, BuildPe({Text(), cave}));
	const ExeState s = InspectExe(exe);
	EXPECT_TRUE(s.cave);
	EXPECT_TRUE(s.tag.empty());
	EXPECT_EQ(s.caveSize, 0x200u);		// The raw size when it is larger
}

TEST_F(Game, CaveInTheTextPadding)
{
	// An exe with no room for a section header: the cave header sits on a 16 byte boundary from the end of .text
	Sec text = Text();
	text.patches.push_back({0x3000 - 0x40, Header(0x30, "gog")});
	Write(exe, BuildPe({text, Rdata()}));
	const ExeState s = InspectExe(exe);
	EXPECT_TRUE(s.cave);
	EXPECT_FALSE(s.caveIsSection);
	EXPECT_EQ(s.tag, "gog");
	EXPECT_EQ(s.caveRva, 0x1000u + 0x3000u - 0x40u);
	EXPECT_EQ(s.caveSize, 0x30u);		// What the watermark says is in use
}

TEST_F(Game, PaddingCaveNeedsAKnownTagAndAWatermark)
{
	for (const auto& [watermark, tag, found] : std::vector<std::tuple<std::uint32_t, const char*, bool>>{
			 {0x30, "mirage", false},	// Not a version Tweaks patches
			 {8, "steam", false},		// Less than the header itself
			 {0x4000, "steam", false},	// Beyond the section
			 {12, "dlc", true}}) {		// A reclaimed, empty cave still has its tag
		Sec text = Text();
		text.patches.push_back({0x3000 - 0x40, Header(watermark, tag)});
		Write(exe, BuildPe({text}));
		EXPECT_EQ(InspectExe(exe).cave, found) << tag << " " << watermark;
	}
}

TEST_F(Game, PaddingCaveOutsideTheLast8KbIsNotLookedFor)
{
	Sec text = Text();
	text.patches.push_back({0x3000 - 0x2010, Header(0x30, "gog")});
	Write(exe, BuildPe({text}));
	EXPECT_FALSE(InspectExe(exe).cave);
}

TEST_F(Game, NotAnImageOrNotThere)
{
	EXPECT_FALSE(InspectExe(exe).readable);			// No file
	Write(exe, std::string(2048, 'A'));
	EXPECT_FALSE(InspectExe(exe).readable);
	Write(exe, std::string("MZ"));
	EXPECT_FALSE(InspectExe(exe).readable);
	EXPECT_FALSE(InspectExe(exe).cave);
}

TEST_F(Game, TruncatedSectionTableIsNotAnError)
{
	std::vector<std::uint8_t> pe = BuildPe({Text(), Rdata()});
	Put16(pe, 0x86, 40);	// Claims far more sections than the headers hold
	Write(exe, pe);
	const ExeState s = InspectExe(exe);
	EXPECT_TRUE(s.readable);
	EXPECT_FALSE(s.cave);
}

// ---- The Direct3D 9 runtime -------------------------------------------------------------------------------------------

TEST_F(Game, NoD3d9DllIsWindows)
{
	bool pathTraced = true;
	EXPECT_EQ(ClassifyRenderer(binaries, &pathTraced), Renderer::Stock);
	EXPECT_FALSE(pathTraced);
	// Left-over Remix files without the bridge client are not a renderer
	fs::create_directories(binaries / ".trex");
	EXPECT_EQ(ClassifyRenderer(binaries), Renderer::Stock);
}

TEST_F(Game, DxvkIsKnownByItsOptionNames)
{
	Write(binaries / "d3d9.dll", std::string(2, '\0') + "MZ some bytes DXVK_CONFIG_FILE more bytes");
	EXPECT_EQ(ClassifyRenderer(binaries), Renderer::Dxvk);
	Write(binaries / "d3d9.dll", std::string("d3d9.useD32forD24"));
	EXPECT_EQ(ClassifyRenderer(binaries), Renderer::Dxvk);
}

TEST_F(Game, AnotherWrapperIsOther)
{
	Write(binaries / "d3d9.dll", std::string("ReShade 5.9 d3d9 proxy"));
	EXPECT_EQ(ClassifyRenderer(binaries), Renderer::Other);
}

TEST_F(Game, RemixIsTheBridgeClientWithItsRuntime)
{
	Write(binaries / "d3d9.dll", std::string("bridge client"));
	Write(binaries / ".trex" / "d3d9.dll", std::string("... rtx.ngxPassthrough ..."));
	bool pathTraced = true;
	EXPECT_EQ(ClassifyRenderer(binaries, &pathTraced), Renderer::Remix);
	EXPECT_FALSE(pathTraced);			// NGX passthrough: an upscaler

	Write(binaries / ".trex" / "d3d9.dll", std::string("a path tracing runtime"));
	EXPECT_EQ(ClassifyRenderer(binaries, &pathTraced), Renderer::Remix);
	EXPECT_TRUE(pathTraced);

	fs::remove_all(binaries / ".trex");	// A bridge without its runtime counts as path traced, as in Tweaks
	Write(binaries / "NvRemixBridge.exe", std::string("x"));
	EXPECT_EQ(ClassifyRenderer(binaries, &pathTraced), Renderer::Remix);
	EXPECT_TRUE(pathTraced);
}

TEST_F(Game, AMarkerAcrossTheReadBoundaryIsFound)
{
	constexpr std::size_t kChunk = 1 << 20;
	std::string dll(kChunk - 5, 'x');		// DXVK_HUD straddles the first megabyte
	dll += "DXVK_HUD";
	dll += std::string(100, 'y');
	Write(binaries / "d3d9.dll", dll);
	EXPECT_EQ(ClassifyRenderer(binaries), Renderer::Dxvk);
}

// ---- The whole install ------------------------------------------------------------------------------------------------

TEST_F(Game, AStockInstall)
{
	Write(exe, BuildPe({Text(), Rdata()}));
	const Install i = Inspect(dir);
	EXPECT_FALSE(i.Patched());
	EXPECT_FALSE(i.scripts);
	EXPECT_FALSE(i.hrtf);
	EXPECT_EQ(i.renderer, Renderer::Stock);
	EXPECT_TRUE(Components(i).empty());
	const auto lines = Describe(i);
	ASSERT_EQ(lines.size(), 1u);
	EXPECT_NE(lines[0].find("no changes found"), std::string::npos);
}

TEST_F(Game, ATweaksInstall)
{
	Sec cave{".cave", 0x5000, 0x1000, 0x200, Header(0x40, "steam"), {}};
	Write(exe, BuildPe({Text(), Rdata(), cave}));
	Write(dir / "TdGame" / "CookedPC" / "MirrorsEdgeTweaksScripts.u", std::string("package"));
	Write(binaries / "MirrorsEdgeTweaksScripts-asset.txt", std::string("  \"abc123\"\r\n"));
	Write(binaries / "d3d9.dll", std::string("DXVK_HUD"));
	Write(binaries / "soft_oal.dll", std::string("x"));

	const Install i = Inspect(dir);
	EXPECT_TRUE(i.Patched());
	EXPECT_TRUE(i.exe.cave);
	EXPECT_TRUE(i.scripts);
	EXPECT_EQ(i.scriptsVersion, "\"abc123\"");
	EXPECT_EQ(i.renderer, Renderer::Dxvk);
	EXPECT_TRUE(i.hrtf);

	const auto components = Components(i);
	for (const char* id : {"external.tweaks", "external.tweaks-exe", "external.tweaks-scripts", "external.d3d9-wrapper",
						   "external.dxvk", "external.openal-hrtf"})
		EXPECT_TRUE(components.count(id)) << id;
	EXPECT_FALSE(components.count("external.rtx-remix"));
	for (const auto& [id, version] : components) EXPECT_EQ(version.ToString(), "1.0.0") << id;

	std::string log;
	for (const std::string& line : Describe(i)) log += line + "\n";
	EXPECT_NE(log.find("changes found"), std::string::npos);
	EXPECT_NE(log.find("code cave"), std::string::npos);
	EXPECT_NE(log.find("'steam'"), std::string::npos);
	EXPECT_NE(log.find("abc123"), std::string::npos);
	EXPECT_NE(log.find("DXVK"), std::string::npos);
	EXPECT_NE(log.find("HRTF"), std::string::npos);
}

TEST_F(Game, ScriptsAloneAreAnInstall)
{
	Write(exe, BuildPe({Text()}));
	Write(dir / "TdGame" / "CookedPC" / "MirrorsEdgeTweaksScripts.u", std::string("package"));
	const Install i = Inspect(dir);
	EXPECT_TRUE(i.Patched());
	EXPECT_TRUE(i.scriptsVersion.empty());
	const auto components = Components(i);
	EXPECT_TRUE(components.count("external.tweaks"));
	EXPECT_TRUE(components.count("external.tweaks-scripts"));
	EXPECT_FALSE(components.count("external.tweaks-exe"));
}

TEST_F(Game, AWrapperAloneIsNotTweaks)
{
	// d3d9.dll and the audio proxy may be someone else's: only the exe and the scripts say Tweaks was here
	Write(exe, BuildPe({Text()}));
	Write(binaries / "d3d9.dll", std::string("ReShade"));
	const Install i = Inspect(dir);
	EXPECT_FALSE(i.Patched());
	const auto components = Components(i);
	EXPECT_TRUE(components.count("external.d3d9-wrapper"));
	EXPECT_FALSE(components.count("external.tweaks"));
}

TEST_F(Game, AnUnreadableExeIsSaidInTheLog)
{
	const Install i = Inspect(dir);		// No exe at all
	EXPECT_FALSE(i.exe.readable);
	std::string log;
	for (const std::string& line : Describe(i)) log += line;
	EXPECT_NE(log.find("couldn't be read"), std::string::npos);
}
