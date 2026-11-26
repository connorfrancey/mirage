#pragma once

// The compatibility layer inside the game (Mirage, docs/compatibility.md): what compat/tweaks.h found in the game
// folder, kept for the loader, logged once, and the questions the rest of the loader asks of it. Windows only.

#include "tweaks/tweaks.h"

#include <cstdint>
#include <map>
#include <string>

#include "../runtime/mods/semver.h"

namespace mirage::compat
{
    // Looks at the game folder once (the first call; later calls do nothing) and logs what it found. Before the
    // pattern scans and the mods' discovery.
    void Init();

    // What Init found (Init runs first if it hasn't)
    const Install& Get();

    // Whether an address in the running exe is inside Tweaks' code cave. Pattern matches there are copies of the game's
    // instructions, not the game's functions.
    bool InCave(std::uintptr_t address);
    // The same for an offset from the exe's image base
    bool InCaveRva(std::size_t rva);

    // What mods can name in their mod.toml (tweaks.h: Components), from what Init found
    const std::map<std::string, mirage::semver::Version>& Components();
}
