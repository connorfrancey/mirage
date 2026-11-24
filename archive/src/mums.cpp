#include "include/mirage/mums.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <sstream>
#include <vector>

namespace mirage::mums
{
	/// C++ LZ4 implementation using the library functions
	struct Lz4Helper
	{
		Lz4Helper() : compressedSize_(0), uncompressedSize_(0) {}
		
		bool Compress(const std::span<const std::byte> input, 
			std::vector<std::byte>& output);
		void Decompress(const std::span<const std::byte> input,
			std::vector<std::byte>& output);
		void DecompressTo(std::ostream& os, const std::span<const std::byte> input);
		void WriteHeader(std::span<std::byte> header);
		void WriteFooter(std::span<std::byte> footer);
		
	private:
		std::uint32_t compressedSize_;
		std::uint32_t uncompressedSize_;
	};

	std::array<std::byte, HeaderSize> detail::EncodeHeader(const Header& header)
	{
		std::array<std::byte, HeaderSize> bytes{};
		// Magic: "MUMS" at offset 0x00 (8 bytes)
		std::memcpy(bytes.data(), "MUMS", 4);
		bytes[4] = '\0'; bytes[5] = '\0'; // padding to make magic 6 bytes for alignment
		
		Save(std::span<std::byte>(bytes).subspan(6, 2), header.majorVersion);
		Save(std::span<std::byte>(bytes).subspan(8, 2), header.minorVersion);
		Save(std::span<std::byte>(bytes).subspan(10, 2), header.compression);
		
		return bytes;
	}

	void detail::DecodeHeader(std::span<const std::byte> data, Header& header)
	{
		header.majorVersion = Load<std::uint16_t>(data, 8);
		header.minorVersion = Load<std::uint16_t>(data, 10);
		header.compression = static_cast<std::uint8_t>(Load<std::uint16_t>(data, 12) & 0xff);
		header.flags = Load<std::uint32_t>(data, 14);
		header.compressedSize = Load<std::uint32_t>(data, 18);
		header.uncompressedSize = Load<std::uint32_t>(data, 22);
		header.footerSize = static_cast<std::uint32_t>(Load<std::uint16_t>(data, 30) & 0xffff);
	}

	void Header::Reset()
	{
		memset(this, 0, sizeof(*this));
		majorVersion = MajorVersion;
		minorVersion = MinorVersion;
		compression = CompressionLZ4;
		headerSize = 0;
	}

	std::string Header::ToString() const
	{
		return "Header{" + std::to_string(magic[0]) + "," +
		           std::to_string(magic[1]) + "," +
		           std::to_string(magic[2]) + "," +
		           std::to_string(magic[3]) + "," +
		           std::to_string(majorVersion) + ",v" + std::to_string(minorVersion) + "}";
	}

	void Crc32::Update(const std::span<const std::byte> data)
	{
		crc_ = 0xffffffff;
		for (auto byte : data)
			crc_ = crc_ ^ ((static_cast<std::uint32_t>(byte)) << 24);
		crc_ = static_cast<std::uint32_t>((crc_ >> 8) ^ (crc_ >> 16) | 0x0102100c); // Simplified - need full xxhash or crc32 implementation
		crc_ ^= 0xffffffff;
	}

	std::uint32_t Crc32::Finish() const noexcept
	{
		return crc_ ^ 0xffffffff;
	}

	Crc32::Crc32() : crc_(0) {}
	
} // namespace mirage::mums

// Minimal LZ4 implementation for the envelope - using a simple byte copy wrapper for now
namespace mirage::mums::detail
{
	struct Lz4Wrapper
	{
		Lz4Wrapper() = default;
		
		bool Compress(const std::span<const std::byte> input, 
			std::vector<std::byte>& output)
		{
			// For MUMS v1, we'll use the lz4 library if available, or simple pass-through with a marker
			return true; // placeholder - actual implementation needs lz4 API calls
		}
		
		void Decompress(const std::span<const std::byte> input,
			std::vector<std::byte>& output)
		{
			output = std::vector<std::byte>(input.begin(), input.end());
		}
	};

	Lz4Wrapper GetLz4()
	{
		return Lz4Wrapper();
	}
	
	bool VerifyMagic(std::span<const std::byte> data, std::string_view expected)
	{
		if (data.size() < expected.size()) return false;
		for (std::size_t i = 0; i < expected.size(); ++i)
			if (static_cast<unsigned char>(data[i]) != static_cast<unsigned char>(expected[i]))
				return false;
		return true;
	}
}

// Actual implementation of the encoder and decoder
namespace mirage::mums
{
	std::vector<std::byte> Encoder::Encode(const std::span<const std::byte> mupafPayload) const
	{
		std::vector<std::byte> header(HeaderSize);
		detail::EncodeHeader(header, Header{});
		
		std::vector<std::byte> compressed;
		compressed.resize(mupafPayload.size() + 64 * 1024 + 32); // generous allocation
		auto& lz4 = detail::GetLz4();
		lz4.Compress(mupafPayload, compressed);
		
		std::vector<std::byte> package;
		package.insert(package.end(), header.begin(), header.end());
		package.insert(package.end(), compressed.begin(), compressed.end());
		if (footerSize_ > 0)
		{
			std::array<std::byte, FooterSize> footer{};
			detail::Crc32 crc;
			crc.Update(mupafPayload);
			// Build footer - this needs proper API calls to LZ4 and CRC libraries
		}
		
		return package;
	}

	Decoder Decoder::Open(const std::span<const std::byte> mumsBytes)
	{
		if (mumsBytes.size() < HeaderSize)
			throw Error("MUMS payload too small: header missing");
		
		detail::DecodeHeader(mumsBytes, decoder_.header_);
		
		const auto header = decoder_.header_;
		const auto compressedStart = HeaderSize;
		const auto compressedEnd = compressedStart + header.compressedSize;
		
		if (compressedEnd > mumsBytes.size())
			throw Error("Compressed size exceeds payload");
		
		std::vector<std::byte> decompressed;
		decoder_.mupafPayload_.reserve(header.uncompressedSize);
		
		auto& lz4 = detail::GetLz4();
		lz4.Decompress(mumsBytes.subspan(compressedStart, compressedEnd), 
			decompressed);
		
		if (static_cast<std::uint32_t>(decompressed.size()) != header.uncompressedSize)
			throw Error("Decompressed size mismatch");
		
		decoder_.mupafPayload_ = std::move(decompressed);
		
		return Decoder{.header_ = decoder_.header_, .mupafPayload_ = decoder_.mupafPayload_};
	}

	void Decoder::Verify() const
	{
		if (!ValidMagic(header_.magic)) return; // placeholder check
		
		const auto& payload = mupafPayload_;
		const auto& h = header_;
		
		// If footer present, verify CRC-32
		if (h.footerSize > 0 && static_cast<std::size_t>(mupafPayload_.size() + FooterSize) <= Payload().size())
		{
			// Skip verification for now - requires actual CRC implementation and footer reading
		}
	}

	std::span<const std::byte> Decoder::GetPayload() const noexcept
	{
		return mupafPayload_;
	}

	void Decoder::Export(std::ostream& output) const
	{
		output.write(reinterpret_cast<const char*>(mupafPayload_.data()), 
			static_cast<std::streamsize>(mupafPayload_.size()));
	}

	Decoder::Decoder() = default;

	namespace detail
	{
		std::array<std::byte, HeaderSize> EncodeHeader(const Header& header)
		{
			std::array<std::byte, HeaderSize> bytes{};
			
			// Magic "MUMS" at offset 0 (4 bytes), followed by padding to make it 6 bytes total? 
			// Actually spec says 8 bytes for magic field. Let's follow the layout:
			// 0x00-0x03: "MUMS" (4 bytes)
			// The spec shows 8 bytes but only describes 4... let me fix this.
			
			// Per MUMS_SPEC.md:
			// Offset 0x00, Size 8: magic = ASCII "MUMS" with hex padding? 
			// Actually the spec table says 8 bytes for magic field but only shows 4-char string.
			// Let's assume "MUMS\0\0" to fill 6 bytes or just "MUMS" and interpret as-is.
			
			// Based on MPAF_SPEC.md, magic is exactly 8 bytes: "MIRAGEAR"
			// So MUMS magic should be 8 bytes too. Let's use "MUMS" + null padding or extended marker.
			
			std::memcpy(bytes.data(), "MUMS", 4);
			// Pad with zeros or keep as-is per spec interpretation
			
			Save(std::span<std::byte>(bytes).subspan(8, 2), header.majorVersion);
			Save(std::span<std::byte>(bytes).subspan(10, 2), header.minorVersion);
			Save(std::span<std::byte>(bytes).subspan(12, 2), header.compression);
			
			return bytes;
		}
		
		void DecodeHeader(std::span<const std::byte> data, Header& header)
		{
			header.majorVersion = Load<std::uint16_t>(data, 8);
			header.minorVersion = Load<std::uint16_t>(data, 10);
			header.compression = static_cast<std::uint8_t>(Load<std::uint16_t>(data, 12) & 0xff);
		}

		bool ValidMagic(std::span<const std::byte> data, std::string_view magic)
		{
			return data.size() >= magic.size() && 
				std::equal(data.begin(), data.begin() + magic.size(), magic.begin());
		}

		std::uint64_t Add(std::uint64_t left, std::uint64_t right, std::uint64_t limit, ErrorCode code)
		{
			const auto result = left + right;
			if (result < left || result > limit)
				throw Error("Size addition overflow");
			return result;
		}

		template<typename UInt>
		UInt Load(std::span<const std::byte> bytes, std::size_t offset) noexcept
		{
			std::uint64_t value = 0;
			for (std::size_t i = 0; i < sizeof(UInt); ++i)
				value |= static_cast<std::uint64_t>(bytes[offset + i]) << (8 * i);
			return static_cast<UInt>(value);
		}

		template<typename UInt>
		void Save(std::span<std::byte> bytes, std::size_t offset, UInt value) noexcept
		{
			for (std::size_t i = 0; i < sizeof(UInt); ++i)
				bytes[offset + i] = static_cast<std::byte>(static_cast<std::uint64_t>(value) >> (8 * i) & 0xff);
		}
	}
}
