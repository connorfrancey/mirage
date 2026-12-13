#include "pack_scan.h"
#include "runtime/content/resource_pack.h"
#include "runtime/content/texture_files.h"

#include <UnrealLib/Assets/Image.hpp>
#include <UnrealLib/Assets/Texture.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <regex>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace mirage::packs;
using namespace mirage::textures;
using UnrealLib::Assets::PixelFormat;

namespace
{
	struct TempDir
	{
		fs::path path;

		explicit TempDir(const char* tag)
		{
			path = fs::temp_directory_path() / (std::string("mirage_test_rp_") + tag);
			std::error_code ec;
			fs::remove_all(path, ec);
			fs::create_directories(path);
		}

		~TempDir()
		{
			std::error_code ec;
			fs::remove_all(path, ec);
		}
	};

	std::vector<std::uint8_t> MakeTestRgba(int w, int h, std::uint8_t seed)
	{
		std::vector<std::uint8_t> rgba(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u);
		for (int y = 0; y < h; ++y) {
			for (int x = 0; x < w; ++x) {
				const std::size_t i = (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)) * 4u;
				rgba[i + 0] = static_cast<std::uint8_t>((x * 7 + seed * 31) & 0xFF);
				rgba[i + 1] = static_cast<std::uint8_t>((y * 11 + seed * 17) & 0xFF);
				rgba[i + 2] = static_cast<std::uint8_t>(((x ^ y) + seed * 53) & 0xFF);
				rgba[i + 3] = static_cast<std::uint8_t>(255 - ((x + y + seed) & 0x7F));
			}
		}
		return rgba;
	}

	Encoded MakeEncoded(int w, int h, PixelFormat format, std::uint8_t seed)
	{
		const auto rgba = MakeTestRgba(w, h, seed);
		return EncodeChain(rgba.data(), w, h, format);
	}

	void WriteU8(std::vector<std::byte>& buf, std::uint8_t v)
	{
		buf.push_back(static_cast<std::byte>(v));
	}

	void WriteU16(std::vector<std::byte>& buf, std::uint16_t v)
	{
		buf.push_back(static_cast<std::byte>(v & 0xFFu));
		buf.push_back(static_cast<std::byte>((v >> 8) & 0xFFu));
	}

	void WriteU32(std::vector<std::byte>& buf, std::uint32_t v)
	{
		for (int i = 0; i < 4; ++i)
			buf.push_back(static_cast<std::byte>((v >> (i * 8)) & 0xFFu));
	}

	void WriteU64(std::vector<std::byte>& buf, std::uint64_t v)
	{
		for (int i = 0; i < 8; ++i)
			buf.push_back(static_cast<std::byte>((v >> (i * 8)) & 0xFFu));
	}

	void WriteString(std::vector<std::byte>& buf, std::string_view s)
	{
		WriteU32(buf, static_cast<std::uint32_t>(s.size()));
		for (char c : s) buf.push_back(static_cast<std::byte>(static_cast<unsigned char>(c)));
	}
}

TEST(ResourcePack, RoundTripSingleShard)
{
	TempDir tmp("roundtrip");
	const fs::path mrpPath = tmp.path / "hd_test.mrp";

	PackMetadata meta;
	meta.id = "hd-test-pack";
	meta.name = "HD Test Pack";
	meta.author = "Mirage";
	meta.version = "1.2.3";
	meta.description = "Round-trip verification pack";

	const Encoded texDxt1 = MakeEncoded(128, 128, PixelFormat::DXT1, 1);
	const Encoded texDxt5 = MakeEncoded(256, 128, PixelFormat::DXT5, 2);
	const Encoded texArgb = MakeEncoded(32, 32, PixelFormat::A8R8G8B8, 3);

	PackIndex written;
	{
		PackWriter writer(mrpPath, meta);
		// Intentionally add out of alphabetical order and with mixed case to verify normalization & sorting
		writer.AddTexture("Z_Pkg.Group.T_Albedo_D", texDxt1, kTexFlagSrgb, 64);
		writer.AddTexture("A_Pkg.UI.T_Icon", texArgb, kTexFlagForceNeverStream, 64);
		writer.AddTexture("M_Pkg.Walls.T_Glass_A", texDxt5, kTexFlagSrgb, 64);
		written = writer.Finish();
	}

	ASSERT_EQ(written.shards.size(), 1u);
	ASSERT_EQ(written.textures.size(), 3u);
	EXPECT_NE(written.meta.packHash, 0u);
	EXPECT_EQ(written.textures[0].objectPath, "a_pkg.ui.t_icon");
	EXPECT_EQ(written.textures[1].objectPath, "m_pkg.walls.t_glass_a");
	EXPECT_EQ(written.textures[2].objectPath, "z_pkg.group.t_albedo_d");

	const VerifyResult verified = VerifyPack(mrpPath);
	EXPECT_TRUE(verified.ok) << (verified.errors.empty() ? "" : verified.errors.front());

	const PackReader reader = PackReader::Open(mrpPath);
	const PackIndex& idx = reader.Index();
	EXPECT_EQ(idx.meta.id, meta.id);
	EXPECT_EQ(idx.meta.name, meta.name);
	EXPECT_EQ(idx.meta.author, meta.author);
	EXPECT_EQ(idx.meta.version, meta.version);
	EXPECT_EQ(idx.meta.description, meta.description);
	EXPECT_EQ(idx.meta.packHash, written.meta.packHash);
	ASSERT_EQ(idx.shards.size(), 1u);
	EXPECT_EQ(idx.shards[0].filename, "hd_test_000.mrpd");
	EXPECT_TRUE(fs::exists(reader.ShardPath(0)));

	// Virtual TFC name format: "MirageRP_<packHash8hex>_<shard3dec>"
	const std::string tfcName = reader.VirtualTfcName(0);
	EXPECT_TRUE(std::regex_match(tfcName, std::regex("^MirageRP_[0-9a-f]{8}_000$"))) << "got: " << tfcName;

	// Lookup and verify each texture
	const TextureEntry* eIcon = reader.FindTexture("a_pkg.ui.t_icon");
	const TextureEntry* eGlass = reader.FindTexture("m_pkg.walls.t_glass_a");
	const TextureEntry* eAlbedo = reader.FindTexture("z_pkg.group.t_albedo_d");
	ASSERT_NE(eIcon, nullptr);
	ASSERT_NE(eGlass, nullptr);
	ASSERT_NE(eAlbedo, nullptr);
	EXPECT_EQ(reader.FindTexture("nonexistent.texture"), nullptr);

	// Check dimensions, formats, flags, and firstInlineMip (inlineThreshold = 64)
	EXPECT_EQ(eIcon->width, 32u);
	EXPECT_EQ(eIcon->height, 32u);
	EXPECT_EQ(eIcon->format, PixelFormat::A8R8G8B8);
	EXPECT_EQ(eIcon->flags, kTexFlagForceNeverStream);
	EXPECT_EQ(eIcon->firstInlineMip, 0u); // 32x32 <= 64

	EXPECT_EQ(eAlbedo->width, 128u);
	EXPECT_EQ(eAlbedo->height, 128u);
	EXPECT_EQ(eAlbedo->format, PixelFormat::DXT1);
	EXPECT_EQ(eAlbedo->flags, kTexFlagSrgb);
	EXPECT_EQ(eAlbedo->firstInlineMip, 1u); // mip 0 = 128x128, mip 1 = 64x64

	EXPECT_EQ(eGlass->width, 256u);
	EXPECT_EQ(eGlass->height, 128u);
	EXPECT_EQ(eGlass->format, PixelFormat::DXT5);
	EXPECT_EQ(eGlass->flags, kTexFlagSrgb);
	EXPECT_EQ(eGlass->firstInlineMip, 2u); // mip 0 = 256x128, mip 1 = 128x64, mip 2 = 64x32

	// Verify exact byte equality of every mip
	auto checkMips = [&](const TextureEntry& entry, const Encoded& expected) {
		ASSERT_EQ(entry.mips.size(), expected.mips.size());
		for (std::size_t i = 0; i < entry.mips.size(); ++i) {
			EXPECT_EQ(entry.mips[i].width, static_cast<std::uint16_t>(expected.mips[i].width));
			EXPECT_EQ(entry.mips[i].height, static_cast<std::uint16_t>(expected.mips[i].height));
			EXPECT_EQ(entry.mips[i].shardIndex, 0u);
			const std::vector<std::byte> bytes = reader.ReadMip(entry.mips[i]);
			EXPECT_EQ(bytes, expected.mips[i].data);
		}
	};

	checkMips(*eIcon, texArgb);
	checkMips(*eGlass, texDxt5);
	checkMips(*eAlbedo, texDxt1);
}

TEST(ResourcePack, ShardRolloverKeepsTextureAtomic)
{
	TempDir tmp("rollover");
	const fs::path mrpPath = tmp.path / "sharded.mrp";

	PackMetadata meta;
	meta.id = "sharded-pack";
	meta.name = "Sharded Pack";

	// 256x256 DXT1 with full mip chain is > 4096 bytes (~43.7 KB); even 64x64 DXT1 is ~2.7 KB.
	// Using 256x256 DXT1 with maxShardBytes = 4096 ensures each texture exceeds the cap and rolls into its own shard,
	// while all mips of each texture stay atomically in the same shard.
	const Encoded t1 = MakeEncoded(256, 256, PixelFormat::DXT1, 10);
	const Encoded t2 = MakeEncoded(256, 256, PixelFormat::DXT1, 20);
	const Encoded t3 = MakeEncoded(256, 256, PixelFormat::DXT1, 30);

	constexpr std::uint32_t kCap = 4096u;
	PackIndex written;
	{
		PackWriter writer(mrpPath, meta, kCap);
		writer.AddTexture("Pkg.Tex1", t1);
		writer.AddTexture("Pkg.Tex2", t2);
		writer.AddTexture("Pkg.Tex3", t3);
		written = writer.Finish();
	}

	ASSERT_GE(written.shards.size(), 2u);
	EXPECT_EQ(written.shards.size(), 3u);

	const VerifyResult verified = VerifyPack(mrpPath);
	EXPECT_TRUE(verified.ok) << (verified.errors.empty() ? "" : verified.errors.front());

	const PackReader reader = PackReader::Open(mrpPath);
	for (const TextureEntry& tex : reader.Index().textures) {
		ASSERT_FALSE(tex.mips.empty());
		const std::uint16_t shardIdx = tex.mips[0].shardIndex;
		ASSERT_LT(shardIdx, reader.Index().shards.size());
		const std::uint64_t shardSize = reader.Index().shards[shardIdx].byteSize;
		for (const MipRecord& mip : tex.mips) {
			EXPECT_EQ(mip.shardIndex, shardIdx);
			EXPECT_LE(static_cast<std::uint64_t>(mip.offset) + mip.byteSize, shardSize);
		}
	}

	// Verify exact mip readback across shards
	const TextureEntry* e2 = reader.FindTexture("pkg.tex2");
	ASSERT_NE(e2, nullptr);
	for (std::size_t i = 0; i < e2->mips.size(); ++i) {
		EXPECT_EQ(reader.ReadMip(e2->mips[i]), t2.mips[i].data);
	}
}

TEST(ResourcePack, VerifyRejectsMissingOrTruncatedShard)
{
	TempDir tmp("corrupt");
	const fs::path mrpPath = tmp.path / "corrupt_test.mrp";

	PackMetadata meta;
	meta.id = "corrupt-test";
	meta.name = "Corrupt Test";

	const Encoded tex = MakeEncoded(64, 64, PixelFormat::DXT1, 7);
	{
		PackWriter writer(mrpPath, meta);
		writer.AddTexture("Pkg.T_Check", tex);
		(void)writer.Finish();
	}

	const fs::path shard0 = tmp.path / "corrupt_test_000.mrpd";
	ASSERT_TRUE(fs::exists(shard0));

	// Case 1: Truncate shard 0
	{
		const std::uintmax_t origSize = fs::file_size(shard0);
		ASSERT_GT(origSize, 16u);
		fs::resize_file(shard0, origSize / 2);

		const VerifyResult vr = VerifyPack(mrpPath);
		EXPECT_FALSE(vr.ok);
		EXPECT_FALSE(vr.errors.empty());
		EXPECT_THROW((void)PackReader::Open(mrpPath), std::runtime_error);
	}

	// Case 2: Delete shard 0
	{
		fs::remove(shard0);
		const VerifyResult vr = VerifyPack(mrpPath);
		EXPECT_FALSE(vr.ok);
		EXPECT_FALSE(vr.errors.empty());
		EXPECT_THROW((void)PackReader::Open(mrpPath), std::runtime_error);
	}
}

TEST(ResourcePack, ReaderSkipsUnknownResourceKind)
{
	TempDir tmp("unknown_kind");
	const fs::path mrpPath = tmp.path / "future.mrp";
	const fs::path shard0Path = tmp.path / "future_000.mrpd";

	const Encoded tex = MakeEncoded(32, 32, PixelFormat::G8, 42);
	ASSERT_FALSE(tex.mips.empty());

	// Write raw shard 0 containing tex's mips
	std::vector<MipRecord> mipRecords;
	std::uint32_t offset = 0;
	{
		std::ofstream out(shard0Path, std::ios::binary);
		ASSERT_TRUE(out.good());
		for (const Mip& m : tex.mips) {
			MipRecord rec;
			rec.width = static_cast<std::uint16_t>(m.width);
			rec.height = static_cast<std::uint16_t>(m.height);
			rec.shardIndex = 0;
			rec.offset = offset;
			rec.byteSize = static_cast<std::uint32_t>(m.data.size());
			out.write(reinterpret_cast<const char*>(m.data.data()), static_cast<std::streamsize>(m.data.size()));
			offset += rec.byteSize;
			mipRecords.push_back(rec);
		}
	}

	// Hand-craft a v1 .mrp file with 1 valid Texture2D entry + 1 unknown entry (kind = 99, payloadMetaSize = 16)
	std::vector<std::byte> buf;
	// Header: "MRPK", version = 1, flags = 0
	buf.push_back(std::byte{'M'});
	buf.push_back(std::byte{'R'});
	buf.push_back(std::byte{'P'});
	buf.push_back(std::byte{'K'});
	WriteU32(buf, kFormatVersion);
	WriteU32(buf, 0u);

	// Metadata
	WriteString(buf, "future-pack");
	WriteString(buf, "Future Pack");
	WriteString(buf, "Author");
	WriteString(buf, "2.0.0");
	WriteString(buf, "Contains unknown kind 99");
	WriteU64(buf, 0x123456789ABCDEF0ull);

	// Shard table (1 shard)
	WriteU32(buf, 1u);
	WriteString(buf, "future_000.mrpd");
	WriteU64(buf, offset);
	WriteU64(buf, 0u); // hash unused by PackReader::Open

	// Entry table (2 entries: kind 1 Texture2D, kind 99 unknown)
	WriteU32(buf, 2u);

	// Entry 0: Texture2D
	WriteU8(buf, static_cast<std::uint8_t>(ResourceKind::Texture2D));
	WriteString(buf, "pkg.valid.t_gray");
	const std::uint32_t texPayloadSize = static_cast<std::uint32_t>(8u + 14u * mipRecords.size());
	WriteU32(buf, texPayloadSize);
	WriteU16(buf, 32u);
	WriteU16(buf, 32u);
	WriteU8(buf, static_cast<std::uint8_t>(PixelFormat::G8));
	WriteU8(buf, 0u);
	WriteU8(buf, static_cast<std::uint8_t>(mipRecords.size()));
	WriteU8(buf, 0u);
	for (const MipRecord& r : mipRecords) {
		WriteU16(buf, r.width);
		WriteU16(buf, r.height);
		WriteU16(buf, r.shardIndex);
		WriteU32(buf, r.offset);
		WriteU32(buf, r.byteSize);
	}

	// Entry 1: Unknown kind 99 with 16 arbitrary payload bytes
	WriteU8(buf, 99u);
	WriteString(buf, "pkg.future.some_sound");
	WriteU32(buf, 16u);
	for (std::uint8_t b = 0; b < 16; ++b) WriteU8(buf, static_cast<std::uint8_t>(0xA0u + b));

	{
		std::ofstream out(mrpPath, std::ios::binary);
		ASSERT_TRUE(out.good());
		out.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
	}

	const PackReader reader = PackReader::Open(mrpPath);
	ASSERT_EQ(reader.Index().textures.size(), 1u);
	const TextureEntry* entry = reader.FindTexture("pkg.valid.t_gray");
	ASSERT_NE(entry, nullptr);
	EXPECT_EQ(entry->format, PixelFormat::G8);
	EXPECT_EQ(entry->width, 32u);
	EXPECT_EQ(entry->height, 32u);
	ASSERT_EQ(entry->mips.size(), tex.mips.size());
	EXPECT_EQ(reader.ReadMip(entry->mips[0]), tex.mips[0].data);
}

namespace
{
	void WriteSolidPng(const fs::path& file, std::uint32_t w, std::uint32_t h, std::uint8_t alpha,
	                   bool singleTransparentPixel = false)
	{
		fs::create_directories(file.parent_path());
		auto img = UnrealLib::Assets::Image::create(w, h);
		for (std::uint32_t y = 0; y < h; ++y) {
			for (std::uint32_t x = 0; x < w; ++x) {
				std::uint8_t* p = img.at(x, y);
				p[0] = static_cast<std::uint8_t>((x * 5) & 0xFF);
				p[1] = static_cast<std::uint8_t>((y * 7) & 0xFF);
				p[2] = 180;
				p[3] = alpha;
			}
		}
		if (singleTransparentPixel && w > 0 && h > 0) {
			img.at(w / 2, h / 2)[3] = 128;
		}
		img.save_png(file);
	}
}

TEST(ResourcePack, PackScanNestedAndFlat)
{
	TempDir tmpNested("scan_nested");
	TempDir tmpFlat("scan_flat");

	const fs::path nestedFile = tmpNested.path / "Pkg" / "Grp" / "Tex.png";
	const fs::path flatFile = tmpFlat.path / "Pkg.Grp.Tex.png";
	WriteSolidPng(nestedFile, 16, 16, 255);
	WriteSolidPng(flatFile, 16, 16, 255);

	// Also drop a non-image file (e.g. manifest) to confirm it is ignored by scanning
	{
		std::ofstream mf(tmpNested.path / "mirage-textures.json");
		mf << "{}";
	}

	const auto nestedItems = mirage::pack_tool::ScanTextureDirectory(tmpNested.path);
	ASSERT_EQ(nestedItems.size(), 1u);
	EXPECT_EQ(nestedItems[0].objectPath, "pkg.grp.tex");
	EXPECT_FALSE(nestedItems[0].isDds);

	const auto flatItems = mirage::pack_tool::ScanTextureDirectory(tmpFlat.path);
	ASSERT_EQ(flatItems.size(), 1u);
	EXPECT_EQ(flatItems[0].objectPath, "pkg.grp.tex");
	EXPECT_FALSE(flatItems[0].isDds);
}

TEST(ResourcePack, PackScanRejectsDuplicates)
{
	TempDir tmp("scan_dup");
	const fs::path nestedFile = tmp.path / "Pkg" / "Grp" / "Tex.png";
	const fs::path flatFile = tmp.path / "Pkg.Grp.Tex.dds";
	WriteSolidPng(nestedFile, 16, 16, 255);
	{
		std::ofstream f(flatFile, std::ios::binary);
		f << "DDS ";
	}

	try {
		(void)mirage::pack_tool::ScanTextureDirectory(tmp.path);
		FAIL() << "Expected duplicate object path to throw";
	} catch (const std::runtime_error& ex) {
		const std::string msg = ex.what();
		EXPECT_NE(msg.find("pkg.grp.tex"), std::string::npos) << msg;
		EXPECT_NE(msg.find("Tex.png"), std::string::npos) << msg;
		EXPECT_NE(msg.find("Pkg.Grp.Tex.dds"), std::string::npos) << msg;
	}
}

TEST(ResourcePack, PackPrepareMaxSizeAndAutoAlpha)
{
	TempDir tmp("prepare");

	// 1. Non-PoT PNG (300x150) resamples to PoT (256x128)
	const fs::path nonPot = tmp.path / "nonpot.png";
	WriteSolidPng(nonPot, 300, 150, 255);
	{
		mirage::pack_tool::PrepareOptions opt;
		opt.targetFormat = PixelFormat::DXT1;
		opt.maxSize = 0;
		opt.autoAlpha = true;
		const Encoded enc = mirage::pack_tool::PrepareTextureImage(nonPot, opt);
		ASSERT_FALSE(enc.mips.empty());
		EXPECT_EQ(enc.mips.front().width, 256);
		EXPECT_EQ(enc.mips.front().height, 128);
		EXPECT_EQ(enc.format, PixelFormat::DXT1);
	}

	// 2. --max-size 128 clamps a 512x512 PNG down to 128x128
	const fs::path large = tmp.path / "large.png";
	WriteSolidPng(large, 512, 512, 255);
	{
		mirage::pack_tool::PrepareOptions opt;
		opt.targetFormat = PixelFormat::DXT1;
		opt.maxSize = 128;
		opt.autoAlpha = true;
		const Encoded enc = mirage::pack_tool::PrepareTextureImage(large, opt);
		ASSERT_FALSE(enc.mips.empty());
		EXPECT_EQ(enc.mips.front().width, 128);
		EXPECT_EQ(enc.mips.front().height, 128);
		EXPECT_EQ(enc.format, PixelFormat::DXT1);
	}

	// 3. --auto-alpha upgrades DXT1 -> DXT5 when any pixel has alpha < 255,
	//    keeps DXT1 when opaque, and keeps DXT1 when autoAlpha == false
	const fs::path opaque = tmp.path / "opaque.png";
	const fs::path withAlpha = tmp.path / "with_alpha.png";
	WriteSolidPng(opaque, 32, 32, 255, false);
	WriteSolidPng(withAlpha, 32, 32, 255, true);
	{
		mirage::pack_tool::PrepareOptions opt;
		opt.targetFormat = PixelFormat::DXT1;
		opt.autoAlpha = true;
		const Encoded encOpaque = mirage::pack_tool::PrepareTextureImage(opaque, opt);
		EXPECT_EQ(encOpaque.format, PixelFormat::DXT1);

		const Encoded encAlpha = mirage::pack_tool::PrepareTextureImage(withAlpha, opt);
		EXPECT_EQ(encAlpha.format, PixelFormat::DXT5);

		opt.autoAlpha = false;
		const Encoded encNoAuto = mirage::pack_tool::PrepareTextureImage(withAlpha, opt);
		EXPECT_EQ(encNoAuto.format, PixelFormat::DXT1);
	}
}
