#pragma once
// MEModKit and what it leaves in the game folder (Mirage, docs/compatibility.md).
//
// MEModKit extends the Mirror's Edge *editor*, not the game: its patcher makes Binaries\MirrorsEdge_Patched.exe from a
// copy of the game's exe, and that exe loads Binaries\me1x_hook.dll. Mirage's dinput8.dll proxy only loads the menu into
// MirrorsEdge.exe, so the two never run in the same process. They do share the game folder, and that is what this file
// looks at:
//   - the patcher accepts only a few exact builds of the exe (by SHA-256). Mirage's installer sets the 4 GB flag on
//     MirrorsEdge.exe, and Tweaks adds a code cave to it: either makes the patcher refuse it (CheckPatcherInput);
//   - the kit installs files into the game's own folders (TdGame\CookedPC\UI\TdHUDs.upk replaces a game package). The
//     manifest lists every one, so Mirage can tell its own file redirects and overlays to keep off them (Owns);
//   - a mod names the kit in its mod.toml with the ids below (Components).
//
// Pure, like compat/tweaks/tweaks.h: it reads files and nothing else (no Windows headers, no game), so the unit tests
// build real game folders. compat/compat.h is the part that runs inside the game.

#include "runtime/mods/semver.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mirage::compat::memodkit
{
    // Which package the kit came in (the manifest's `profile` line)
    enum class Profile
    {
        Unknown,        // No manifest, or a profile this Mirage doesn't know
        Dev,            // deploy_dev.ps1
        Internal,       // Ships MirrorsEdge_Patched.exe
        Public,         // Ships MEModKitPatcher.exe and no game binary
    };
    const char* ProfileName(Profile p);

    // <game>\MEModKit\manifest.txt, written by the kit's release script (tools/write_manifest.py). Tab separated:
    //     me1x-manifest <TAB> 1
    //     version <TAB> 0.2.9
    //     profile <TAB> public
    //     file <TAB> <sha256> <TAB> <size> <TAB> <path from the game folder, with / >
    struct ManifestFile
    {
        std::string sha256;     // Lower case hex
        std::uint64_t size = 0;
        std::string path;       // Relative to the game folder, '/' separated, as written
        std::string key;        // `path` as Owns() compare it (lower case, '/'): set by ParseManifest
    };

    struct Manifest
    {
        bool valid = false;     // The header is there and its format is one this Mirage reads (1)
        int format = 0;
        std::string version;
        Profile profile = Profile::Unknown;
        std::vector<ManifestFile> files;
    };

    // The text of a manifest. Lines it doesn't understand are skipped (a newer kit may add some); a missing or
    // unknown header gives valid = false and no files.
    Manifest ParseManifest(std::string_view text);

    // Whether a DefaultEditor.ini lists `+ModPackages=<name>` in its [ModPackages] section (what the installer adds
    // for ME1XImport). Section and key names are matched without case, as the engine does.
    bool IniListsModPackage(std::string_view iniText, std::string_view name);

    struct Install
    {
        bool kitFolder = false;                 // <game>\MEModKit
        Manifest manifest;                      // valid = false for a dev install or one with the file removed
        std::optional<semver::Version> version; // The manifest's, else MEModKit\VERSION
        bool hook = false;                      // Binaries\me1x_hook.dll
        bool editorExe = false;                 // Binaries\MirrorsEdge_Patched.exe
        bool unlockedExe = false;               // Binaries\MirrorsEdge_Unlocked.exe: the patcher's preferred input
        bool patcher = false;                   // Binaries\MEModKitPatcher.exe (the public package)
        bool importRegistered = false;          // +ModPackages=ME1XImport in TdGame\Config\DefaultEditor.ini
        bool importFactory = false;             // <user>\TdGame\Unpublished\CookedPC\Script\ME1XImport.u

        // The kit is installed: its DLL, its editor exe, its patcher or a manifest. (An empty MEModKit folder isn't.)
        bool Present() const { return hook || editorExe || unlockedExe || patcher || manifest.valid; }

        // Whether the kit installed this file. `path` is relative to the game folder, with / or \ and any case.
        // Only what the manifest lists: false for everything when there is nonee.
        bool Owns(std::string_view path) const;
    };
}