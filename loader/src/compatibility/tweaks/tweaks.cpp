#include "tweaks.h"

#include "util/pe_laa.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <sstream>
#include <string_view>

namespace fs = std::filesystem;

namespace mirage::compat
{
	namespace
	{
		constexpr std::size_t kHeaderBytes = 0x4000;		// The PE headers and the section table are far smaller
		constexpr std::uint32_t kCaveHeader = 12;			// Tweaks' cave starts with a u32 watermark and an 8 byte tag
		constexpr std::uint64_t kPaddingWindow = 0x2000;	// Where Tweaks looks for a cave in the padding of .text
		constexpr std::array<std::string_view, 6> kKnownTags = {"gog", "steam", "retail", "retold", "dlc", "ea"};

		std::uint32_t U32(const std::uint8_t* p)
		{
			std::uint32_t v;
			std::memcpy(&v, p, 4);
			return v;
		}
		std::uint16_t U16(const std::uint8_t* p)
		{
			std::uint16_t v;
			std::memcpy(&v, p, 2);
			return v;
		}

		struct Section
		{
			std::string name;
			std::uint32_t virtualSize = 0, rva = 0, rawSize = 0, rawOffset = 0;
		};

		// The section table of the PE image whose first bytes these are. False when they aren't one.
		bool ParseSections(const std::vector<std::uint8_t>& b, std::vector<Section>& out)
		{
			if (b.size() < 0x40 || b[0] != 'M' || b[1] != 'Z') return false;
			const std::uint32_t nt = U32(b.data() + 0x3C);
			if (nt < 0x40 || static_cast<std::size_t>(nt) + 24 > b.size() || std::memcmp(b.data() + nt, "PE\0\0", 4) != 0)
				return false;
			const std::size_t coff = nt + 4;
			const std::uint16_t count = U16(b.data() + coff + 2);
			const std::uint16_t optionalSize = U16(b.data() + coff + 16);
			const std::size_t table = coff + 20 + optionalSize;
			for (std::uint16_t i = 0; i < count; ++i) {
				const std::size_t at = table + static_cast<std::size_t>(i) * 40;
				if (at + 40 > b.size()) break;
				Section s;
				for (int c = 0; c < 8 && b[at + c]; ++c) s.name.push_back(static_cast<char>(b[at + c]));
				s.virtualSize = U32(b.data() + at + 8);
				s.rva = U32(b.data() + at + 12);
				s.rawSize = U32(b.data() + at + 16);
				s.rawOffset = U32(b.data() + at + 20);
				out.push_back(std::move(s));
			}
			return true;
		}

		// Up to `size` bytes at `offset` (fewer at the end of the file)
		std::vector<std::uint8_t> ReadAt(std::ifstream& f, std::uint64_t offset, std::size_t size)
		{
			std::vector<std::uint8_t> out(size);
			f.clear();
			f.seekg(static_cast<std::streamoff>(offset));
			f.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(size));
			out.resize(f ? size : static_cast<std::size_t>(std::max<std::streamsize>(f.gcount(), 0)));
			return out;
		}

		// The 8 byte tag after a cave's watermark: printable ASCII up to the first NUL, or "" for anything else
		std::string Tag(const std::uint8_t* p)
		{
			std::string tag;
			for (int i = 0; i < 8 && p[i]; ++i) {
				if (p[i] < 0x20 || p[i] > 0x7E) return {};
				tag.push_back(static_cast<char>(p[i]));
			}
			return tag;
		}

		bool KnownTag(const std::string& tag)
		{
			return std::find(kKnownTags.begin(), kKnownTags.end(), tag) != kKnownTags.end();
		}

		// Whether the file holds any of the byte strings, read in pieces
		bool FileContains(const fs::path& file, std::initializer_list<std::string_view> needles)
		{
			std::ifstream f(file, std::ios::binary);
			if (!f) return false;
			std::size_t longest = 0;
			for (const std::string_view n : needles) longest = std::max(longest, n.size());
			constexpr std::size_t kChunk = 1 << 20;
			std::vector<char> chunk(kChunk);
			std::string window;
			while (f) {
				f.read(chunk.data(), static_cast<std::streamsize>(kChunk));
				const std::streamsize got = f.gcount();
				if (got <= 0) break;
				window.append(chunk.data(), static_cast<std::size_t>(got));
				for (const std::string_view n : needles)
					if (window.find(n) != std::string::npos) return true;
				if (longest > 1 && window.size() > longest - 1) window.erase(0, window.size() - (longest - 1));
			}
			return false;
		}

		bool IsFile(const fs::path& p)
		{
			std::error_code ec;
			return fs::is_regular_file(p, ec);
		}

		std::string Trimmed(std::string text)
		{
			const auto space = [](unsigned char c) { return c <= ' '; };
			while (!text.empty() && space(static_cast<unsigned char>(text.back()))) text.pop_back();
			std::size_t start = 0;
			while (start < text.size() && space(static_cast<unsigned char>(text[start]))) ++start;
			text.erase(0, start);
			if (text.size() > 200) text.resize(200);
			return text;
		}
	}

	const char* RendererName(Renderer r)
	{
		switch (r) {
			case Renderer::Stock: return "Windows' Direct3D 9";
			case Renderer::Dxvk: return "DXVK";
			case Renderer::Remix: return "RTX Remix";
			case Renderer::Other: return "another d3d9.dll wrapper";
		}
		return "?";
	}

	ExeState InspectExe(const fs::path& exe)
	{
		ExeState s;
		std::ifstream f(exe, std::ios::binary);
		if (!f) return s;
		const std::vector<std::uint8_t> head = ReadAt(f, 0, kHeaderBytes);
		std::vector<Section> sections;
		if (!ParseSections(head, sections)) return s;
		s.readable = true;
		s.largeAddressAware = pe_laa::IsLargeAddressAware(head);

		for (const Section& sec : sections) {
			if (sec.name != ".cave") continue;
			s.cave = s.caveIsSection = true;
			s.caveRva = sec.rva;
			s.caveSize = std::max(sec.virtualSize, sec.rawSize);
			const std::vector<std::uint8_t> header = ReadAt(f, sec.rawOffset, kCaveHeader);
			if (header.size() == kCaveHeader) s.tag = Tag(header.data() + 4);
			return s;
		}

		// No section of its own: the cave is in the padding at the end of .text, found by the tag in its header
		for (const Section& sec : sections) {
			if (sec.name != ".text" || sec.rawSize == 0) continue;
			const std::uint64_t end = static_cast<std::uint64_t>(sec.rawOffset) + sec.rawSize;
			const std::uint64_t limit = std::max<std::uint64_t>(sec.rawOffset, end > kPaddingWindow ? end - kPaddingWindow : 0);
			const std::vector<std::uint8_t> tail = ReadAt(f, limit, static_cast<std::size_t>(end - limit));
			for (std::uint64_t off = end - 16; off > limit; off -= 16) {
				const std::size_t at = static_cast<std::size_t>(off - limit);
				if (at + kCaveHeader > tail.size()) continue;
				const std::uint32_t watermark = U32(tail.data() + at);
				if (watermark < kCaveHeader || watermark >= sec.rawSize) continue;	// 12 is a reclaimed, empty cave
				const std::string tag = Tag(tail.data() + at + 4);
				if (!KnownTag(tag)) continue;
				s.cave = true;
				s.tag = tag;
				s.caveRva = sec.rva + static_cast<std::uint32_t>(off - sec.rawOffset);
				s.caveSize = static_cast<std::uint32_t>(std::min<std::uint64_t>(watermark, end - off));
				return s;
			}
		}
		return s;
	}

	Renderer ClassifyRenderer(const fs::path& binaries, bool* pathTraced)
	{
		if (pathTraced) *pathTraced = false;
		if (!IsFile(binaries / "d3d9.dll")) return Renderer::Stock;

		// RTX Remix: d3d9.dll is a bridge client for a 64-bit runtime in .trex (started through NvRemixBridge.exe)
		std::error_code ec;
		if (fs::is_directory(binaries / ".trex", ec) || IsFile(binaries / "NvRemixBridge.exe")) {
			// NVIDIA's path tracer and the NGX passthrough build differ in the runtime's option names, as Tweaks tells them
			if (pathTraced) *pathTraced = !FileContains(binaries / ".trex" / "d3d9.dll", {"rtx.ngxPassthrough"});
			return Renderer::Remix;
		}
		if (FileContains(binaries / "d3d9.dll",
						 {"DXVK_CONFIG_FILE", "DXVK_HUD", "DXVK_LOG_LEVEL", "dxvk.conf", "d3d9.useD32forD24"}))
			return Renderer::Dxvk;
		return Renderer::Other;
	}

	Install Inspect(const fs::path& gameDir, const fs::path& exe)
	{
		Install i;
		const fs::path binaries = exe.parent_path();
		i.exe = InspectExe(exe);

		i.scripts = IsFile(gameDir / "TdGame" / "CookedPC" / "MirrorsEdgeTweaksScripts.u");
		if (i.scripts) {
			std::ifstream version(binaries / "MirrorsEdgeTweaksScripts-asset.txt");
			if (version) i.scriptsVersion = Trimmed(std::string(std::istreambuf_iterator<char>(version), {}));
		}
		i.renderer = ClassifyRenderer(binaries, &i.remixPathTraced);
		i.hrtf = IsFile(binaries / "soft_oal.dll");
		return i;
	}

	std::vector<std::string> Describe(const Install& i)
	{
		std::vector<std::string> lines;
		lines.push_back(i.Patched() ? "Mirror's Edge Tweaks: changes found" : "Mirror's Edge Tweaks: no changes found");
		if (!i.exe.readable)
			lines.push_back("MirrorsEdge.exe couldn't be read, so its patches weren't looked for");
		if (i.exe.cave) {
			std::ostringstream out;
			out << "MirrorsEdge.exe has Tweaks' code cave (" << (i.exe.caveIsSection ? "a .cave section" : "in the .text padding") << ", "
				<< i.exe.caveSize << " bytes at 0x" << std::hex << std::uppercase << i.exe.caveRva << std::dec << ")";
			if (!i.exe.tag.empty()) out << ", patched for the '" << i.exe.tag << "' version";
			out << "; pattern scans skip it";
			lines.push_back(out.str());
		}
		if (i.scripts) {
			std::string line = "Tweaks Scripts are installed (TdGame\\CookedPC\\MirrorsEdgeTweaksScripts.u";
			if (!i.scriptsVersion.empty()) line += ", download " + i.scriptsVersion;
			lines.push_back(line + ")");
		}
		if (i.renderer != Renderer::Stock) {
			std::string line = std::string("Direct3D 9: ") + RendererName(i.renderer) + " (Binaries\\d3d9.dll)";
			if (i.renderer == Renderer::Remix)
				line += i.remixPathTraced ? ", path tracing" : ", NGX passthrough";
			line += "; Mirage's menu is drawn through it";
			lines.push_back(line);
		}
		if (i.hrtf) lines.push_back("OpenAL Soft HRTF proxy (Binaries\\soft_oal.dll)");
		return lines;
	}

	std::map<std::string, semver::Version> Components(const Install& i)
	{
		const semver::Version present{1, 0, 0, {}, {}};
		std::map<std::string, semver::Version> out;
		const auto add = [&](const char* name) { out.emplace(std::string(kExternalPrefix) + name, present); };
		if (i.Patched()) add("tweaks");
		if (i.exe.cave) add("tweaks-exe");
		if (i.scripts) add("tweaks-scripts");
		if (i.renderer != Renderer::Stock) add("d3d9-wrapper");
		if (i.renderer == Renderer::Dxvk) add("dxvk");
		if (i.renderer == Renderer::Remix) add("rtx-remix");
		if (i.hrtf) add("openal-hrtf");
		return out;
	}
}
