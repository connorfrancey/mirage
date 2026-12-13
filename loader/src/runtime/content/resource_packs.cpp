#include "runtime/content/resource_packs.h"

#include "paths.h"
#include "runtime/content/file_redirect.h"
#include "runtime/content/packages.h"
#include "runtime/content/resource_pack.h"
#include "runtime/content/texture_overlays.h"
#include "util/glz_compat.h"

#include <Windows.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_set>

namespace mirage::resource_packs
{
    namespace detail
    {
        struct PackConfigEntry
        {
            std::string id;
            bool enabled = true;
        };

        struct PacksConfig
        {
            std::vector<PackConfigEntry> packs;
        };
    }

    namespace
    {
        namespace fs = std::filesystem;

        struct LoadedPack
        {
            PackStatus status;
            std::shared_ptr<const packs::PackReader> reader;
            std::string ownerKey;
        };

        std::mutex g_lock;
        bool g_autoSave = true;
        detail::PacksConfig g_savedConfig;
        std::vector<LoadedPack> g_standalone;
        std::vector<LoadedPack> g_modPacks;
        std::map<std::string, std::vector<fs::path>> g_modPackSources;
        std::vector<std::string> g_activeStandaloneOwners;
        std::vector<std::string> g_activeModOwners;

        fs::path ConfigPath() { return paths::Dir() / "resource-packs.json"; }

        bool IsMrpFile(const fs::path& p)
        {
            std::string ext = p.extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c)
            {
                return static_cast<char>(std::tolower(c));
            });
            return ext == ".mrp";
        }

        std::string LowerPathKey(const fs::path& p)
        {
            const std::u8string u8 = p.generic_u8string();
            std::string s(u8.begin(), u8.end());
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c)
            {
                return static_cast<char>(std::tolower(c));
            });
            return s;
        }

        void LoadConfigLocked()
        {
            g_savedConfig = {};
            std::ifstream in(ConfigPath(), std::ios::binary);
            if (!in) return;
            const std::string text{std::istreambuf_iterator<char>(in), {}};
            if (!jc::read(text, g_savedConfig))
            {
                spdlog::warn("Resource packs: failed to parse {}, ignoring saved order", ConfigPath().string());
                g_savedConfig = {};
            }
        }

        void SaveConfigLocked()
        {
            if (!g_autoSave) return;

            detail::PacksConfig next;
            std::unordered_set<std::string> seen;
            for (const auto& p: g_standalone)
            {
                next.packs.push_back({p.status.id, p.status.enabled});
                seen.insert(p.status.id);
            }
            // Keep entries for packs not currently on disk so their settings survive temporary removal
            for (const auto& e: g_savedConfig.packs)
            {
                if (seen.insert(e.id).second) next.packs.push_back(e);
            }
            g_savedConfig = next;

            const std::string text = jc::dump(next, true) + '\n';
            const fs::path path = ConfigPath();
            fs::path tmp = path;
            tmp += ".tmp";
            {
                std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
                if (!out)
                {
                    spdlog::error("Resource packs: cannot write config to {}", tmp.string());
                    return;
                }
                out << text;
                if (!out.good())
                {
                    spdlog::error("Resource packs: write failed for {}", tmp.string());
                    return;
                }
            }
            if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
                spdlog::error("Resource packs: cannot replace {} (error {})", path.string(), GetLastError());
        }

        LoadedPack OpenPack(const fs::path& mrpPath, bool isModPack, const std::string& modId)
        {
            LoadedPack loaded;
            loaded.status.path = mrpPath;
            loaded.status.isModPack = isModPack;
            loaded.status.modId = modId;

            try
            {
                auto reader = std::make_shared<packs::PackReader>(packs::PackReader::Open(mrpPath));
                const auto& idx = reader->Index();
                loaded.status.id = idx.meta.id.empty() ? mrpPath.stem().string() : idx.meta.id;
                loaded.status.name = idx.meta.name.empty() ? loaded.status.id : idx.meta.name;
                loaded.status.author = idx.meta.author;
                loaded.status.version = idx.meta.version;
                loaded.status.description = idx.meta.description;
                loaded.status.textureCount = idx.textures.size();

                std::error_code ec;
                std::uint64_t totalBytes = fs::file_size(mrpPath, ec);
                if (ec) totalBytes = 0;
                for (std::size_t i = 0; i < idx.shards.size(); ++i)
                {
                    totalBytes += idx.shards[i].byteSize;
                    const fs::path shardPath = reader->ShardPath(static_cast<std::uint16_t>(i));
                    if (!fs::is_regular_file(shardPath, ec))
                    {
                        loaded.status.totalBytes = totalBytes;
                        loaded.status.error = "missing shard file: " + shardPath.filename().string();
                        spdlog::warn("Resource packs: {} ({}): {}", loaded.status.id, mrpPath.filename().string(),
                                     loaded.status.error);
                        return loaded;
                    }
                }
                loaded.status.totalBytes = totalBytes;

                for (const auto& tex: idx.textures)
                {
                    if (tex.width > 2048 || tex.height > 2048)
                    {
                        loaded.status.hasOversizedTextures = true;
                        break;
                    }
                }

                loaded.reader = std::move(reader);
            } catch (const std::exception& ex)
            {
                loaded.status.id = mrpPath.stem().string();
                loaded.status.name = loaded.status.id;
                loaded.status.error = ex.what();
                spdlog::warn("Resource packs: failed to open {}: {}", mrpPath.string(), ex.what());
            }

            return loaded;
        }

        std::vector<textures::Replacement> BuildReplacements(const LoadedPack& pack)
        {
            std::vector<textures::Replacement> reps;
            if (!pack.reader) return reps;
            const auto& texs = pack.reader->Index().textures;
            reps.reserve(texs.size());
            for (const auto& entry: texs)
            {
                textures::Replacement r;
                r.path = entry.objectPath;
                r.pack = textures::PackTextureRef{pack.reader, &entry};
                reps.push_back(std::move(r));
            }
            return reps;
        }

        void SyncTierLocked(const std::vector<const LoadedPack*>& activePacks, textures::Tier tier,
                            std::vector<std::string>& prevOwners, bool forceReorder)
        {
            std::vector<std::string> nextOwners;
            nextOwners.reserve(activePacks.size());
            for (const LoadedPack* p: activePacks) nextOwners.push_back(p->ownerKey);

            // If relative order changed among active packs or a newly active pack precedes an already-active one,
            // deactivate all previous owners first so textures::Activate appends them in the exact priority order.
            bool needFullReset = forceReorder;
            if (!needFullReset)
            {
                bool sawNew = false;
                std::size_t lastPos = 0;
                for (const std::string& owner: nextOwners)
                {
                    const auto it = std::find(prevOwners.begin(), prevOwners.end(), owner);
                    if (it == prevOwners.end())
                    {
                        sawNew = true;
                        continue;
                    }
                    const auto pos = static_cast<std::size_t>(it - prevOwners.begin());
                    if (sawNew || pos < lastPos)
                    {
                        needFullReset = true;
                        break;
                    }
                    lastPos = pos;
                }
            }

            if (needFullReset)
            {
                for (const std::string& owner: prevOwners) textures::Deactivate(owner);
            } else
            {
                std::unordered_set<std::string> nextSet(nextOwners.begin(), nextOwners.end());
                for (const std::string& owner: prevOwners)
                    if (!nextSet.count(owner)) textures::Deactivate(owner);
            }

            for (const LoadedPack* p: activePacks)
                textures::Activate(p->ownerKey, BuildReplacements(*p), tier);

            prevOwners = std::move(nextOwners);
        }

        void SyncLocked(bool forceReorderStandalone = false)
        {
            std::vector<const LoadedPack*> activeStandalone;
            std::vector<const LoadedPack*> activeMod;
            std::map<fs::path, fs::path> virtualFiles;
            const fs::path cooked = packages::CookedDir();

            const auto collectShards = [&](const LoadedPack& p)
            {
                const auto& shards = p.reader->Index().shards;
                for (std::size_t i = 0; i < shards.size(); ++i)
                {
                    const auto idx = static_cast<std::uint16_t>(i);
                    const fs::path vpath = cooked / (p.reader->VirtualTfcName(idx) + ".tfc");
                    virtualFiles[vpath] = p.reader->ShardPath(idx);
                }
            };

            for (const auto& p: g_standalone)
            {
                if (!p.status.enabled || !p.reader) continue;
                activeStandalone.push_back(&p);
                collectShards(p);
            }
            for (const auto& p: g_modPacks)
            {
                if (!p.status.enabled || !p.reader) continue;
                activeMod.push_back(&p);
                collectShards(p);
            }

            // Register virtual .tfc shard redirects before activating overlays
            if (!virtualFiles.empty()) files::Install();
            files::SetVirtualFiles(virtualFiles);

            SyncTierLocked(activeStandalone, textures::Tier::StandalonePack, g_activeStandaloneOwners,
                           forceReorderStandalone);
            SyncTierLocked(activeMod, textures::Tier::ModPack, g_activeModOwners, false);
        }
    }

    std::filesystem::path PacksDir() { return paths::Dir() / "resource-packs"; }

    void SetAutoSave(bool on)
    {
        std::lock_guard lock(g_lock);
        g_autoSave = on;
    }

    void Init()
    {
        {
            std::lock_guard lock(g_lock);
            LoadConfigLocked();
        }
        Refresh();
    }

    void Shutdown()
    {
        std::lock_guard lock(g_lock);
        for (const std::string& owner: g_activeStandaloneOwners) textures::Deactivate(owner);
        for (const std::string& owner: g_activeModOwners) textures::Deactivate(owner);
        g_activeStandaloneOwners.clear();
        g_activeModOwners.clear();
        g_standalone.clear();
        g_modPacks.clear();
        g_modPackSources.clear();
        files::SetVirtualFiles({});
    }

    void Refresh()
    {
        std::lock_guard lock(g_lock);
        const fs::path dir = PacksDir();
        std::vector<fs::path> found;
        std::error_code ec;
        if (fs::is_directory(dir, ec))
        {
            for (const auto& entry: fs::directory_iterator(dir, fs::directory_options::skip_permission_denied, ec))
            {
                if (ec) break;
                if (entry.is_regular_file(ec))
                {
                    if (IsMrpFile(entry.path())) found.push_back(entry.path());
                } else if (entry.is_directory(ec))
                {
                    std::error_code subEc;
                    for (const auto& sub: fs::directory_iterator(entry.path(),
                                                                 fs::directory_options::skip_permission_denied, subEc))
                    {
                        if (subEc) break;
                        if (sub.is_regular_file(subEc) && IsMrpFile(sub.path()))
                            found.push_back(sub.path());
                    }
                }
            }
        }

        std::sort(found.begin(), found.end(), [](const fs::path& a, const fs::path& b)
        {
            return LowerPathKey(a) < LowerPathKey(b);
        });

        std::vector<LoadedPack> discovered;
        discovered.reserve(found.size());
        std::unordered_set<std::string> seenIds;
        for (const fs::path& p: found)
        {
            LoadedPack lp = OpenPack(p, false, {});
            if (!seenIds.insert(lp.status.id).second)
            {
                spdlog::warn("Resource packs: duplicate pack id '{}' at {} (ignored)", lp.status.id, p.string());
                continue;
            }
            lp.ownerKey = "pack:" + lp.status.id;
            discovered.push_back(std::move(lp));
        }

        // Apply saved priority order and enabled state from g_savedConfig
        std::vector<LoadedPack> ordered;
        ordered.reserve(discovered.size());
        std::vector<bool> used(discovered.size(), false);
        for (const auto& cfg: g_savedConfig.packs)
        {
            for (std::size_t i = 0; i < discovered.size(); ++i)
            {
                if (used[i] || discovered[i].status.id != cfg.id) continue;
                used[i] = true;
                discovered[i].status.enabled = cfg.enabled && discovered[i].reader != nullptr;
                ordered.push_back(std::move(discovered[i]));
                break;
            }
        }
        for (std::size_t i = 0; i < discovered.size(); ++i)
        {
            if (used[i]) continue;
            discovered[i].status.enabled = false;
            ordered.push_back(std::move(discovered[i]));
        }

        g_standalone = std::move(ordered);
        SyncLocked(true);

        std::size_t enabledCount = 0;
        for (const auto& p: g_standalone)
        {
            if (!p.status.enabled) continue;
            ++enabledCount;
            if (p.status.hasOversizedTextures)
                spdlog::info(
                    "Resource packs: '{}' contains textures larger than 2048px (TdEngine.ini MaxLODSize may clamp "
                    "in-game resolution to 2048px)",
                    p.status.name);
        }
        if (!g_standalone.empty())
            spdlog::info("Resource packs: {} standalone pack(s) found ({} enabled)", g_standalone.size(), enabledCount);
    }

    std::vector<PackStatus> List()
    {
        std::lock_guard lock(g_lock);
        std::vector<PackStatus> out;
        out.reserve(g_standalone.size() + g_modPacks.size());
        for (const auto& p: g_standalone) out.push_back(p.status);
        for (const auto& p: g_modPacks) out.push_back(p.status);
        return out;
    }

    void SetEnabled(const std::string& id, bool enabled)
    {
        std::lock_guard lock(g_lock);
        const auto it = std::find_if(g_standalone.begin(), g_standalone.end(),
                                     [&](const LoadedPack& p) { return p.status.id == id; });
        if (it == g_standalone.end()) return;
        if (enabled && !it->reader)
        {
            spdlog::warn("Resource packs: cannot enable '{}': {}", id, it->status.error);
            return;
        }
        if (it->status.enabled == enabled) return;
        it->status.enabled = enabled;
        if (enabled && it->status.hasOversizedTextures)
            spdlog::info(
                "Resource packs: '{}' contains textures larger than 2048px (TdEngine.ini MaxLODSize may clamp "
                "in-game resolution to 2048px)",
                it->status.name);
        SaveConfigLocked();
        SyncLocked();
    }

    void MovePriority(const std::string& id, int delta)
    {
        if (delta == 0) return;
        std::lock_guard lock(g_lock);
        const auto it = std::find_if(g_standalone.begin(), g_standalone.end(),
                                     [&](const LoadedPack& p) { return p.status.id == id; });
        if (it == g_standalone.end()) return;
        const int idx = static_cast<int>(it - g_standalone.begin());
        const int target = std::clamp(idx + delta, 0, static_cast<int>(g_standalone.size()) - 1);
        if (target == idx) return;

        if (target < idx)
            std::rotate(g_standalone.begin() + target, g_standalone.begin() + idx, g_standalone.begin() + idx + 1);
        else
            std::rotate(g_standalone.begin() + idx, g_standalone.begin() + idx + 1, g_standalone.begin() + target + 1);

        SaveConfigLocked();
        SyncLocked(true);
    }

    void RegisterModPacks(const std::string& modId, const std::vector<std::filesystem::path>& mrpFiles)
    {
        std::lock_guard lock(g_lock);
        if (const auto it = g_modPackSources.find(modId); it != g_modPackSources.end() && it->second == mrpFiles)
            return;

        std::erase_if(g_modPacks, [&](const LoadedPack& p) { return p.status.modId == modId; });
        g_modPackSources[modId] = mrpFiles;

        for (std::size_t i = 0; i < mrpFiles.size(); ++i)
        {
            LoadedPack lp = OpenPack(mrpFiles[i], true, modId);
            lp.status.enabled = (lp.reader != nullptr);
            lp.ownerKey = "modpack:" + modId + ":" + std::to_string(i) + ":" + lp.status.id;
            if (lp.status.enabled && lp.status.hasOversizedTextures)
                spdlog::info(
                    "[mod {}] resource pack '{}' contains textures larger than 2048px (TdEngine.ini MaxLODSize may "
                    "clamp in-game resolution to 2048px)",
                    modId, lp.status.name);
            g_modPacks.push_back(std::move(lp));
        }

        SyncLocked();
    }

    void UnregisterModPacks(const std::string& modId)
    {
        std::lock_guard lock(g_lock);
        g_modPackSources.erase(modId);
        const auto before = g_modPacks.size();
        std::erase_if(g_modPacks, [&](const LoadedPack& p) { return p.status.modId == modId; });
        if (g_modPacks.size() != before) SyncLocked();
    }
}

