#include "runtime/content/resource_pack.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <utility>

namespace mirage::packs
{
	namespace fs = std::filesystem;
	using UnrealLib::Assets::PixelFormat;

	namespace
	{
		constexpr std::uint64_t kFnvOffsetBasis = 14695981039346656037ull;
		constexpr std::uint64_t kFnvPrime = 1099511628211ull;
		constexpr std::uint32_t kMaxSignedInt32 = 0x7FFFFFFFu;
		constexpr std::array<char, 4> kMagic = {'M', 'R', 'P', 'K'};
		constexpr std::size_t kTexture2DMetaHeaderBytes = 8u;  // width(2) + height(2) + fmt(1) + flags(1) + mipCount(1) + firstInlineMip(1)
		constexpr std::size_t kMipRecordBytes = 14u;           // width(2) + height(2) + shardIndex(2) + offset(4) + byteSize(4)

		std::uint64_t Fnv1aUpdate(std::uint64_t hash, const void* data, std::size_t size)
		{
			const auto* bytes = static_cast<const std::uint8_t*>(data);
			for (std::size_t i = 0; i < size; ++i) {
				hash ^= static_cast<std::uint64_t>(bytes[i]);
				hash *= kFnvPrime;
			}
			return hash;
		}

		std::string PathUtf8(const fs::path& p)
		{
			const std::u8string s = p.u8string();
			return std::string(s.begin(), s.end());
		}

		std::string StemUtf8(const fs::path& p)
		{
			const std::u8string s = p.stem().u8string();
			return std::string(s.begin(), s.end());
		}

		void AppendU8(std::vector<std::byte>& out, std::uint8_t v)
		{
			out.push_back(static_cast<std::byte>(v));
		}

		void AppendU16(std::vector<std::byte>& out, std::uint16_t v)
		{
			out.push_back(static_cast<std::byte>(v & 0xFFu));
			out.push_back(static_cast<std::byte>((v >> 8) & 0xFFu));
		}

		void AppendU32(std::vector<std::byte>& out, std::uint32_t v)
		{
			for (int i = 0; i < 4; ++i)
				out.push_back(static_cast<std::byte>((v >> (i * 8)) & 0xFFu));
		}

		void AppendU64(std::vector<std::byte>& out, std::uint64_t v)
		{
			for (int i = 0; i < 8; ++i)
				out.push_back(static_cast<std::byte>((v >> (i * 8)) & 0xFFu));
		}

		void AppendString(std::vector<std::byte>& out, std::string_view s)
		{
			if (s.size() > std::numeric_limits<std::uint32_t>::max())
				throw std::runtime_error("resource pack string exceeds uint32 length");
			AppendU32(out, static_cast<std::uint32_t>(s.size()));
			for (char c : s)
				out.push_back(static_cast<std::byte>(static_cast<unsigned char>(c)));
		}

		struct Cursor
		{
			const std::byte* data = nullptr;
			std::size_t size = 0;
			std::size_t pos = 0;

			std::size_t Remaining() const { return size - pos; }

			void Require(std::size_t n, const char* context) const
			{
				if (n > Remaining())
					throw std::runtime_error(std::string("truncated .mrp while reading ") + context);
			}

			std::uint8_t ReadU8(const char* context)
			{
				Require(1, context);
				return static_cast<std::uint8_t>(data[pos++]);
			}

			std::uint16_t ReadU16(const char* context)
			{
				Require(2, context);
				const std::uint16_t v = static_cast<std::uint16_t>(
					static_cast<std::uint16_t>(static_cast<std::uint8_t>(data[pos])) |
					(static_cast<std::uint16_t>(static_cast<std::uint8_t>(data[pos + 1])) << 8));
				pos += 2;
				return v;
			}

			std::uint32_t ReadU32(const char* context)
			{
				Require(4, context);
				std::uint32_t v = 0;
				for (int i = 0; i < 4; ++i)
					v |= static_cast<std::uint32_t>(static_cast<std::uint8_t>(data[pos + i])) << (i * 8);
				pos += 4;
				return v;
			}

			std::uint64_t ReadU64(const char* context)
			{
				Require(8, context);
				std::uint64_t v = 0;
				for (int i = 0; i < 8; ++i)
					v |= static_cast<std::uint64_t>(static_cast<std::uint8_t>(data[pos + i])) << (i * 8);
				pos += 8;
				return v;
			}

			std::string ReadString(const char* context)
			{
				const std::uint32_t len = ReadU32(context);
				Require(len, context);
				std::string out(len, '\0');
				if (len > 0)
					std::memcpy(out.data(), data + pos, len);
				pos += len;
				return out;
			}

			void Skip(std::size_t n, const char* context)
			{
				Require(n, context);
				pos += n;
			}
		};

		bool IsSafeShardFilename(std::string_view name)
		{
			if (name.empty() || name == "." || name == "..")
				return false;
			if (name.find('/') != std::string_view::npos || name.find('\\') != std::string_view::npos)
				return false;
			if (name.find("..") != std::string_view::npos)
				return false;
			return true;
		}

		std::vector<std::byte> ReadWholeFile(const fs::path& file)
		{
			std::ifstream in(file, std::ios::binary);
			if (!in)
				throw std::runtime_error("cannot open file: " + PathUtf8(file));
			in.seekg(0, std::ios::end);
			const std::streamoff endPos = in.tellg();
			if (endPos < 0)
				throw std::runtime_error("cannot determine file size: " + PathUtf8(file));
			const auto size = static_cast<std::size_t>(endPos);
			std::vector<std::byte> bytes(size);
			in.seekg(0, std::ios::beg);
			if (size > 0 && !in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size)))
				throw std::runtime_error("failed reading file: " + PathUtf8(file));
			return bytes;
		}

		std::uint64_t HashFileFnv1a(const fs::path& file, std::uint64_t& outSize)
		{
			std::ifstream in(file, std::ios::binary);
			if (!in)
				throw std::runtime_error("cannot open shard: " + PathUtf8(file));
			std::array<char, 65536> buf{};
			std::uint64_t hash = kFnvOffsetBasis;
			std::uint64_t total = 0;
			while (in) {
				in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
				const std::streamsize got = in.gcount();
				if (got > 0) {
					hash = Fnv1aUpdate(hash, buf.data(), static_cast<std::size_t>(got));
					total += static_cast<std::uint64_t>(got);
				}
			}
			if (!in.eof() && in.fail())
				throw std::runtime_error("error reading shard: " + PathUtf8(file));
			outSize = total;
			return hash;
		}

		PackIndex ParseMrpBytes(const std::vector<std::byte>& bytes)
		{
			Cursor c{bytes.data(), bytes.size(), 0};
			c.Require(kMagic.size(), "header magic");
			for (std::size_t i = 0; i < kMagic.size(); ++i) {
				if (static_cast<char>(c.data[c.pos + i]) != kMagic[i])
					throw std::runtime_error("invalid .mrp magic (expected MRPK)");
			}
			c.pos += kMagic.size();

			const std::uint32_t version = c.ReadU32("header version");
			if (version != kFormatVersion)
				throw std::runtime_error("unsupported .mrp format version: " + std::to_string(version));
			(void)c.ReadU32("header flags");

			PackIndex index;
			index.meta.id = c.ReadString("metadata.id");
			index.meta.name = c.ReadString("metadata.name");
			index.meta.author = c.ReadString("metadata.author");
			index.meta.version = c.ReadString("metadata.version");
			index.meta.description = c.ReadString("metadata.description");
			index.meta.packHash = c.ReadU64("metadata.packHash");

			const std::uint32_t shardCount = c.ReadU32("shardCount");
			if (shardCount > 65535u)
				throw std::runtime_error("shardCount exceeds uint16 limit");
			index.shards.reserve(shardCount);
			for (std::uint32_t i = 0; i < shardCount; ++i) {
				ShardInfo shard;
				shard.filename = c.ReadString("shard.filename");
				if (!IsSafeShardFilename(shard.filename))
					throw std::runtime_error("invalid shard filename: " + shard.filename);
				shard.byteSize = c.ReadU64("shard.byteSize");
				shard.contentHash = c.ReadU64("shard.contentHash");
				index.shards.push_back(std::move(shard));
			}

			const std::uint32_t entryCount = c.ReadU32("entryCount");
			index.textures.reserve(entryCount);
			for (std::uint32_t i = 0; i < entryCount; ++i) {
				const std::uint8_t kind = c.ReadU8("entry.kind");
				std::string objectPath = c.ReadString("entry.objectPath");
				const std::uint32_t payloadMetaSize = c.ReadU32("entry.payloadMetaSize");
				c.Require(payloadMetaSize, "entry.payloadMeta");
				const std::size_t payloadEnd = c.pos + payloadMetaSize;

				if (kind == static_cast<std::uint8_t>(ResourceKind::Texture2D)) {
					if (payloadMetaSize < kTexture2DMetaHeaderBytes)
						throw std::runtime_error("Texture2D payloadMetaSize too small for " + objectPath);

					TextureEntry entry;
					entry.objectPath = std::move(objectPath);
					entry.width = c.ReadU16("texture.width");
					entry.height = c.ReadU16("texture.height");
					entry.format = static_cast<PixelFormat>(c.ReadU8("texture.format"));
					entry.flags = c.ReadU8("texture.flags");
					const std::uint8_t mipCount = c.ReadU8("texture.mipCount");
					entry.firstInlineMip = c.ReadU8("texture.firstInlineMip");

					const std::size_t requiredBytes = kTexture2DMetaHeaderBytes + static_cast<std::size_t>(mipCount) * kMipRecordBytes;
					if (payloadMetaSize < requiredBytes)
						throw std::runtime_error("Texture2D mip table truncated for " + entry.objectPath);

					entry.mips.reserve(mipCount);
					for (std::uint8_t m = 0; m < mipCount; ++m) {
						MipRecord rec;
						rec.width = c.ReadU16("mip.width");
						rec.height = c.ReadU16("mip.height");
						rec.shardIndex = c.ReadU16("mip.shardIndex");
						rec.offset = c.ReadU32("mip.offset");
						rec.byteSize = c.ReadU32("mip.byteSize");
						entry.mips.push_back(rec);
					}
					c.pos = payloadEnd;
					index.textures.push_back(std::move(entry));
				} else {
					// Unknown future ResourceKind: skip cleanly using payloadMetaSize
					c.pos = payloadEnd;
				}
			}

			if (!std::is_sorted(index.textures.begin(), index.textures.end(),
			                    [](const TextureEntry& a, const TextureEntry& b) { return a.objectPath < b.objectPath; })) {
				std::sort(index.textures.begin(), index.textures.end(),
				          [](const TextureEntry& a, const TextureEntry& b) { return a.objectPath < b.objectPath; });
			}

			return index;
		}
	} // namespace

	// -------------------------------------------------------------------------
	// PackWriter
	// -------------------------------------------------------------------------

	PackWriter::PackWriter(const fs::path& mrpPath, PackMetadata meta, std::uint32_t maxShardBytes)
		: mrpPath_(mrpPath),
		  dir_(mrpPath.parent_path()),
		  stem_(StemUtf8(mrpPath)),
		  maxShardBytes_(maxShardBytes)
	{
		if (stem_.empty())
			throw std::runtime_error("PackWriter: mrpPath must have a non-empty filename stem");
		if (maxShardBytes_ == 0 || maxShardBytes_ > kMaxSignedInt32)
			throw std::runtime_error("PackWriter: maxShardBytes must be in [1, 2147483647]");

		index_.meta = std::move(meta);
		if (!dir_.empty())
			fs::create_directories(dir_);
	}

	PackWriter::~PackWriter()
	{
		if (hasOpenShard_) {
			shardStream_.flush();
			shardStream_.close();
			hasOpenShard_ = false;
		}
	}

	void PackWriter::OpenNextShard()
	{
		CloseCurrentShard();
		if (index_.shards.size() >= 65535u)
			throw std::runtime_error("PackWriter: exceeded maximum shard count (65535)");

		const std::size_t shardIdx = index_.shards.size();
		char suffix[32];
		std::snprintf(suffix, sizeof(suffix), "_%03u.mrpd", static_cast<unsigned>(shardIdx));

		ShardInfo info;
		info.filename = stem_ + suffix;
		info.byteSize = 0;
		info.contentHash = kFnvOffsetBasis;

		const fs::path shardPath = dir_.empty() ? fs::path(info.filename) : (dir_ / info.filename);
		shardStream_.open(shardPath, std::ios::binary | std::ios::trunc);
		if (!shardStream_)
			throw std::runtime_error("PackWriter: cannot create shard file: " + PathUtf8(shardPath));

		index_.shards.push_back(std::move(info));
		hasOpenShard_ = true;
	}

	void PackWriter::CloseCurrentShard()
	{
		if (!hasOpenShard_)
			return;
		shardStream_.flush();
		if (!shardStream_)
			throw std::runtime_error("PackWriter: failed flushing shard file");
		shardStream_.close();
		hasOpenShard_ = false;
	}

	void PackWriter::AddTexture(const std::string& objectPath, const textures::Encoded& encoded,
	                            std::uint8_t flags, int inlineThreshold)
	{
		if (finished_)
			throw std::runtime_error("PackWriter: AddTexture called after Finish()");

		const std::string normalized = textures::NormalizePath(objectPath);
		if (normalized.empty())
			throw std::runtime_error("PackWriter: empty texture objectPath");
		if (!seenPaths_.insert(normalized).second)
			throw std::runtime_error("PackWriter: duplicate texture path: " + normalized);

		if (!textures::CanEncode(encoded.format))
			throw std::runtime_error("PackWriter: unsupported pixel format for " + normalized);
		if (encoded.mips.empty())
			throw std::runtime_error("PackWriter: texture has no mips: " + normalized);
		if (encoded.mips.size() > 255u)
			throw std::runtime_error("PackWriter: texture has more than 255 mips: " + normalized);

		std::uint64_t totalBytes = 0;
		for (const textures::Mip& mip : encoded.mips) {
			if (mip.width <= 0 || mip.width > 65535 || mip.height <= 0 || mip.height > 65535)
				throw std::runtime_error("PackWriter: invalid mip dimensions for " + normalized);
			if (mip.data.empty())
				throw std::runtime_error("PackWriter: empty mip data for " + normalized);
			totalBytes += mip.data.size();
		}
		if (totalBytes > kMaxSignedInt32)
			throw std::runtime_error("PackWriter: single texture exceeds 2 GiB signed int32 offset limit: " + normalized);

		// Keep all mips of a single texture atomically in one shard.
		if (!hasOpenShard_) {
			OpenNextShard();
		} else {
			const std::uint64_t currentSize = index_.shards.back().byteSize;
			if (currentSize > 0 && (currentSize + totalBytes > maxShardBytes_ || currentSize + totalBytes > kMaxSignedInt32))
				OpenNextShard();
		}

		ShardInfo& shard = index_.shards.back();
		const auto shardIndex = static_cast<std::uint16_t>(index_.shards.size() - 1u);

		TextureEntry entry;
		entry.objectPath = normalized;
		entry.width = static_cast<std::uint16_t>(encoded.mips[0].width);
		entry.height = static_cast<std::uint16_t>(encoded.mips[0].height);
		entry.format = encoded.format;
		entry.flags = flags;
		entry.firstInlineMip = static_cast<std::uint8_t>(encoded.mips.size() - 1u);
		entry.mips.reserve(encoded.mips.size());

		bool foundInline = false;
		for (std::size_t i = 0; i < encoded.mips.size(); ++i) {
			const textures::Mip& mip = encoded.mips[i];
			if (!foundInline && std::max(mip.width, mip.height) <= inlineThreshold) {
				entry.firstInlineMip = static_cast<std::uint8_t>(i);
				foundInline = true;
			}

			MipRecord rec;
			rec.width = static_cast<std::uint16_t>(mip.width);
			rec.height = static_cast<std::uint16_t>(mip.height);
			rec.shardIndex = shardIndex;
			rec.offset = static_cast<std::uint32_t>(shard.byteSize);
			rec.byteSize = static_cast<std::uint32_t>(mip.data.size());

			shardStream_.write(reinterpret_cast<const char*>(mip.data.data()),
			                   static_cast<std::streamsize>(mip.data.size()));
			if (!shardStream_)
				throw std::runtime_error("PackWriter: write failed for shard " + shard.filename);

			shard.contentHash = Fnv1aUpdate(shard.contentHash, mip.data.data(), mip.data.size());
			shard.byteSize += mip.data.size();
			entry.mips.push_back(rec);
		}

		index_.textures.push_back(std::move(entry));
	}

	PackIndex PackWriter::Finish()
	{
		if (finished_)
			throw std::runtime_error("PackWriter: Finish() already called");

		CloseCurrentShard();

		std::sort(index_.textures.begin(), index_.textures.end(),
		          [](const TextureEntry& a, const TextureEntry& b) { return a.objectPath < b.objectPath; });

		// Serialize shard table + entry table first so packHash deterministically covers metadata, shard hashes, and index.
		std::vector<std::byte> body;
		AppendU32(body, static_cast<std::uint32_t>(index_.shards.size()));
		for (const ShardInfo& shard : index_.shards) {
			AppendString(body, shard.filename);
			AppendU64(body, shard.byteSize);
			AppendU64(body, shard.contentHash);
		}

		AppendU32(body, static_cast<std::uint32_t>(index_.textures.size()));
		for (const TextureEntry& tex : index_.textures) {
			AppendU8(body, static_cast<std::uint8_t>(ResourceKind::Texture2D));
			AppendString(body, tex.objectPath);

			const std::uint32_t payloadMetaSize = static_cast<std::uint32_t>(
				kTexture2DMetaHeaderBytes + tex.mips.size() * kMipRecordBytes);
			AppendU32(body, payloadMetaSize);

			AppendU16(body, tex.width);
			AppendU16(body, tex.height);
			AppendU8(body, static_cast<std::uint8_t>(tex.format));
			AppendU8(body, tex.flags);
			AppendU8(body, static_cast<std::uint8_t>(tex.mips.size()));
			AppendU8(body, tex.firstInlineMip);

			for (const MipRecord& mip : tex.mips) {
				AppendU16(body, mip.width);
				AppendU16(body, mip.height);
				AppendU16(body, mip.shardIndex);
				AppendU32(body, mip.offset);
				AppendU32(body, mip.byteSize);
			}
		}

		std::vector<std::byte> metaStrings;
		AppendString(metaStrings, index_.meta.id);
		AppendString(metaStrings, index_.meta.name);
		AppendString(metaStrings, index_.meta.author);
		AppendString(metaStrings, index_.meta.version);
		AppendString(metaStrings, index_.meta.description);

		std::uint64_t packHash = kFnvOffsetBasis;
		packHash = Fnv1aUpdate(packHash, metaStrings.data(), metaStrings.size());
		packHash = Fnv1aUpdate(packHash, body.data(), body.size());
		index_.meta.packHash = packHash;

		std::vector<std::byte> header;
		header.reserve(12u + metaStrings.size() + 8u);
		for (char ch : kMagic)
			header.push_back(static_cast<std::byte>(ch));
		AppendU32(header, kFormatVersion);
		AppendU32(header, 0u); // flags
		header.insert(header.end(), metaStrings.begin(), metaStrings.end());
		AppendU64(header, index_.meta.packHash);

		std::ofstream out(mrpPath_, std::ios::binary | std::ios::trunc);
		if (!out)
			throw std::runtime_error("PackWriter: cannot create .mrp file: " + PathUtf8(mrpPath_));
		out.write(reinterpret_cast<const char*>(header.data()), static_cast<std::streamsize>(header.size()));
		out.write(reinterpret_cast<const char*>(body.data()), static_cast<std::streamsize>(body.size()));
		out.flush();
		if (!out)
			throw std::runtime_error("PackWriter: failed writing .mrp file: " + PathUtf8(mrpPath_));

		finished_ = true;
		return index_;
	}

	// -------------------------------------------------------------------------
	// PackReader
	// -------------------------------------------------------------------------

	PackReader::PackReader(fs::path mrpDir, PackIndex index)
		: mrpDir_(std::move(mrpDir)), index_(std::move(index))
	{
	}

	PackReader PackReader::Open(const fs::path& mrpPath)
	{
		const std::vector<std::byte> bytes = ReadWholeFile(mrpPath);
		PackIndex index = ParseMrpBytes(bytes);
		const fs::path dir = mrpPath.parent_path();

		// Validate every referenced shard exists and matches expected byte size.
		for (std::size_t i = 0; i < index.shards.size(); ++i) {
			const ShardInfo& shard = index.shards[i];
			const fs::path shardPath = dir.empty() ? fs::path(shard.filename) : (dir / shard.filename);
			std::error_code ec;
			if (!fs::exists(shardPath, ec) || !fs::is_regular_file(shardPath, ec))
				throw std::runtime_error("missing resource pack shard: " + PathUtf8(shardPath));
			const std::uintmax_t actualSize = fs::file_size(shardPath, ec);
			if (ec || actualSize != shard.byteSize) {
				throw std::runtime_error("shard size mismatch for " + shard.filename +
				                         " (expected " + std::to_string(shard.byteSize) +
				                         ", actual " + std::to_string(actualSize) + ")");
			}
		}

		// Validate texture mip records stay within shard bounds and signed int32 offsets.
		for (const TextureEntry& tex : index.textures) {
			if (tex.mips.empty())
				throw std::runtime_error("texture entry has no mips: " + tex.objectPath);
			if (tex.firstInlineMip >= tex.mips.size())
				throw std::runtime_error("texture entry firstInlineMip out of range: " + tex.objectPath);

			const std::uint16_t expectedShard = tex.mips[0].shardIndex;
			for (const MipRecord& mip : tex.mips) {
				if (mip.shardIndex >= index.shards.size())
					throw std::runtime_error("mip shardIndex out of range for " + tex.objectPath);
				if (mip.shardIndex != expectedShard)
					throw std::runtime_error("texture mips span multiple shards: " + tex.objectPath);
				const std::uint64_t end = static_cast<std::uint64_t>(mip.offset) + mip.byteSize;
				if (mip.offset > kMaxSignedInt32 || end > index.shards[mip.shardIndex].byteSize)
					throw std::runtime_error("mip offset/size out of shard bounds for " + tex.objectPath);
			}
		}

		return PackReader(dir, std::move(index));
	}

	const TextureEntry* PackReader::FindTexture(std::string_view normalizedPath) const
	{
		const auto it = std::lower_bound(
			index_.textures.begin(), index_.textures.end(), normalizedPath,
			[](const TextureEntry& entry, std::string_view key) { return entry.objectPath < key; });
		if (it != index_.textures.end() && it->objectPath == normalizedPath)
			return &(*it);
		return nullptr;
	}

	std::filesystem::path PackReader::ShardPath(std::uint16_t shardIndex) const
	{
		if (shardIndex >= index_.shards.size())
			throw std::runtime_error("ShardPath: shardIndex out of range: " + std::to_string(shardIndex));
		const std::string& filename = index_.shards[shardIndex].filename;
		return mrpDir_.empty() ? fs::path(filename) : (mrpDir_ / filename);
	}

	std::string PackReader::VirtualTfcName(std::uint16_t shardIndex) const
	{
		if (shardIndex >= index_.shards.size())
			throw std::runtime_error("VirtualTfcName: shardIndex out of range: " + std::to_string(shardIndex));
		char buf[64];
		const auto hash32 = static_cast<std::uint32_t>(index_.meta.packHash & 0xFFFFFFFFu);
		std::snprintf(buf, sizeof(buf), "MirageRP_%08x_%03u",
		              static_cast<unsigned>(hash32), static_cast<unsigned>(shardIndex));
		return std::string(buf);
	}

	std::vector<std::byte> PackReader::ReadMip(const MipRecord& mip) const
	{
		if (mip.shardIndex >= index_.shards.size())
			throw std::runtime_error("ReadMip: shardIndex out of range");
		const std::uint64_t end = static_cast<std::uint64_t>(mip.offset) + mip.byteSize;
		if (end > index_.shards[mip.shardIndex].byteSize)
			throw std::runtime_error("ReadMip: mip range exceeds shard size");

		const fs::path path = ShardPath(mip.shardIndex);
		std::ifstream in(path, std::ios::binary);
		if (!in)
			throw std::runtime_error("ReadMip: cannot open shard: " + PathUtf8(path));

		in.seekg(static_cast<std::streamoff>(mip.offset), std::ios::beg);
		std::vector<std::byte> out(mip.byteSize);
		if (mip.byteSize > 0 && !in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(mip.byteSize)))
			throw std::runtime_error("ReadMip: failed reading mip from shard: " + PathUtf8(path));
		return out;
	}

	// -------------------------------------------------------------------------
	// VerifyPack
	// -------------------------------------------------------------------------

	VerifyResult VerifyPack(const fs::path& mrpPath)
	{
		VerifyResult result;
		auto addError = [&](std::string msg) {
			result.ok = false;
			result.errors.push_back(std::move(msg));
		};

		PackIndex index;
		try {
			const std::vector<std::byte> bytes = ReadWholeFile(mrpPath);
			index = ParseMrpBytes(bytes);
		} catch (const std::exception& e) {
			addError(std::string("failed to parse .mrp: ") + e.what());
			return result;
		}

		const fs::path dir = mrpPath.parent_path();

		for (std::size_t i = 0; i < index.shards.size(); ++i) {
			const ShardInfo& shard = index.shards[i];
			const fs::path shardPath = dir.empty() ? fs::path(shard.filename) : (dir / shard.filename);
			std::error_code ec;
			if (!fs::exists(shardPath, ec) || !fs::is_regular_file(shardPath, ec)) {
				addError("shard " + std::to_string(i) + " missing: " + shard.filename);
				continue;
			}
			try {
				std::uint64_t actualSize = 0;
				const std::uint64_t actualHash = HashFileFnv1a(shardPath, actualSize);
				if (actualSize != shard.byteSize) {
					addError("shard " + std::to_string(i) + " (" + shard.filename + ") size mismatch: expected " +
					         std::to_string(shard.byteSize) + ", actual " + std::to_string(actualSize));
				}
				if (actualHash != shard.contentHash) {
					addError("shard " + std::to_string(i) + " (" + shard.filename + ") content hash mismatch");
				}
			} catch (const std::exception& e) {
				addError("shard " + std::to_string(i) + " (" + shard.filename + ") read error: " + e.what());
			}
		}

		for (const TextureEntry& tex : index.textures) {
			if (!textures::CanEncode(tex.format))
				addError("texture " + tex.objectPath + " has unsupported pixel format");
			if (tex.mips.empty()) {
				addError("texture " + tex.objectPath + " has 0 mips");
				continue;
			}
			if (tex.firstInlineMip >= tex.mips.size()) {
				addError("texture " + tex.objectPath + " firstInlineMip (" +
				         std::to_string(tex.firstInlineMip) + ") >= mipCount (" +
				         std::to_string(tex.mips.size()) + ")");
			}

			const std::uint16_t baseShard = tex.mips[0].shardIndex;
			for (std::size_t m = 0; m < tex.mips.size(); ++m) {
				const MipRecord& mip = tex.mips[m];
				if (mip.shardIndex >= index.shards.size()) {
					addError("texture " + tex.objectPath + " mip " + std::to_string(m) +
					         " references invalid shardIndex " + std::to_string(mip.shardIndex));
					continue;
				}
				if (mip.shardIndex != baseShard) {
					addError("texture " + tex.objectPath + " mip " + std::to_string(m) +
					         " is in shard " + std::to_string(mip.shardIndex) +
					         " instead of shard " + std::to_string(baseShard));
				}
				if (mip.offset > kMaxSignedInt32) {
					addError("texture " + tex.objectPath + " mip " + std::to_string(m) +
					         " offset exceeds int32 max");
				}
				const std::uint64_t end = static_cast<std::uint64_t>(mip.offset) + mip.byteSize;
				if (end > index.shards[mip.shardIndex].byteSize) {
					addError("texture " + tex.objectPath + " mip " + std::to_string(m) +
					         " extends past end of shard " + std::to_string(mip.shardIndex));
				}
				if (const auto expectedBytes = UnrealLib::Assets::surface_size(tex.format, mip.width, mip.height)) {
					if (mip.byteSize != *expectedBytes) {
						addError("texture " + tex.objectPath + " mip " + std::to_string(m) +
						         " byteSize mismatch: expected " + std::to_string(*expectedBytes) +
						         ", actual " + std::to_string(mip.byteSize));
					}
				}
			}
		}

		return result;
	}
}
