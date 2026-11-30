#pragma once
/** @file
 * @ingroup mirage_assets
 * @brief Binary resource pack (.mrp / .mrpd) reader, writer, and verifier.
 */
// Pure C++20: no Windows or engine headers, so this links cleanly into Mirage.dll, mirage_pack, and unreallib_tests.

#include "runtime/content/texture_files.h"

#include <UnrealLib/Assets/Texture.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace mirage::packs
{
	enum class ResourceKind : std::uint8_t
	{
		Texture2D = 1,
	};

	constexpr std::uint32_t kFormatVersion = 1;
	constexpr std::uint32_t kDefaultMaxShardBytes = 1610612736u; // 1.5 GiB (well under UE3 signed int32 offset limit)
	constexpr std::uint8_t kTexFlagForceNeverStream = 1u << 0;
	constexpr std::uint8_t kTexFlagSrgb = 1u << 1;

	struct PackMetadata
	{
		std::string id;
		std::string name;
		std::string author;
		std::string version;
		std::string description;
		std::uint64_t packHash = 0;
	};

	struct ShardInfo
	{
		std::string filename;
		std::uint64_t byteSize = 0;
		std::uint64_t contentHash = 0; // FNV-1a 64-bit
	};

	struct MipRecord
	{
		std::uint16_t width = 0;
		std::uint16_t height = 0;
		std::uint16_t shardIndex = 0;
		std::uint32_t offset = 0;
		std::uint32_t byteSize = 0;
	};

	struct TextureEntry
	{
		std::string objectPath;
		std::uint16_t width = 0;
		std::uint16_t height = 0;
		UnrealLib::Assets::PixelFormat format = UnrealLib::Assets::PixelFormat::Unknown;
		std::uint8_t flags = 0;
		std::uint8_t firstInlineMip = 0;
		std::vector<MipRecord> mips;
	};

	struct PackIndex
	{
		PackMetadata meta;
		std::vector<ShardInfo> shards;
		std::vector<TextureEntry> textures; // sorted by objectPath
	};

	class PackWriter
	{
	public:
		explicit PackWriter(const std::filesystem::path& mrpPath, PackMetadata meta,
		                    std::uint32_t maxShardBytes = kDefaultMaxShardBytes);
		~PackWriter();

		PackWriter(const PackWriter&) = delete;
		PackWriter& operator=(const PackWriter&) = delete;
		PackWriter(PackWriter&&) noexcept = default;
		PackWriter& operator=(PackWriter&&) noexcept = default;

		void AddTexture(const std::string& objectPath, const textures::Encoded& encoded,
		                std::uint8_t flags = 0, int inlineThreshold = 64);

		PackIndex Finish();

	private:
		void OpenNextShard();
		void CloseCurrentShard();

		std::filesystem::path mrpPath_;
		std::filesystem::path dir_;
		std::string stem_;
		std::uint32_t maxShardBytes_ = kDefaultMaxShardBytes;
		PackIndex index_;
		std::unordered_set<std::string> seenPaths_;
		std::ofstream shardStream_;
		bool hasOpenShard_ = false;
		bool finished_ = false;
	};

	class PackReader
	{
	public:
		static PackReader Open(const std::filesystem::path& mrpPath);

		const PackIndex& Index() const { return index_; }
		const TextureEntry* FindTexture(std::string_view normalizedPath) const;
		std::vector<std::byte> ReadMip(const MipRecord& mip) const;
		std::filesystem::path ShardPath(std::uint16_t shardIndex) const;
		std::string VirtualTfcName(std::uint16_t shardIndex) const; // "MirageRP_<packHash8hex>_<shard3dec>"

	private:
		PackReader(std::filesystem::path mrpDir, PackIndex index);

		std::filesystem::path mrpDir_;
		PackIndex index_;
	};

	struct VerifyResult
	{
		bool ok = true;
		std::vector<std::string> errors;
	};

	VerifyResult VerifyPack(const std::filesystem::path& mrpPath);
}
