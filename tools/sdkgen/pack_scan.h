#pragma once
/** @file
 * @brief Pure helpers for mirage_pack: folder scanning, duplicate detection, manifest loading, and image preparation.
 */

#include "runtime/content/texture_files.h"
#include "util/glz_compat.h"

#include <UnrealLib/Assets/Texture.hpp>

#include <stb_image.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace mirage::pack_tool
{
	namespace detail
	{
		inline std::string LowerAscii(std::string s)
		{
			std::transform(s.begin(), s.end(), s.begin(),
			               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return s;
		}

		inline std::string PathUtf8(const std::filesystem::path& p)
		{
			const std::u8string s = p.u8string();
			return std::string(s.begin(), s.end());
		}

		inline std::vector<std::byte> ReadWholeFile(const std::filesystem::path& file)
		{
			std::ifstream in(file, std::ios::binary);
			if (!in) throw std::runtime_error("can't open " + PathUtf8(file));
			in.seekg(0, std::ios::end);
			const std::streamoff total = in.tellg();
			if (total < 0) throw std::runtime_error("can't determine size of " + PathUtf8(file));
			std::vector<std::byte> out(static_cast<std::size_t>(total));
			in.seekg(0, std::ios::beg);
			if (total > 0 && !in.read(reinterpret_cast<char*>(out.data()), total))
				throw std::runtime_error("can't read " + PathUtf8(file));
			return out;
		}

		inline bool IsPowerOfTwo(int v)
		{
			return v > 0 && (v & (v - 1)) == 0;
		}

		inline int NearestPowerOfTwo(int v)
		{
			int p = 1;
			while (p < 4096 && p * 3 < v * 2) p *= 2;
			return p;
		}

		inline int FloorPowerOfTwo(int v)
		{
			if (v <= 1) return 1;
			int p = 1;
			while (p <= v / 2) p *= 2;
			return p;
		}

		inline std::vector<std::uint8_t> BoxDownsampleHalf(const std::uint8_t* rgba, int w, int h, int& outW, int& outH)
		{
			outW = std::max(1, w / 2);
			outH = std::max(1, h / 2);
			std::vector<std::uint8_t> out(static_cast<std::size_t>(outW) * static_cast<std::size_t>(outH) * 4u);
			for (int y = 0; y < outH; ++y) {
				const std::uint8_t* row0 = rgba + static_cast<std::size_t>(std::min(y * 2, h - 1)) * static_cast<std::size_t>(w) * 4u;
				const std::uint8_t* row1 = rgba + static_cast<std::size_t>(std::min(y * 2 + 1, h - 1)) * static_cast<std::size_t>(w) * 4u;
				std::uint8_t* dst = out.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(outW) * 4u;
				for (int x = 0; x < outW; ++x) {
					const std::size_t x0 = static_cast<std::size_t>(std::min(x * 2, w - 1)) * 4u;
					const std::size_t x1 = static_cast<std::size_t>(std::min(x * 2 + 1, w - 1)) * 4u;
					for (int c = 0; c < 4; ++c) {
						dst[static_cast<std::size_t>(x) * 4u + c] = static_cast<std::uint8_t>(
							(row0[x0 + c] + row0[x1 + c] + row1[x0 + c] + row1[x1 + c] + 2) / 4);
					}
				}
			}
			return out;
		}

		inline std::vector<std::uint8_t> BilinearResample(const std::uint8_t* rgba, int sw, int sh, int w, int h)
		{
			std::vector<std::uint8_t> out(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u);
			for (int y = 0; y < h; ++y) {
				const float fy = std::clamp(
					(static_cast<float>(y) + 0.5f) * static_cast<float>(sh) / static_cast<float>(h) - 0.5f,
					0.0f, static_cast<float>(sh - 1));
				const int y0 = static_cast<int>(fy);
				const int y1 = std::min(y0 + 1, sh - 1);
				const float ty = fy - static_cast<float>(y0);
				for (int x = 0; x < w; ++x) {
					const float fx = std::clamp(
						(static_cast<float>(x) + 0.5f) * static_cast<float>(sw) / static_cast<float>(w) - 0.5f,
						0.0f, static_cast<float>(sw - 1));
					const int x0 = static_cast<int>(fx);
					const int x1 = std::min(x0 + 1, sw - 1);
					const float tx = fx - static_cast<float>(x0);
					const auto at = [&](int px, int py, int ch) {
						return static_cast<float>(
							rgba[(static_cast<std::size_t>(py) * static_cast<std::size_t>(sw) + static_cast<std::size_t>(px)) * 4u + ch]);
					};
					for (int ch = 0; ch < 4; ++ch) {
						const float top = at(x0, y0, ch) + (at(x1, y0, ch) - at(x0, y0, ch)) * tx;
						const float bottom = at(x0, y1, ch) + (at(x1, y1, ch) - at(x0, y1, ch)) * tx;
						out[(static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)) * 4u + ch] =
							static_cast<std::uint8_t>(std::lround(top + (bottom - top) * ty));
					}
				}
			}
			return out;
		}
	}

	struct ScannedTexture
	{
		std::string objectPath;
		std::filesystem::path filePath;
		bool isDds = false;
	};

	struct ManifestTexture
	{
		std::string path;
		std::string file;
		std::string cls;
		int width = 0;
		int height = 0;
		UnrealLib::Assets::PixelFormat format = UnrealLib::Assets::PixelFormat::Unknown;
		std::string formatName;
		bool srgb = true;
		std::string compression;
		std::string lodGroup;
		bool neverStream = false;
		std::string sourceHash;
		bool cubemapFace = false;
	};

	struct PrepareOptions
	{
		UnrealLib::Assets::PixelFormat targetFormat = UnrealLib::Assets::PixelFormat::DXT1;
		int maxSize = 0;       // 0 = no extra cap (still capped at 4096)
		bool autoAlpha = true; // upgrade DXT1 -> DXT5 when any pixel has alpha < 255
	};

	inline bool IsSupportedImageFile(const std::filesystem::path& path)
	{
		const std::string ext = detail::LowerAscii(path.extension().string());
		return ext == ".png" || ext == ".dds" || ext == ".tga" || ext == ".bmp" || ext == ".jpg" || ext == ".jpeg";
	}

	inline UnrealLib::Assets::PixelFormat ParsePixelFormat(std::string_view name)
	{
		const std::string lower = detail::LowerAscii(std::string(name));
		if (lower == "pf_dxt1" || lower == "dxt1") return UnrealLib::Assets::PixelFormat::DXT1;
		if (lower == "pf_dxt3" || lower == "dxt3") return UnrealLib::Assets::PixelFormat::DXT3;
		if (lower == "pf_dxt5" || lower == "dxt5") return UnrealLib::Assets::PixelFormat::DXT5;
		if (lower == "pf_a8r8g8b8" || lower == "a8r8g8b8") return UnrealLib::Assets::PixelFormat::A8R8G8B8;
		if (lower == "pf_g8" || lower == "g8") return UnrealLib::Assets::PixelFormat::G8;
		return UnrealLib::Assets::PixelFormat::Unknown;
	}

	inline std::string HashFileFnv1a64Hex(const std::filesystem::path& file)
	{
		std::ifstream in(file, std::ios::binary);
		if (!in) throw std::runtime_error("can't open " + detail::PathUtf8(file) + " for hashing");
		std::uint64_t hash = 14695981039346656037ULL;
		std::array<char, 65536> buf{};
		while (in) {
			in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
			const std::streamsize got = in.gcount();
			for (std::streamsize i = 0; i < got; ++i) {
				hash ^= static_cast<std::uint8_t>(buf[static_cast<std::size_t>(i)]);
				hash *= 1099511628211ULL;
			}
		}
		char hex[20];
		std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(hash));
		return hex;
	}

	inline std::vector<ScannedTexture> ScanTextureDirectory(const std::filesystem::path& inputDir)
	{
		namespace fs = std::filesystem;
		if (!fs::is_directory(inputDir))
			throw std::runtime_error("input directory does not exist: " + detail::PathUtf8(inputDir));

		std::map<std::string, ScannedTexture> byPath;
		for (const auto& entry : fs::recursive_directory_iterator(inputDir)) {
			if (!entry.is_regular_file()) continue;
			const fs::path& file = entry.path();
			if (!IsSupportedImageFile(file)) continue;

			fs::path rel = fs::relative(file, inputDir);
			rel.replace_extension();
			std::string stem = rel.generic_string();
			std::replace(stem.begin(), stem.end(), '\\', '/');
			const std::string normalized = mirage::textures::NormalizePath(std::move(stem));
			if (normalized.empty()) continue;

			const auto [it, inserted] = byPath.emplace(
				normalized,
				ScannedTexture{normalized, file, detail::LowerAscii(file.extension().string()) == ".dds"});
			if (!inserted) {
				throw std::runtime_error(
					"duplicate texture object path '" + normalized + "': " +
					detail::PathUtf8(it->second.filePath) + " and " + detail::PathUtf8(file));
			}
		}

		std::vector<ScannedTexture> out;
		out.reserve(byPath.size());
		for (auto& [key, item] : byPath) {
			out.push_back(std::move(item));
		}
		return out;
	}

	inline std::unordered_map<std::string, ManifestTexture> LoadTextureManifest(const std::filesystem::path& manifestPath)
	{
		const std::vector<std::byte> raw = detail::ReadWholeFile(manifestPath);
		const std::string text(reinterpret_cast<const char*>(raw.data()), raw.size());
		std::string err;
		const jc::json root = jc::parse(text, err);
		if (!err.empty() || !root.is_object()) {
			throw std::runtime_error("invalid texture manifest " + detail::PathUtf8(manifestPath) +
			                         (err.empty() ? "" : ": " + err));
		}

		std::unordered_map<std::string, ManifestTexture> out;
		for (const jc::json& item : jc::items(root, "textures")) {
			if (!item.is_object()) continue;
			const std::string rawPath = jc::value(item, "path", "");
			if (rawPath.empty()) continue;

			ManifestTexture mt;
			mt.path = mirage::textures::NormalizePath(rawPath);
			mt.file = jc::value(item, "file", "");
			mt.cls = jc::value(item, "class", "");
			mt.width = jc::value<int>(item, "width", 0);
			mt.height = jc::value<int>(item, "height", 0);
			mt.formatName = jc::value(item, "format", "");
			mt.format = ParsePixelFormat(mt.formatName);
			mt.srgb = jc::value<bool>(item, "srgb", true);
			mt.compression = jc::value(item, "compression", "");
			mt.lodGroup = jc::value(item, "lod_group", "");
			mt.neverStream = jc::value<bool>(item, "never_stream", false);
			mt.sourceHash = detail::LowerAscii(jc::value(item, "source_hash", ""));
			mt.cubemapFace = jc::value<bool>(item, "cubemap_face", false);
			out[mt.path] = std::move(mt);
		}
		return out;
	}

	inline mirage::textures::Encoded PrepareTextureImage(const std::filesystem::path& filePath,
	                                                     const PrepareOptions& opt)
	{
		const std::vector<std::byte> bytes = detail::ReadWholeFile(filePath);
		const bool isDds = detail::LowerAscii(filePath.extension().string()) == ".dds";
		if (isDds) {
			mirage::textures::Encoded enc = mirage::textures::ParseDds(bytes);
			if (opt.maxSize > 0 && !enc.mips.empty()) {
				const int cap = detail::FloorPowerOfTwo(opt.maxSize);
				std::size_t firstKeep = 0;
				while (firstKeep + 1 < enc.mips.size() &&
				       (enc.mips[firstKeep].width > cap || enc.mips[firstKeep].height > cap)) {
					++firstKeep;
				}
				if (firstKeep > 0) {
					enc.mips.erase(enc.mips.begin(), enc.mips.begin() + static_cast<std::ptrdiff_t>(firstKeep));
				}
			}
			return enc;
		}

		int w = 0, h = 0, comp = 0;
		stbi_uc* decoded = stbi_load_from_memory(
			reinterpret_cast<const stbi_uc*>(bytes.data()),
			static_cast<int>(bytes.size()),
			&w, &h, &comp, 4);
		if (!decoded) {
			throw std::runtime_error(std::string("can't read image ") + detail::PathUtf8(filePath) + ": " +
			                         stbi_failure_reason());
		}

		struct StbiGuard
		{
			stbi_uc* ptr;
			~StbiGuard() { if (ptr) stbi_image_free(ptr); }
		} guard{decoded};

		// Check alpha on decoded pixels before any resampling
		UnrealLib::Assets::PixelFormat fmt = opt.targetFormat;
		if (!mirage::textures::CanEncode(fmt)) fmt = UnrealLib::Assets::PixelFormat::DXT1;
		if (opt.autoAlpha && fmt == UnrealLib::Assets::PixelFormat::DXT1) {
			const std::size_t pixelCount = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
			for (std::size_t i = 0; i < pixelCount; ++i) {
				if (decoded[i * 4u + 3u] < 255u) {
					fmt = UnrealLib::Assets::PixelFormat::DXT5;
					break;
				}
			}
		}

		int tw = detail::IsPowerOfTwo(w) ? w : detail::NearestPowerOfTwo(w);
		int th = detail::IsPowerOfTwo(h) ? h : detail::NearestPowerOfTwo(h);
		if (opt.maxSize > 0) {
			const int cap = detail::FloorPowerOfTwo(opt.maxSize);
			while (tw > cap || th > cap) {
				tw = std::max(1, tw / 2);
				th = std::max(1, th / 2);
			}
		}

		if (tw == w && th == h) {
			return mirage::textures::EncodeChain(decoded, w, h, fmt);
		}

		// Use repeated 2x box downsampling when halving powers of two, else bilinear resample
		int curW = w;
		int curH = h;
		std::vector<std::uint8_t> buf;
		const std::uint8_t* curPtr = decoded;

		while (curW >= tw * 2 && curH >= th * 2 && (curW % 2 == 0) && (curH % 2 == 0)) {
			int nextW = 0, nextH = 0;
			buf = detail::BoxDownsampleHalf(curPtr, curW, curH, nextW, nextH);
			curPtr = buf.data();
			curW = nextW;
			curH = nextH;
		}
		if (curW != tw || curH != th) {
			buf = detail::BilinearResample(curPtr, curW, curH, tw, th);
			curPtr = buf.data();
			curW = tw;
			curH = th;
		}

		return mirage::textures::EncodeChain(curPtr, curW, curH, fmt);
	}
}
