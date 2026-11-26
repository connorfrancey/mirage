#pragma once
// Mirror's Edge Tweaks (https://github.com/softsoundd/MirrorsEdgeTweaks) and the tools it installs, found in the game
// folder (Mirage, docs/compatibility.md).
//
// Tweaks is a separate program: it changes the game's files before the game starts (it patches MirrorsEdge.exe with
// jumps into a code cave and edits the cooked packages), installs its own UnrealScript package, and can put a Direct3D 9
// runtime (DXVK, RTX Remix) and an OpenAL Soft proxy next to the exe. Mirage never talks to it. What Mirage can do is
// notice what it left behind and keep out of its way:
//   - the log says what was found, so a report that something doesn't work next to Tweaks carries the facts;
//   - pattern scans skip the code cave, whose copies of the game's instructions would otherwise match a pattern;
//   - a mod names the tools in its mod.toml (`[incompatible]`, `[dependencies]`, `[optional]`) with the ids below.
//
// This file is pure: it reads files and nothing else (no Windows headers, no game), so the unit tests build real game
// folders. compat/compat.h is the part that runs inside the game.

#include "runtime/mods/semver.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "../../../../../../../Program Files (x86)/Microsoft Visual Studio/18/BuildTools/VC/Tools/MSVC/14.52.37025/include/filesystem"
#include "../../../../../../../Program Files (x86)/Microsoft Visual Studio/18/BuildTools/VC/Tools/MSVC/14.52.37025/include/filesystem"
#include "../../../../../../../Program Files (x86)/Microsoft Visual Studio/18/BuildTools/VC/Tools/MSVC/14.52.37025/include/filesystem"
#include "../../../../../../../Program Files (x86)/Microsoft Visual Studio/18/BuildTools/VC/Tools/MSVC/14.52.37025/include/filesystem"
#include "../../../../../../../Program Files (x86)/Microsoft Visual Studio/18/BuildTools/VC/Tools/MSVC/14.52.37025/include/filesystem"

namespace mirage::compat
{
    // Mod IDs that name a tool in the game folder instead of a mod (see Components). A mod can't have one.
    inline constexpr const char* kExternalPrefix = "external.";

    // The Direct3D runtime the game loads: Windows' own, or the d3d9.dll beside MirrorsEdge.exe
    enum class Renderer
    {
        Stock,      // No d3d9.dll in Binaries
        Dxvk,       //
        Remix,      // RTX Remix's bridge client (d3d9.dll) with its runtime ih Binaries\.trex
        Other,      // Some other wrapper (ReShade, dgVoodoo, ENB, ...)
    };
    const char* RendererName(Renderer r);

    // MirrorsEdge.exe as Tweaks' patches leave it. Tweaks puts its added code in a section named `.cave` and records the
    // game version it patched there; an exe with no room for another section header gets the cave in the padding at the
    // end of .text instead (the tag is found the way Tweaks finds it: in the last 8 KB of .text, on a 16-byte boundary).
    struct ExeState
    {
        bool readable = false;              // The file exists and is a PE image
        bool cave = false;                  // Tweaks' cave is there (a .cave section, or the tag in the .text padding)
        bool caveIsSection = false;         // ... as a section of its own
        std::uint32_t caveRva = 0;          // Where it is in the loaded image (offset from the image base)
        std::uint32_t caveSize = 0;         // Its extent: the whole section, or the part of the padding in use
        std::string tag;                    // The game version Tweaks recorded ("steam", "gog", ...); "" if none
        bool largeAddressAware = false;     // The "4GB patch" (util/pe_laa.h), Mirage's or someone else's
    };

    struct Install
    {
        ExeState exe;
        bool scripts = false;                   // TdGame\CookedPC\MirrorsEdgeTweaksScripts.u
        std::string scriptsVersion;             // The downloaded Tweaks recorded for it (an HTTP validator, not a semver)
        Renderer renderer = Renderer::Stock;
        bool remixPathTraced = false;           // Remix without its NGX passthrough: a path tracer, not an upscaler
        bool hrtf = false;                      // Binaries\soft_oal.dll: Tweaks' OpenAL Soft HRTF proxy

        // Tweaks has changed this install (the exe or the scripts: the d3d9.dll and the audio proxy may be someone else's)
        bool Patched() const { return exe.cave || scripts; }
    };

    // The exe's state. Reads the headers and a few bytes, never the whole 30 MB.
    ExeState InspectExe(const std::filesystem::path& exe);
    // Which runtime Binaries\dxd9.dll is. `pathTraced` is set for the Remix without NGX passthrough.
    Renderer ClassifyRenderer(const std::filesystem::path& binaries, bool* pathTraced = nullptr);
    // <gameDir> holds Binaries and TdGame; `exe` is the running MirrorsEdge.exe.
    Install Inspect(const std::filesystem::path& gameDir, const std::filesystem::path& exe);
    inline Install Inspect(const std::filesystem::path& gameDir)
    {
        return Inspect(gameDir, gameDir / "Binaries" / "MirrorsEdge.exe");      // TODO: Move to a path util.
    }

    // What the log says, one line each (always at least one)
    std::vector<std::string> Describe(const Install& install);

    // What a mod.toml can name, only for what is there. Versions are 1.0.0 whatever the tool's own: the ids say that
    // something is installed, and `*` is the range to use.
    //   external.tweaks          the exe or the scripts were changed by Tweaks
    //   external.tweaks-exe      MirrorsEdge.exe carries Tweaks' cave
    //   external.tweaks-scripts  MirrorsEdgeTweaksScripts.u is installed
    //   external.d3d9-wrapper    any d3d9.dll in Binaries
    //   external.dxvk, external.rtx-remix
    //   external.openal-hrtf     Tweaks' OpenAL Soft proxy
    std::map<std::string, mirage::semver::Version> Components(const Install& install);
}
