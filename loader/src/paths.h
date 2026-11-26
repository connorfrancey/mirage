#pragma once

#include <Windows.h>
#include <ShlObj.h>

#include <filesystem>
#include <optional>
#include <string>

#include <platform_folders.h>

#include "core/platform/WinReg/WinReg.hpp"

#pragma comment(lib, "shell32.lib")



namespace paths
{
    namespace fs = std::filesystem;

    // ===============================================================================================
    // Base directories
    // ===============================================================================================

    inline fs::path g_dir;
    inline fs::path g_gameDir;

    // Platform directories
    inline fs::path g_documentsDir;
    inline fs::path g_configHome;
    inline fs::path g_dataHome;
    inline fs::path g_cacheHome;
    inline fs::path g_saveGamesDir;

    // ===============================================================================================
    // Initialization
    // ===============================================================================================

    // Remember the folder the DLL lives in (log + config are stored there).
    inline void Init(HMODULE module)
    {
        wchar_t buf[MAX_PATH]{};
        GetModuleFileNameW(module, buf, MAX_PATH);
        g_dir = std::filesystem::path(buf).parent_path();

        // Assume the DLL is located in the game's Binaries folder.
        if (g_dir.filename() == L"Binaries")
        {
            g_gameDir = g_dir.parent_path();
        }
        else
        {
            g_gameDir = g_dir;
        }

        // Platform-specific directories
        g_documentsDir = fs::u8path(sago::getDocumentsFolder());
        g_configHome = fs::u8path(sago::getConfigHome());
        g_dataHome = fs::u8path(sago::getDataHome());
        g_cacheHome = fs::u8path(sago::getCacheDir());
        g_saveGamesDir = fs::u8path(sago::getSaveGamesFolder2());
    }

    // ===============================================================================================
    // Registry helpers
    // ===============================================================================================

    inline std::optional<std::wstring> ReadRegistryString(HKEY root, const wchar_t* subKey, const wchar_t* valueName)
    {
        try
        {
            winreg::RegKey key;
            key.Open(root, subKey, KEY_READ);

            std::wstring value = key.GetStringValue(valueName);

            if (!value.empty())
            {
                return value;
            }
        }
        catch (...)
        {
            // Registry key or value does not exist
        }

        return std::nullopt;
    }

    // ===============================================================================================
    // Steam
    // ===============================================================================================

    inline std::optional<fs::path> Steam()
    {
        // HKCU:
        // Software\Valve\Steam
        // Value: SteamPath
        if (auto steamPath = ReadRegistryString(
            HKEY_CURRENT_USER,
            L"Software\\Valve\\Steam",
            L"SteamPath"))
        {
            fs::path path(*steamPath);
            path.make_preferred();

            if (fs::exists(path / L"steam.exe"))
            {
                return path;
            }
        }

        // HKLM:
        // SOFTWARE\WOW6432Node\Valve\Steam
        // Value: InstallPath
        if (auto installPath = ReadRegistryString(
            HKEY_LOCAL_MACHINE,
            L"SOFTWARE\\WOW6432Node\\Valve\\Steam",
            L"InstallPath"))
        {
            fs::path path(*installPath);
            path.make_preferred();

            if (fs::exists(path / L"steam.exe"))
            {
                return path;
            }
        }

        return std::nullopt;
    }

    inline std::optional<fs::path> SteamExecutable()
    {
        auto steamPath = Steam();

        if (!steamPath)
        {
            return std::nullopt;
        }

        fs::path executable = *steamPath / L"steam.exe";

        if (fs::exists(executable))
        {
            return executable;
        }

        return std::nullopt;
    }

    inline bool IsSteamGameDirectory(const fs::path& gameDirectory)
    {
        if (gameDirectory.empty() || !fs::is_directory(gameDirectory))
        {
            return false;
        }

        const fs::path executable = gameDirectory / L"Binaries" / L"MirrorsEdge.exe";

        // Steam App ID: 17410
        const fs::path manifest =
            gameDirectory.parent_path().parent_path()
            / L"appmanifest_17410.acf";

        return fs::exists(executable) && fs::exists(manifest);
    }

    // ===============================================================================================
    // Mirage Directories
    // ===============================================================================================

    inline const fs::path& Dir()
    {
        return g_dir;
    }

    inline fs::path Logs()
    {
        return g_dir / L"Logs";
    }

    inline fs::path Mods()
    {
        return g_dir / L"Mods";
    }

    inline fs::path Cache()
    {
        return g_dir / L"Cache";
    }

    inline fs::path MirageConfig()
    {
        return g_dir / L"Config";
    }

    // ===============================================================================================
    // Game directories
    // ===============================================================================================

    inline const fs::path& Game()
    {
        return g_gameDir;
    }

    inline fs::path Binaries()
    {
        return Game() / L"Binaries";
    }

    inline fs::path TdGame()
    {
        return Game() / L"TdGame";
    }

    inline fs::path CookedPC()
    {
        return TdGame() / L"CookedPC";
    }

    inline fs::path GameConfig()
    {
        return TdGame() / L"Config";
    }

    inline fs::path System()
    {
        return TdGame() / L"System";
    }

    // ===============================================================================================
    // User directories
    // ===============================================================================================

    inline fs::path UserGame()
    {
        return g_documentsDir / L"EA Games" / L"Mirror's Edge";
    }

    /// Same as GetDefaultTdGamePath() from Mirror's Edge Tweaks
    inline fs::path UserTdGame()
    {
        return UserGame() / L"TdGame";
    }

    inline fs::path UserConfig()
    {
        return UserTdGame() / L"Config";
    }

    inline fs::path Published()
    {
        return UserTdGame() / L"Published";
    }

    inline fs::path PublishedCookedPC()
    {
        return Published() / L"CookedPC";
    }

    inline fs::path Unpublished()
    {
        return UserTdGame() / L"Unpublished";
    }

    inline fs::path UnpublishedCookedPC()
    {
        return Unpublished() / L"CookedPC";
    }

    inline fs::path SaveFiles()
    {
        return UserTdGame() / L"Savefiles";
    }

    // ===============================================================================================
    // Utilities
    // ===============================================================================================

    inline bool Exists(const fs::path& path)
    {
        return fs::exists(path);
    }

    inline bool IsDirectory(const fs::path& path)
    {
        return fs::exists(path) && fs::is_directory(path);
    }

    inline bool IsValidGameDirectory()
    {
        return Exists(Binaries() / L"MirrorsEdge.exe")
            && IsDirectory(TdGame())
            && IsDirectory(CookedPC());
    }

    inline void CreateMirageDirectories()
    {
        fs::create_directories(Logs());
        fs::create_directories(Mods());
        fs::create_directories(Cache());
        fs::create_directories(MirageConfig());
    }

    // ===============================================================================================
    // Platform directories
    // ===============================================================================================

    inline const fs::path& Documents()
    {
        return g_documentsDir;
    }

    inline const fs::path& ConfigHome()
    {
        return g_configHome;
    }

    inline const fs::path& DataHome()
    {
        return g_dataHome;
    }

    inline const fs::path& CacheHome()
    {
        return g_cacheHome;
    }

    inline const fs::path& SaveGames()
    {
        return g_saveGamesDir;
    }
}
