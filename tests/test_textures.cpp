// Texture replacement, the file side (loader/src/runtime/content/texture_files.cpp): encoding a mod's image into the game's formats,
// and rewriting a real map package with a replaced texture. The package tests use the game's files (like
// test_unreallib.cpp) and are skipped without them.

#include "detect.h"
#include "runtime/content/resource_pack.h"
#include "runtime/content/texture_files.h"

#include <UnrealLib/UnrealLib.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>

namespace fs = std::filesystem;
using namespace UnrealLib;
using namespace mirage::textures;
using Assets::PixelFormat;

namespace
{
	fs::path FindCookedPC()
	{
		if (const char* dir = std::getenv("UNREALLIB_MIRRORSEDGE_DIR"); dir && *dir) return dir;
		for (const auto& install : detect::FindInstalls()) {
			const fs::path cooked = install.exe.parent_path().parent_path() / "TdGame" / "CookedPC";
			if (fs::exists(cooked / "Core.u")) return cooked;
		}
		return {};
	}

	// A picture with smooth gradients, hard edges and an alpha ramp: what DXT is built for, and easy to tell apart
	Assets::Image TestImage(std::uint32_t w, std::uint32_t h)
	{
		Assets::Image img = Assets::Image::create(w, h);
		for (std::uint32_t y = 0; y < h; ++y)
			for (std::uint32_t x = 0; x < w; ++x) {
				std::uint8_t* p = img.at(x, y);
				p[0] = static_cast<std::uint8_t>(x * 255 / std::max(1u, w - 1));
				p[1] = static_cast<std::uint8_t>(y * 255 / std::max(1u, h - 1));
				p[2] = (x / 8 + y / 8) % 2 ? 200 : 40;
				p[3] = static_cast<std::uint8_t>(255 - x * 255 / std::max(1u, w - 1));
			}
		return img;
	}

	// Largest difference of one channel between two images (alpha only if `alpha`)
	int MaxError(const Assets::Image& a, const Assets::Image& b, bool alpha)
	{
		int worst = 0;
		for (std::size_t i = 0; i < a.rgba.size(); ++i) {
			if (!alpha && i % 4 == 3) continue;
			worst = std::max(worst, std::abs(int(a.rgba[i]) - int(b.rgba[i])));
		}
		return worst;
	}

	Assets::Image Decode(const Mip& m, PixelFormat f)
	{
		return Assets::decode_pixels(m.data, f, static_cast<std::uint32_t>(m.width), static_cast<std::uint32_t>(m.height));
	}
}

TEST(Textures, EncodesEveryGameFormat)
{
	const Assets::Image img = TestImage(64, 32);
	struct Case { PixelFormat format; int colourError, alphaError; };
	// DXT: 5:6:5 endpoints with 2 interpolated colours; DXT3 alpha is 4 bits; ARGB is exact
	for (const Case& c : {Case{PixelFormat::DXT1, 40, -1}, Case{PixelFormat::DXT3, 40, 17}, Case{PixelFormat::DXT5, 40, 12},
						  Case{PixelFormat::A8R8G8B8, 0, 0}}) {
		SCOPED_TRACE(std::string(Assets::to_string(c.format)));
		const auto data = EncodeSurface(img.rgba.data(), 64, 32, c.format);
		EXPECT_EQ(data.size(), *Assets::surface_size(c.format, 64, 32));
		const Assets::Image back = Assets::decode_pixels(data, c.format, 64, 32);
		EXPECT_LE(MaxError(img, back, false), c.colourError);
		if (c.alphaError >= 0) {
			int alpha = 0;
			for (std::size_t i = 3; i < img.rgba.size(); i += 4) alpha = std::max(alpha, std::abs(int(img.rgba[i]) - int(back.rgba[i])));
			EXPECT_LE(alpha, c.alphaError);
		}
	}
	// G8: luminance
	const auto g8 = EncodeSurface(img.rgba.data(), 64, 32, PixelFormat::G8);
	ASSERT_EQ(g8.size(), 64u * 32u);
	EXPECT_EQ(static_cast<int>(g8[0]), (img.rgba[0] * 77 + img.rgba[1] * 150 + img.rgba[2] * 29) >> 8);

	EXPECT_THROW((void)EncodeSurface(img.rgba.data(), 64, 32, PixelFormat::BC5), std::runtime_error);
}

// A large surface is encoded in bands of block rows on several threads: every block must come out exactly as it does
// encoded on its own (a 4x4 surface is a single block, on one thread)
TEST(Textures, ThreadedEncodeMatchesBlockByBlock)
{
	constexpr int kSize = 512;	// 128 block rows: several bands
	Assets::Image img = TestImage(kSize, kSize);
	for (const PixelFormat f : {PixelFormat::DXT1, PixelFormat::DXT3, PixelFormat::DXT5}) {
		SCOPED_TRACE(std::string(Assets::to_string(f)));
		const std::size_t blockBytes = f == PixelFormat::DXT1 ? 8 : 16;
		const auto whole = EncodeSurface(img.rgba.data(), kSize, kSize, f);
		ASSERT_EQ(whole.size(), blockBytes * (kSize / 4) * (kSize / 4));
		std::uint8_t block[64];
		int mismatched = 0;
		for (int by = 0; by < kSize / 4; ++by)
			for (int bx = 0; bx < kSize / 4; ++bx) {
				for (int y = 0; y < 4; ++y)
					std::memcpy(block + y * 16, img.at(static_cast<std::uint32_t>(bx * 4), static_cast<std::uint32_t>(by * 4 + y)), 16);
				const auto one = EncodeSurface(block, 4, 4, f);
				const std::size_t at = (static_cast<std::size_t>(by) * (kSize / 4) + bx) * blockBytes;
				mismatched += std::memcmp(one.data(), whole.data() + at, blockBytes) != 0;
			}
		EXPECT_EQ(mismatched, 0);
	}
}

TEST(Textures, BuildsAFullMipChain)
{
	const Assets::Image img = TestImage(16, 4);
	const Encoded enc = EncodeChain(img.rgba.data(), 16, 4, PixelFormat::DXT1);
	ASSERT_EQ(enc.mips.size(), 5u);	// 16x4, 8x2, 4x1, 2x1, 1x1
	const int sizes[][2] = {{16, 4}, {8, 2}, {4, 1}, {2, 1}, {1, 1}};
	for (std::size_t i = 0; i < enc.mips.size(); ++i) {
		EXPECT_EQ(enc.mips[i].width, sizes[i][0]);
		EXPECT_EQ(enc.mips[i].height, sizes[i][1]);
		EXPECT_EQ(enc.mips[i].data.size(), 8u * std::max(1, sizes[i][0] / 4) * std::max(1, sizes[i][1] / 4));
	}
	// A flat colour stays that colour down the chain
	Assets::Image flat = Assets::Image::create(8, 8);
	for (std::size_t i = 0; i < flat.rgba.size(); i += 4) flat.rgba[i] = 255, flat.rgba[i + 3] = 255;
	const Encoded red = EncodeChain(flat.rgba.data(), 8, 8, PixelFormat::A8R8G8B8);
	const Assets::Image last = Decode(red.mips.back(), PixelFormat::A8R8G8B8);
	EXPECT_EQ(last.rgba, (std::vector<std::uint8_t>{255, 0, 0, 255}));

	EXPECT_THROW((void)EncodeChain(img.rgba.data(), 12, 4, PixelFormat::DXT1), std::runtime_error);	// Not a power of two
}

// An image whose sides aren't powers of two (a 12x5 TGA: red left half, green right half) is resampled to the
// nearest (8x4), its halves kept
TEST(Textures, ResamplesOtherSizesToPowersOfTwo)
{
	std::vector<std::byte> tga(18, std::byte{0});
	tga[2] = std::byte{2};
	tga[12] = std::byte{12};
	tga[14] = std::byte{5};
	tga[16] = std::byte{32};
	tga[17] = std::byte{0x28};		// Top-left origin, 8 alpha bits
	for (int y = 0; y < 5; ++y)
		for (int x = 0; x < 12; ++x) {
			const bool left = x < 6;
			for (const int v : {0, left ? 0 : 255, left ? 255 : 0, 255}) tga.push_back(static_cast<std::byte>(v));	// B G R A
		}
	const Encoded enc = EncodeImage(tga, false, PixelFormat::A8R8G8B8);
	ASSERT_FALSE(enc.mips.empty());
	EXPECT_EQ(enc.mips[0].width, 8);
	EXPECT_EQ(enc.mips[0].height, 4);
	const Assets::Image top = Decode(enc.mips[0], PixelFormat::A8R8G8B8);
	EXPECT_EQ(top.rgba[0], 255);					// Left: red
	EXPECT_EQ(top.rgba[1], 0);
	EXPECT_EQ(top.rgba[7 * 4 + 1], 255);			// Right: green
	EXPECT_EQ(top.rgba[7 * 4 + 0], 0);
}

TEST(Textures, ReadsDds)
{
	const Assets::Image img = TestImage(32, 16);
	const Encoded enc = EncodeChain(img.rgba.data(), 32, 16, PixelFormat::DXT5);
	std::vector<std::vector<std::byte>> surfaces;
	for (const Mip& m : enc.mips) surfaces.push_back(m.data);
	const auto dds = Assets::encode_dds(Assets::DdsFormat::DXT5, 32, 16, surfaces);
	const Encoded back = ParseDds(dds);
	EXPECT_EQ(back.format, PixelFormat::DXT5);
	ASSERT_EQ(back.mips.size(), enc.mips.size());
	for (std::size_t i = 0; i < enc.mips.size(); ++i) EXPECT_EQ(back.mips[i].data, enc.mips[i].data);

	std::vector<std::byte> junk(200, std::byte{1});
	EXPECT_THROW((void)ParseDds(junk), std::runtime_error);
}

TEST(Textures, PathsAreLowercaseWithDots)
{
	EXPECT_EQ(NormalizePath("B_C_01/Facade.T_X"), "b_c_01.facade.t_x");
}

// A real map: the header-only scan finds the same textures as a full load, and a rewritten copy holds the new texture
// (NeverStream, every mip inline, the image's size) while every other export is byte for byte the same.
TEST(Textures, RewritesAMapPackage)
{
	const fs::path cooked = FindCookedPC();
	if (cooked.empty()) GTEST_SKIP() << "Mirror's Edge not found";

	// The smallest Prologue package with a texture copied in from another package
	std::vector<fs::path> maps;
	for (const auto& e : fs::directory_iterator(cooked / "Maps" / "SP01")) maps.push_back(e.path());
	std::sort(maps.begin(), maps.end(), [](const fs::path& a, const fs::path& b) { return fs::file_size(a) < fs::file_size(b); });
	fs::path file;
	std::string target;
	for (const fs::path& m : maps) {
		// A texture (the scan lists static meshes too)
		Package p = Package::open(m);
		for (std::size_t i = 0; i < p.exports().size() && target.empty(); ++i) {
			const ObjectIndex idx = ObjectIndex::from_export(i);
			if (!Assets::is_texture2d_class(p.class_name(idx))) continue;
			const std::string t = mirage::textures::NormalizePath(p.object_path(idx));
			if (t.rfind(mirage::textures::NormalizePath(m.stem().string()) + ".", 0) != 0) target = t;
		}
		if (!target.empty()) { file = m; break; }
	}
	ASSERT_FALSE(target.empty()) << "no Prologue package has a copied texture";
	SCOPED_TRACE(file.filename().string() + ": " + target);

	// The scan agrees with a full load
	Package original = Package::open(file);
	std::set<std::string> full;
	for (std::size_t i = 0; i < original.exports().size(); ++i)
		if (const std::string cls = original.class_name(ObjectIndex::from_export(i));
			Assets::is_texture2d_class(cls) || cls == "StaticMesh" || cls == "SkeletalMesh" || cls == "SoundNodeWave")
			full.insert(original.object_path(ObjectIndex::from_export(i)));
	const auto scanned = ScanReplaceable(file);
	EXPECT_EQ(scanned.size(), full.size());

	// Replace it with a 64x32 picture
	const fs::path png = fs::temp_directory_path() / "mirage_test_replacement.png";
	const Assets::Image img = TestImage(64, 32);
	img.save_png(png);
	const Overlay overlay = BuildOverlay(file, {{target, png}});
	fs::remove(png);
	ASSERT_TRUE(overlay.problems.empty()) << overlay.problems.front();
	ASSERT_EQ(overlay.replaced, std::vector<std::string>{target});

	Linker linker;
	linker.add_search_path(cooked);
	Package rewritten;
	rewritten.load_from_memory(overlay.bytes, original.name());
	EXPECT_FALSE(rewritten.summary().is_compressed());		// Uncompressed: quick to write while the game waits
	EXPECT_EQ(rewritten.summary().package_flags & PackageFlag::Compressed, 0u) << "the flag must say so too";
	EXPECT_EQ(rewritten.summary().package_flags | PackageFlag::Compressed,
			  original.summary().package_flags | PackageFlag::Compressed);	// Nothing else changed
	ASSERT_EQ(rewritten.exports().size(), original.exports().size());
	const Package& added = linker.add(std::move(rewritten));

	// The replaced export: a texture named like the target's last part, whose outer chain ends the target's path
	const std::string leaf = target.substr(target.rfind('.') + 1);
	std::size_t replacedIndex = SIZE_MAX;
	for (std::size_t i = 0; i < added.exports().size(); ++i) {
		const ObjectIndex idx = ObjectIndex::from_export(i);
		if (Assets::is_texture2d_class(added.class_name(idx)) && NormalizePath(added.object_name(idx)) == leaf &&
			target.ends_with(NormalizePath(added.object_path(idx)))) {
			replacedIndex = i;
			continue;
		}
		const auto a = added.export_data(i), b = original.export_data(i);
		EXPECT_TRUE(std::equal(a.begin(), a.end(), b.begin(), b.end())) << "export " << i << " changed";
	}
	ASSERT_NE(replacedIndex, SIZE_MAX);

	const Assets::Texture2D tex = Assets::read_texture2d(linker, ObjectRef{&added, ObjectIndex::from_export(replacedIndex)});
	EXPECT_EQ(tex.size_x, 64);
	EXPECT_EQ(tex.size_y, 32);
	EXPECT_EQ(tex.properties.get_bool("NeverStream"), std::optional<bool>(true));
	EXPECT_EQ(tex.properties.get_int("MipTailBaseIdx"), std::optional<std::int32_t>(6));
	ASSERT_EQ(tex.mips.size(), 7u);
	for (const auto& m : tex.mips) {
		EXPECT_TRUE(m.data.is_inline());
		EXPECT_FALSE(m.data.offset_mismatch()) << "bulk data offset " << m.data.offset_in_file << " vs " << m.data.payload_offset;
	}
	const Assets::Image back = Assets::decode_mip(added, tex, 0);
	EXPECT_EQ(back.width, 64u);
	EXPECT_LE(MaxError(img, back, false), 40);
}

TEST(SoundOverlays, ReplacesCookedWave)
{
	const fs::path cooked = FindCookedPC();
	if (cooked.empty()) GTEST_SKIP() << "Mirror's Edge not found";
	const std::string target = "a_ambience_construction.hammering_raw.a_ambience_construction_hammering_02";
	const fs::path file = cooked / "Maps/SP01/Edge_Pt1_Aud.me1";
	ASSERT_TRUE(fs::is_regular_file(file)) << file;
	const auto scanned = ScanReplaceable(file);
	ASSERT_NE(std::find(scanned.begin(), scanned.end(), target), scanned.end());

	// A 125 ms mono tone generated at 24 kHz with FFmpeg's sine source and Vorbis encoder.
	const fs::path ogg = fs::path(__FILE__).parent_path() / "mods/sound-lua/sounds/overlay-tone.ogg";
	const auto overlay = BuildOverlay(file, {{target, ogg}});
	ASSERT_TRUE(overlay.problems.empty()) << overlay.problems.front();
	ASSERT_EQ(overlay.replaced, std::vector<std::string>{target});

	const Package original = Package::open(file);
	Package rewritten;
	rewritten.load_from_memory(overlay.bytes, original.name());
	ASSERT_EQ(rewritten.exports().size(), original.exports().size());
	Linker linker;
	linker.add_search_path(cooked);
	const Package& added = linker.add(std::move(rewritten));
	const auto leaf = target.substr(target.rfind('.') + 1);
	std::optional<Assets::SoundWave> wave;
	for (std::size_t i = 0; i < added.exports().size(); ++i) {
		const auto index = ObjectIndex::from_export(i);
		if (added.class_name(index) == "SoundNodeWave" && NormalizePath(added.object_name(index)) == leaf) {
			wave = Assets::read_sound_wave(linker, {&added, index});
		} else {
			const auto before = original.export_data(i), after = added.export_data(i);
			EXPECT_TRUE(std::equal(before.begin(), before.end(), after.begin(), after.end())) << "export " << i;
		}
	}
	ASSERT_TRUE(wave);
	EXPECT_EQ(wave->channels, 1);
	EXPECT_EQ(wave->sample_rate, 24000);
	EXPECT_FLOAT_EQ(wave->duration, 0.125f);
	EXPECT_FALSE(wave->raw_data.has_payload());
	EXPECT_TRUE(wave->compressed_pc.is_inline());
	EXPECT_FALSE(wave->compressed_pc.offset_mismatch());
	const auto extracted = Assets::extract_sound(added, *wave);
	ASSERT_TRUE(extracted);
	EXPECT_EQ(extracted->container, Assets::AudioContainer::Ogg);
	std::ifstream source(ogg, std::ios::binary);
	const std::vector<char> expected((std::istreambuf_iterator<char>(source)), {});
	EXPECT_TRUE(std::equal(extracted->bytes.begin(), extracted->bytes.end(), expected.begin(), expected.end(),
						   [](std::byte a, char b) { return std::to_integer<char>(a) == b; }));

	const auto invalid = BuildOverlay(file, {{target, ogg.parent_path() / "tone.wav"}});
	EXPECT_TRUE(invalid.replaced.empty());
	EXPECT_TRUE(invalid.bytes.empty());
	ASSERT_EQ(invalid.problems.size(), 1u);
	EXPECT_NE(invalid.problems.front().find(".ogg"), std::string::npos);
}

namespace
{
	struct StreamableTarget
	{
		fs::path file;
		std::string target;
	};

	StreamableTarget FindStreamableTexture(const fs::path& cooked)
	{
		std::vector<fs::path> maps;
		for (const auto& e : fs::directory_iterator(cooked / "Maps" / "SP01")) maps.push_back(e.path());
		std::sort(maps.begin(), maps.end(), [](const fs::path& a, const fs::path& b) { return fs::file_size(a) < fs::file_size(b); });
		for (const fs::path& m : maps) {
			Linker linker;
			linker.add_search_path(cooked);
			const Package& p = linker.load(m);
			const std::string pkgPrefix = NormalizePath(m.stem().string()) + ".";
			for (std::size_t i = 0; i < p.exports().size(); ++i) {
				const ObjectIndex idx = ObjectIndex::from_export(i);
				if (p.class_name(idx) != "Texture2D") continue;
				const std::string t = NormalizePath(p.object_path(idx));
				if (t.rfind(pkgPrefix, 0) == 0) continue;
				const Assets::Texture2D tex = Assets::read_texture2d(linker, ObjectRef{&p, idx});
				if (tex.properties.get_bool("NeverStream").value_or(false)) continue;
				return {m, t};
			}
		}
		return {};
	}

	struct TempDirGuard
	{
		fs::path dir;
		explicit TempDirGuard(const char* name) : dir(fs::temp_directory_path() / name)
		{
			std::error_code ec;
			fs::remove_all(dir, ec);
			fs::create_directories(dir);
		}
		~TempDirGuard()
		{
			std::error_code ec;
			fs::remove_all(dir, ec);
		}
	};

	std::size_t FindExportByPath(const Package& pkg, const std::string& target)
	{
		const std::string leaf = target.substr(target.rfind('.') + 1);
		for (std::size_t i = 0; i < pkg.exports().size(); ++i) {
			const ObjectIndex idx = ObjectIndex::from_export(i);
			if (Assets::is_texture2d_class(pkg.class_name(idx)) && NormalizePath(pkg.object_name(idx)) == leaf &&
				target.ends_with(NormalizePath(pkg.object_path(idx)))) {
				return i;
			}
		}
		return SIZE_MAX;
	}
}

TEST(Textures, BuildOverlayStreamedPackTexture)
{
	const fs::path cooked = FindCookedPC();
	if (cooked.empty()) GTEST_SKIP() << "Mirror's Edge not found";

	const StreamableTarget found = FindStreamableTexture(cooked);
	ASSERT_FALSE(found.target.empty()) << "no Prologue package has a streamable copied Texture2D";
	SCOPED_TRACE(found.file.filename().string() + ": " + found.target);

	const TempDirGuard tmp("mirage_test_pack_streamed");
	const fs::path mrpPath = tmp.dir / "streamed.mrp";

	const Assets::Image img = TestImage(256, 256);
	const Encoded enc = EncodeChain(img.rgba.data(), 256, 256, PixelFormat::DXT1);
	ASSERT_EQ(enc.mips.size(), 9u);

	{
		mirage::packs::PackMetadata meta;
		meta.id = "test-streamed";
		meta.name = "Test Streamed Pack";
		meta.author = "Mirage Tests";
		meta.version = "1.0.0";
		mirage::packs::PackWriter writer(mrpPath, std::move(meta));
		writer.AddTexture(found.target, enc, 0, 64);
		writer.Finish();
	}

	auto reader = std::make_shared<const mirage::packs::PackReader>(mirage::packs::PackReader::Open(mrpPath));
	const mirage::packs::TextureEntry* entry = reader->FindTexture(found.target);
	ASSERT_NE(entry, nullptr);
	ASSERT_EQ(entry->mips.size(), 9u);
	ASSERT_EQ(entry->firstInlineMip, 2u);

	Replacement rep;
	rep.path = found.target;
	rep.pack = PackTextureRef{reader, entry};

	const Overlay overlay = BuildOverlay(found.file, {rep});
	ASSERT_TRUE(overlay.problems.empty()) << overlay.problems.front();
	ASSERT_EQ(overlay.replaced, std::vector<std::string>{found.target});

	const Package original = Package::open(found.file);
	Linker linker;
	linker.add_search_path(cooked);
	Package rewritten;
	rewritten.load_from_memory(overlay.bytes, original.name());
	const Package& added = linker.add(std::move(rewritten));

	const std::size_t replacedIndex = FindExportByPath(added, found.target);
	ASSERT_NE(replacedIndex, SIZE_MAX);

	const Assets::Texture2D tex = Assets::read_texture2d(linker, ObjectRef{&added, ObjectIndex::from_export(replacedIndex)});
	EXPECT_EQ(tex.size_x, 256);
	EXPECT_EQ(tex.size_y, 256);
	EXPECT_EQ(tex.format, PixelFormat::DXT1);
	ASSERT_EQ(tex.mips.size(), 9u);
	EXPECT_EQ(tex.properties.get_bool("NeverStream"), std::optional<bool>(false));
	EXPECT_EQ(tex.properties.get_int("LODBias"), std::optional<std::int32_t>(0));
	EXPECT_EQ(tex.texture_file_cache, reader->VirtualTfcName(0));
	EXPECT_EQ(tex.properties.get_name("TextureFileCacheName"), std::optional<std::string>(reader->VirtualTfcName(0)));

	for (std::size_t i = 0; i < 2; ++i) {
		EXPECT_NE(tex.mips[i].data.flags & BulkDataFlag::StoreInSeparateFile, 0u) << "mip " << i;
		EXPECT_EQ(tex.mips[i].data.size_on_disk, static_cast<std::int32_t>(entry->mips[i].byteSize)) << "mip " << i;
		EXPECT_EQ(tex.mips[i].data.offset_in_file, static_cast<std::int32_t>(entry->mips[i].offset)) << "mip " << i;
	}
	for (std::size_t i = 2; i < 9; ++i) {
		EXPECT_EQ(tex.mips[i].data.flags & BulkDataFlag::StoreInSeparateFile, 0u) << "mip " << i;
		EXPECT_TRUE(tex.mips[i].data.is_inline()) << "mip " << i;
		EXPECT_FALSE(tex.mips[i].data.offset_mismatch()) << "mip " << i;
		const auto expected = reader->ReadMip(entry->mips[i]);
		const auto actual = Assets::load_mip(added, tex, i);
		EXPECT_EQ(actual, expected) << "mip " << i;
	}
}

TEST(Textures, BuildOverlayNonStreamablePackTexture)
{
	const fs::path cooked = FindCookedPC();
	if (cooked.empty()) GTEST_SKIP() << "Mirror's Edge not found";

	const StreamableTarget found = FindStreamableTexture(cooked);
	ASSERT_FALSE(found.target.empty()) << "no Prologue package has a streamable copied Texture2D";
	SCOPED_TRACE(found.file.filename().string() + ": " + found.target);

	const TempDirGuard tmp("mirage_test_pack_nonstreamable");
	const fs::path mrpPath = tmp.dir / "nonstreamable.mrp";

	const Assets::Image img = TestImage(256, 256);
	const Encoded enc = EncodeChain(img.rgba.data(), 256, 256, PixelFormat::DXT1);
	ASSERT_EQ(enc.mips.size(), 9u);

	{
		mirage::packs::PackMetadata meta;
		meta.id = "test-nonstreamable";
		meta.name = "Test Non-Streamable Pack";
		meta.author = "Mirage Tests";
		meta.version = "1.0.0";
		mirage::packs::PackWriter writer(mrpPath, std::move(meta));
		writer.AddTexture(found.target, enc, mirage::packs::kTexFlagForceNeverStream, 64);
		writer.Finish();
	}

	auto reader = std::make_shared<const mirage::packs::PackReader>(mirage::packs::PackReader::Open(mrpPath));
	const mirage::packs::TextureEntry* entry = reader->FindTexture(found.target);
	ASSERT_NE(entry, nullptr);
	ASSERT_EQ(entry->mips.size(), 9u);

	Replacement rep;
	rep.path = found.target;
	rep.pack = PackTextureRef{reader, entry};

	const Overlay overlay = BuildOverlay(found.file, {rep});
	ASSERT_TRUE(overlay.problems.empty()) << overlay.problems.front();
	ASSERT_EQ(overlay.replaced, std::vector<std::string>{found.target});

	const Package original = Package::open(found.file);
	Linker linker;
	linker.add_search_path(cooked);
	Package rewritten;
	rewritten.load_from_memory(overlay.bytes, original.name());
	const Package& added = linker.add(std::move(rewritten));

	const std::size_t replacedIndex = FindExportByPath(added, found.target);
	ASSERT_NE(replacedIndex, SIZE_MAX);

	const Assets::Texture2D tex = Assets::read_texture2d(linker, ObjectRef{&added, ObjectIndex::from_export(replacedIndex)});
	EXPECT_EQ(tex.size_x, 256);
	EXPECT_EQ(tex.size_y, 256);
	EXPECT_EQ(tex.format, PixelFormat::DXT1);
	ASSERT_EQ(tex.mips.size(), 9u);
	EXPECT_EQ(tex.properties.get_bool("NeverStream"), std::optional<bool>(true));
	EXPECT_EQ(tex.properties.get_int("LODBias"), std::optional<std::int32_t>(0));
	EXPECT_TRUE(tex.texture_file_cache.empty());

	for (std::size_t i = 0; i < 9; ++i) {
		EXPECT_EQ(tex.mips[i].data.flags & BulkDataFlag::StoreInSeparateFile, 0u) << "mip " << i;
		EXPECT_TRUE(tex.mips[i].data.is_inline()) << "mip " << i;
		EXPECT_FALSE(tex.mips[i].data.offset_mismatch()) << "mip " << i;
	}
	const auto expectedMip0 = reader->ReadMip(entry->mips[0]);
	const auto actualMip0 = Assets::load_mip(added, tex, 0);
	EXPECT_EQ(actualMip0, expectedMip0);
}
