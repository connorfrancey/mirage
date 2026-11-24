#pragma once

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace mirage::mums
{
	/// Magic bytes for MUMS envelope.
	inline constexpr std::string_view Magic = "MUMS";
	
	/// Version v1.0 constants.
	inline constexpr std::uint16_t MajorVersion = 1;
	inline constexpr std::uint16_t MinorVersion = 0;
	inline constexpr std::uint8_t CompressionLZ4 = 1;
	inline constexpr std::size_t HeaderSize = 64;
	inline constexpr std::size_t FooterSize = 32;
	
	/// MUMS envelope errors.
	enum class ErrorCode { Format, Version, Checksum, Decompress, Io };
	
	class Error : public std::runtime_error
	{
	public:
		Error(std::string message);
		std::string What() const noexcept override { return what_; }
	private:
		std::string what_;
	};

	/// MUMS envelope header fields.
	struct Header
	{
		Header();  // Zero-initialize all fields
		std::uint8_t magic[4]{};                           // "MUMS"
		std::uint16_t majorVersion{};                      // 1
		std::uint16_t minorVersion{};                      // 0
		std::uint8_t compression{};                        // 1 = LZ4
		std::uint16_t headerSize{};                        // Reserved, always 0
		std::uint32_t flags{};                             // Unknown flags
		std::uint32_t reserved1{};                         // Padding
		std::uint32_t compressedSize{};                    // LZ4-compressed size
		std::uint32_t uncompressedSize{};                  // MPAF payload size after decompression
		std::uint32_t reserved2{};                         // Reserved
		std::uint32_t footerSize{};                        // Footer size or 0 if absent
		
		void Reset();
		std::string ToString() const;
	};

	/// CRC-32 computation for the optional footer.
	class Crc32
	{
	public:
		Crc32() = default;
		void Update(const std::span<const std::byte> data);
		std::uint32_t Finish() const noexcept;
	private:
		std::uint32_t crc_;
	};

	/// LZ4 compression wrapper using an external library.
	class Compressor
	{
	public:
		Compressor();
		~Compressor();
		
		bool Valid() const noexcept { return valid_; }
		
		void Compress(const std::span<const std::byte> input, 
			std::vector<std::byte>&& output);
		std::optional<std::string> ErrorMessage() const;
	private:
		void* handle_{};
		bool valid_ = false;
		std::optional<std::string> lastError_;
	};

	/// MUMS envelope decoder with integrity checks.
	class Decoder
	{
	public:
		Decoder() = default;
		
		[[nodiscard]] static Decoder Open(const std::span<const std::byte> mumsBytes);
		[[nodiscard]] static Decoder Open(std::vector<std::byte>&& mumsBytes);
		[[nodiscard]] static Decoder Open(const std::filesystem::path& path);
		[[nodiscard]] static Decoder Open(std::istream& input);
		
		/// Return a view into the raw MPAF payload (inner content after decompression).
		[[nodiscard]] std::span<const std::byte> GetPayload() const noexcept;
		
		/// Validate header, checksum (if footer present), and inner MPAF structure.
		void Verify() const;
		
		/// Extract MPAF bytes to a stream without validation.
		void Export(std::ostream& output) const;
		
	private:
		Header header_;
		std::vector<std::byte> mupafPayload_;
	};

	/// Builder for MUMS envelope around an MPAF payload.
	class Encoder
	{
	public:
		Encoder() = default;
		
		void SetLz4Compression();
		void DisableFooter();
		void EnableFooter();
		
		[[nodiscard]] std::vector<std::byte> Encode(const std::span<const std::byte> mupafPayload) const;
	};

	/// MUMS envelope reader (alternative interface to Decoder).
	class Reader
	{
	public:
		Reader() = default;
		
		[[nodiscard]] static Reader Open(const std::span<const std::byte> mumsBytes);
		std::span<const std::byte> Payload() const noexcept { return payload_; }
		bool IsValid() const noexcept { return valid_; }
		ErrorCode Error() const noexcept { return error_; }
		std::optional<std::string> ErrorDescription() const;
	private:
		std::vector<std::byte> payload_{};
		ErrorCode error_ = ErrorCode::Format;
		bool valid_ = false;
	};

	namespace detail
	{
		std::array<std::byte, HeaderSize> EncodeHeader(const Header& header);
		void DecodeHeader(std::span<const std::byte> data, Header& header);
	}
}
