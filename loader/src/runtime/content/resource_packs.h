#pragma once
/** @file
 * @ingroup mirage_assets
 * @brief Resource pack (.mrp) discovery, config persistence, virtual .tfc registration, and overlay activation.
 */

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace mirage::resource_packs
{
    struct PackStatus
    {
        std::string id;
        std::string name;
        std::string author;
        std::string version;
        std::string description;
        std::filesystem::path path;
        bool enabled = false;
        bool isModPack = false;
        std::string modId;
        std::size_t textureCount = 0;
        std::uint64_t totalBytes = 0;
        bool hasOversizedTextures = false; // Any texture with width > 2048 || height > 2048
        std::string error;
    };

    void Init();
    void Shutdown();
    void Refresh();
    std::vector<PackStatus> List();
    void SetEnabled(const std::string& id, bool enabled);
    void MovePriority(const std::string& id, int delta); // -1 earlier, +1 later (higher priority)
    void RegisterModPacks(const std::string& modId, const std::vector<std::filesystem::path>& mrpFiles);
    void UnregisterModPacks(const std::string& modId);
    void SetAutoSave(bool on); // Off during self-test so user's resource-packs.json is never mutated
    std::filesystem::path PacksDir(); // paths::Dir() / "resource-packs"
}

