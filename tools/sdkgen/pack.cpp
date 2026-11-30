// mirage_pack: offline resource pack (.mrp / .mrpd) builder, inspector, and verifier.

#include "pack_scan.h"

#include "runtime/content/resource_pack.h"
#include "runtime/content/texture_files.h"

#include <UnrealLib/Assets/Texture.hpp>
#include <UnrealLib/Linker/Linker.hpp>
#include <UnrealLib/Linker/ReflectionSchema.hpp>
#include <UnrealLib/Package/Package.hpp>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fs = std::filesystem;
using namespace mirage::packs;
using namespace mirage::pack_tool;
using UnrealLib::Assets::PixelFormat;

namespace
{
	std::string FormatBytes(std::uint64_t bytes)
	{
		char buf[64];
		if (bytes >= 1024ull * 1024ull * 1024ull) {
			std::snprintf(buf, sizeof buf, "%.2f GiB", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
		} else if (bytes >= 1024ull * 1024ull) {
			std::snprintf(buf, sizeof buf, "%.2f MiB", static_cast<double>(bytes) / (1024.0 * 1024.0));
		} else if (bytes >= 1024ull) {
			std::snprintf(buf, sizeof buf, "%.2f KiB", static_cast<double>(bytes) / 1024.0);
		} else {
			std::snprintf(buf, sizeof buf, "%llu B", static_cast<unsigned long long>(bytes));
		}
		return buf;
	}

	std::string SanitizeId(std::string s)
	{
		std::string out;
		out.reserve(s.size());
		for (unsigned char c : s) {
			if (std::isalnum(c)) out.push_back(static_cast<char>(std::tolower(c)));
			else if (c == '-' || c == '_') out.push_back(static_cast<char>(c));
			else if (c == ' ' || c == '.') out.push_back('-');
		}
		if (out.empty()) out = "resource-pack";
		return out;
	}

	struct CookedTexInfo
	{
		PixelFormat format = PixelFormat::Unknown;
		bool srgb = true;
		bool neverStream = false;
	};

	std::string CookedFullPath(const UnrealLib::Package& p, UnrealLib::ObjectIndex idx, const std::string& pkgName)
	{
		UnrealLib::ObjectIndex top = idx;
		for (UnrealLib::ObjectIndex o = p.outer(idx); !o.is_null(); o = p.outer(o)) top = o;
		const std::string path = p.object_path(idx);
		if (top != idx && p.class_name(top) == "Package") return detail::LowerAscii(path);
		return detail::LowerAscii(pkgName + "." + path);
	}

	// Fallback lookup of original PixelFormat/srgb/NeverStream from CookedPC for textures not in a manifest.
	std::unordered_map<std::string, CookedTexInfo> LookupCookedTextures(
		const fs::path& cookedDir,
		std::unordered_set<std::string> remaining)
	{
		std::unordered_map<std::string, CookedTexInfo> found;
		if (remaining.empty() || !fs::is_directory(cookedDir)) return found;

		std::vector<fs::path> allFiles;
		for (const auto& entry : fs::recursive_directory_iterator(cookedDir)) {
			if (!entry.is_regular_file()) continue;
			const std::string ext = detail::LowerAscii(entry.path().extension().string());
			if (ext == ".upk" || ext == ".me1") allFiles.push_back(entry.path());
		}

		// Prioritize packages whose stem matches the first path segment of any remaining texture
		std::unordered_set<std::string> wantedPkgs;
		for (const std::string& path : remaining) {
			const std::size_t dot = path.find('.');
			if (dot != std::string::npos) wantedPkgs.insert(path.substr(0, dot));
		}
		std::stable_partition(allFiles.begin(), allFiles.end(), [&](const fs::path& p) {
			return wantedPkgs.contains(detail::LowerAscii(p.stem().string()));
		});

		constexpr std::size_t kPackagesPerLinker = 40;
		std::unique_ptr<UnrealLib::Linker> linker;
		std::unique_ptr<UnrealLib::ReflectionSchema> schema;
		std::size_t used = 0;

		auto refreshLinker = [&]() {
			schema.reset();
			linker = std::make_unique<UnrealLib::Linker>();
			linker->add_search_path(cookedDir, true);
			schema = std::make_unique<UnrealLib::ReflectionSchema>(*linker);
			for (const char* name : {"Core", "Engine", "GameFramework", "TdGame"}) {
				if (const UnrealLib::Package* p = linker->find_package(name))
					schema->add_package(*p);
			}
			used = 0;
		};

		refreshLinker();

		for (const fs::path& file : allFiles) {
			if (remaining.empty()) break;
			const std::string pkgName = file.stem().string();
			try {
				if (used >= kPackagesPerLinker) refreshLinker();
				const UnrealLib::Package* p = linker->find_package(pkgName);
				if (!p) continue;

				const auto& exports = p->exports();
				for (std::size_t i = 0; i < exports.size() && !remaining.empty(); ++i) {
					const auto idx = UnrealLib::ObjectIndex::from_export(i);
					const std::string cls = p->class_name(idx);
					if (!UnrealLib::Assets::is_texture2d_class(cls)) continue;
					const std::string key = CookedFullPath(*p, idx, pkgName);
					if (!remaining.contains(key)) continue;

					try {
						const UnrealLib::Assets::Texture2D tex =
							UnrealLib::Assets::read_texture2d(*linker, {p, idx}, schema.get());
						CookedTexInfo info;
						info.format = tex.format;
						info.srgb = tex.srgb;
						info.neverStream = tex.properties.get_bool("NeverStream").value_or(false);
						found[key] = info;
						remaining.erase(key);
					} catch (...) {
						// Ignore unreadable copy; another package may hold a valid copy
					}
				}
				if (pkgName != "Core" && pkgName != "Engine" && pkgName != "GameFramework" && pkgName != "TdGame")
					++used;
			} catch (...) {
				refreshLinker();
			}
		}
		return found;
	}

	struct BuildOptions
	{
		fs::path inputDir;
		fs::path outputMrp;
		std::string id;
		std::string name;
		std::string author;
		std::string version = "1.0.0";
		std::string description;
		fs::path manifestPath;
		fs::path cookedDir;
		bool onlyModified = false;
		int maxSize = 0;
		unsigned int threads = std::max(1u, std::thread::hardware_concurrency());
		std::optional<PixelFormat> formatOverride;
		bool autoAlpha = true;
	};

	int CmdBuild(const BuildOptions& opt)
	{
		std::vector<ScannedTexture> scanned = ScanTextureDirectory(opt.inputDir);
		if (scanned.empty()) {
			std::fprintf(stderr, "mirage_pack: no supported texture files found in %s\n",
			             detail::PathUtf8(opt.inputDir).c_str());
			return 1;
		}

		// Load manifest (explicit --manifest or auto-detected <input_dir>/mirage-textures.json)
		std::unordered_map<std::string, ManifestTexture> manifest;
		fs::path manifestToUse = opt.manifestPath;
		if (manifestToUse.empty()) {
			const fs::path autoManifest = opt.inputDir / "mirage-textures.json";
			if (fs::is_regular_file(autoManifest)) manifestToUse = autoManifest;
		}
		if (!manifestToUse.empty()) {
			manifest = LoadTextureManifest(manifestToUse);
			std::fprintf(stderr, "mirage_pack: loaded %zu manifest entries from %s\n",
			             manifest.size(), detail::PathUtf8(manifestToUse).c_str());
		}

		// Filter --only-modified and collect any paths missing from manifest for --cooked fallback
		struct WorkItem
		{
			ScannedTexture scanned;
			PixelFormat targetFormat = PixelFormat::DXT1;
			std::uint8_t flags = kTexFlagSrgb;
		};

		std::vector<WorkItem> work;
		work.reserve(scanned.size());
		std::unordered_set<std::string> needCooked;
		std::size_t skippedUnmodified = 0;

		for (ScannedTexture& s : scanned) {
			const auto mit = manifest.find(s.objectPath);
			if (opt.onlyModified && mit != manifest.end() && !mit->second.sourceHash.empty()) {
				const std::string curHash = HashFileFnv1a64Hex(s.filePath);
				if (curHash == mit->second.sourceHash) {
					++skippedUnmodified;
					continue;
				}
			}

			WorkItem item;
			item.scanned = std::move(s);
			if (mit != manifest.end()) {
				item.targetFormat = mirage::textures::CanEncode(mit->second.format)
					                    ? mit->second.format
					                    : PixelFormat::DXT1;
				item.flags = 0;
				if (mit->second.srgb) item.flags |= kTexFlagSrgb;
				if (mit->second.neverStream || mit->second.cubemapFace) item.flags |= kTexFlagForceNeverStream;
			} else {
				item.targetFormat = PixelFormat::DXT1;
				item.flags = kTexFlagSrgb;
				if (!opt.cookedDir.empty() && !item.scanned.isDds) {
					needCooked.insert(item.scanned.objectPath);
				}
			}
			work.push_back(std::move(item));
		}

		if (work.empty()) {
			std::fprintf(stderr, "mirage_pack: nothing to pack (%zu unmodified textures skipped)\n",
			             skippedUnmodified);
			return 1;
		}

		// Optional CookedPC fallback for textures not in the manifest
		if (!needCooked.empty() && !opt.cookedDir.empty()) {
			std::fprintf(stderr, "mirage_pack: looking up %zu textures in %s...\n",
			             needCooked.size(), detail::PathUtf8(opt.cookedDir).c_str());
			const auto cookedInfo = LookupCookedTextures(opt.cookedDir, std::move(needCooked));
			for (WorkItem& item : work) {
				const auto cit = cookedInfo.find(item.scanned.objectPath);
				if (cit == cookedInfo.end()) continue;
				if (mirage::textures::CanEncode(cit->second.format))
					item.targetFormat = cit->second.format;
				item.flags = 0;
				if (cit->second.srgb) item.flags |= kTexFlagSrgb;
				if (cit->second.neverStream) item.flags |= kTexFlagForceNeverStream;
			}
		}

		// Apply --format-override if specified
		if (opt.formatOverride.has_value()) {
			for (WorkItem& item : work) item.targetFormat = *opt.formatOverride;
		}

		PackMetadata meta;
		meta.name = opt.name.empty() ? opt.outputMrp.stem().string() : opt.name;
		meta.id = opt.id.empty() ? SanitizeId(opt.outputMrp.stem().string()) : opt.id;
		meta.author = opt.author;
		meta.version = opt.version;
		meta.description = opt.description;

		if (opt.outputMrp.has_parent_path()) {
			fs::create_directories(opt.outputMrp.parent_path());
		}

		PackWriter writer(opt.outputMrp, meta);

		const std::size_t threadCount = std::max<std::size_t>(1u, opt.threads);
		const std::size_t batchSize = std::max<std::size_t>(1u, threadCount * 2u);
		const std::size_t total = work.size();
		std::size_t encodedCount = 0;
		std::size_t failedCount = 0;

		struct BatchResult
		{
			mirage::textures::Encoded encoded;
			std::string error;
		};

		for (std::size_t batchStart = 0; batchStart < total; batchStart += batchSize) {
			const std::size_t batchEnd = std::min(total, batchStart + batchSize);
			const std::size_t count = batchEnd - batchStart;
			std::vector<BatchResult> results(count);
			std::atomic<std::size_t> nextLocal{0};

			auto worker = [&]() {
				for (;;) {
					const std::size_t local = nextLocal.fetch_add(1u, std::memory_order_relaxed);
					if (local >= count) break;
					const WorkItem& item = work[batchStart + local];
					try {
						PrepareOptions prep;
						prep.targetFormat = item.targetFormat;
						prep.maxSize = opt.maxSize;
						prep.autoAlpha = opt.autoAlpha;
						results[local].encoded = PrepareTextureImage(item.scanned.filePath, prep);
					} catch (const std::exception& ex) {
						results[local].error = ex.what();
					}
				}
			};

			const std::size_t workersToSpawn = std::min(threadCount, count);
			if (workersToSpawn <= 1u) {
				worker();
			} else {
				std::vector<std::thread> pool;
				pool.reserve(workersToSpawn - 1u);
				for (std::size_t t = 1u; t < workersToSpawn; ++t) pool.emplace_back(worker);
				worker();
				for (std::thread& th : pool) th.join();
			}

			// Stream results in deterministic sorted order into PackWriter, then free memory before next batch
			for (std::size_t local = 0; local < count; ++local) {
				const WorkItem& item = work[batchStart + local];
				if (!results[local].error.empty()) {
					++failedCount;
					std::fprintf(stderr, "mirage_pack: error [%s]: %s\n",
					             item.scanned.objectPath.c_str(), results[local].error.c_str());
					continue;
				}
				writer.AddTexture(item.scanned.objectPath, results[local].encoded, item.flags);
				results[local].encoded.mips.clear();
				results[local].encoded.mips.shrink_to_fit();
				++encodedCount;
			}

			if (batchEnd % 50 == 0 || batchEnd == total) {
				std::fprintf(stderr, "mirage_pack: [%zu/%zu] encoded %zu, failed %zu\n",
				             batchEnd, total, encodedCount, failedCount);
			}
		}

		if (failedCount > 0) {
			std::fprintf(stderr, "mirage_pack: build failed with %zu error(s)\n", failedCount);
			return 1;
		}

		const PackIndex idx = writer.Finish();
		std::uint64_t totalShardBytes = 0;
		for (const ShardInfo& s : idx.shards) totalShardBytes += s.byteSize;

		std::printf("mirage_pack: wrote %s (%zu textures, %zu shard(s), %s",
		            detail::PathUtf8(opt.outputMrp).c_str(),
		            idx.textures.size(),
		            idx.shards.size(),
		            FormatBytes(totalShardBytes).c_str());
		if (skippedUnmodified > 0) std::printf(", %zu unmodified skipped", skippedUnmodified);
		std::printf(")\n");
		return 0;
	}

	int CmdInspect(const fs::path& mrpPath)
	{
		const PackReader reader = PackReader::Open(mrpPath);
		const PackIndex& idx = reader.Index();

		std::printf("Pack: %s\n", detail::PathUtf8(mrpPath).c_str());
		std::printf("  ID:          %s\n", idx.meta.id.c_str());
		std::printf("  Name:        %s\n", idx.meta.name.c_str());
		if (!idx.meta.author.empty()) std::printf("  Author:      %s\n", idx.meta.author.c_str());
		if (!idx.meta.version.empty()) std::printf("  Version:     %s\n", idx.meta.version.c_str());
		if (!idx.meta.description.empty()) std::printf("  Description: %s\n", idx.meta.description.c_str());
		std::printf("  Pack Hash:   %016llx\n", static_cast<unsigned long long>(idx.meta.packHash));

		std::uint64_t totalShardBytes = 0;
		std::printf("\nShards (%zu):\n", idx.shards.size());
		for (std::size_t i = 0; i < idx.shards.size(); ++i) {
			const ShardInfo& s = idx.shards[i];
			totalShardBytes += s.byteSize;
			std::printf("  [%zu] %-32s %12s (%llu bytes)  tfc=%s  hash=%016llx\n",
			            i,
			            s.filename.c_str(),
			            FormatBytes(s.byteSize).c_str(),
			            static_cast<unsigned long long>(s.byteSize),
			            reader.VirtualTfcName(static_cast<std::uint16_t>(i)).c_str(),
			            static_cast<unsigned long long>(s.contentHash));
		}

		std::map<PixelFormat, std::size_t> byFormat;
		std::uint64_t totalMipBytes = 0;
		std::uint16_t maxW = 0, maxH = 0;
		std::size_t over2048 = 0;
		for (const TextureEntry& t : idx.textures) {
			++byFormat[t.format];
			maxW = std::max(maxW, t.width);
			maxH = std::max(maxH, t.height);
			if (t.width > 2048 || t.height > 2048) ++over2048;
			for (const MipRecord& m : t.mips) totalMipBytes += m.byteSize;
		}

		std::printf("\nResources:\n");
		std::printf("  Texture2D:   %zu\n", idx.textures.size());
		std::printf("  Max Size:    %ux%u\n", static_cast<unsigned>(maxW), static_cast<unsigned>(maxH));
		if (over2048 > 0) {
			std::printf("  >2048px:     %zu texture(s) (note: TdEngine.ini MaxLODSize may clamp >2048px in-game)\n",
			            over2048);
		}
		std::printf("  Mip Payload: %s (%llu bytes)\n",
		            FormatBytes(totalMipBytes).c_str(),
		            static_cast<unsigned long long>(totalMipBytes));
		std::printf("  Total Size:  %s (%llu bytes)\n",
		            FormatBytes(totalShardBytes).c_str(),
		            static_cast<unsigned long long>(totalShardBytes));

		if (!byFormat.empty()) {
			std::printf("\nFormats:\n");
			for (const auto& [fmt, count] : byFormat) {
				const std::string_view name = UnrealLib::Assets::to_string(fmt);
				std::printf("  %-14.*s %zu\n", static_cast<int>(name.size()), name.data(), count);
			}
		}
		return 0;
	}

	int CmdVerify(const fs::path& mrpPath)
	{
		const VerifyResult res = VerifyPack(mrpPath);
		if (!res.ok) {
			std::fprintf(stderr, "mirage_pack: FAILED verification for %s (%zu error(s)):\n",
			             detail::PathUtf8(mrpPath).c_str(), res.errors.size());
			for (const std::string& err : res.errors) {
				std::fprintf(stderr, "  - %s\n", err.c_str());
			}
			return 1;
		}
		const PackReader reader = PackReader::Open(mrpPath);
		std::printf("mirage_pack: OK (%s: %zu textures, %zu shard(s), hash=%016llx)\n",
		            reader.Index().meta.id.c_str(),
		            reader.Index().textures.size(),
		            reader.Index().shards.size(),
		            static_cast<unsigned long long>(reader.Index().meta.packHash));
		return 0;
	}

	void PrintUsage()
	{
		std::fprintf(
			stderr,
			"usage:\n"
			"  mirage_pack build <input_dir> <output.mrp> [options]\n"
			"      --id <id>                  Pack identifier (default: derived from output filename)\n"
			"      --name <name>              Display name\n"
			"      --author <author>          Pack author\n"
			"      --pack-version <ver>       Pack version string (default: 1.0.0)\n"
			"      --description <text>       Pack description\n"
			"      --manifest <json>          Path to mirage-textures.json (auto-detected in input_dir)\n"
			"      --cooked <CookedPC>        Optional CookedPC fallback for original pixel formats\n"
			"      --only-modified            Skip files whose hash matches mirage-textures.json\n"
			"      --max-size <N>             Cap maximum texture width/height (e.g. 2048, 4096)\n"
			"      --threads <N>              Parallel encoder threads (default: hardware concurrency)\n"
			"      --format-override <fmt>    Force pixel format (DXT1, DXT3, DXT5, A8R8G8B8, G8)\n"
			"      --no-auto-alpha            Do not auto-upgrade DXT1 -> DXT5 when alpha < 255\n"
			"  mirage_pack inspect <pack.mrp>\n"
			"  mirage_pack verify <pack.mrp>\n");
	}
}

int main(int argc, char** argv)
{
	try {
		const std::string mode = argc > 1 ? argv[1] : "";
		if (mode == "inspect" && argc == 3) {
			return CmdInspect(argv[2]);
		}
		if (mode == "verify" && argc == 3) {
			return CmdVerify(argv[2]);
		}
		if (mode == "build" && argc >= 4) {
			BuildOptions opt;
			opt.inputDir = argv[2];
			opt.outputMrp = argv[3];
			for (int i = 4; i < argc; ++i) {
				const std::string arg = argv[i];
				auto needVal = [&](const char* flag) -> std::string {
					if (i + 1 >= argc) throw std::runtime_error(std::string("missing value for ") + flag);
					return argv[++i];
				};
				if (arg == "--id") opt.id = needVal("--id");
				else if (arg == "--name") opt.name = needVal("--name");
				else if (arg == "--author") opt.author = needVal("--author");
				else if (arg == "--pack-version") opt.version = needVal("--pack-version");
				else if (arg == "--description") opt.description = needVal("--description");
				else if (arg == "--manifest") opt.manifestPath = needVal("--manifest");
				else if (arg == "--cooked") opt.cookedDir = needVal("--cooked");
				else if (arg == "--only-modified") opt.onlyModified = true;
				else if (arg == "--no-auto-alpha") opt.autoAlpha = false;
				else if (arg == "--max-size") {
					opt.maxSize = std::stoi(needVal("--max-size"));
					if (opt.maxSize <= 0) throw std::runtime_error("--max-size must be positive");
				} else if (arg == "--threads") {
					const int t = std::stoi(needVal("--threads"));
					if (t <= 0) throw std::runtime_error("--threads must be positive");
					opt.threads = static_cast<unsigned int>(t);
				} else if (arg == "--format-override") {
					const std::string val = needVal("--format-override");
					const PixelFormat fmt = ParsePixelFormat(val);
					if (!mirage::textures::CanEncode(fmt)) {
						throw std::runtime_error("unsupported --format-override '" + val +
						                         "' (expected DXT1, DXT3, DXT5, A8R8G8B8, or G8)");
					}
					opt.formatOverride = fmt;
				} else {
					std::fprintf(stderr, "mirage_pack: unknown option '%s'\n", arg.c_str());
					PrintUsage();
					return 2;
				}
			}
			return CmdBuild(opt);
		}
		PrintUsage();
		return 2;
	} catch (const std::exception& ex) {
		std::fprintf(stderr, "mirage_pack: %s\n", ex.what());
		return 1;
	}
}
