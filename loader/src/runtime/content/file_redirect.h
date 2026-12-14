#pragma once
// The engine's package files, redirected (Mirage, step 7): when the game opens a package that a mod's content changes,
// it opens the rewritten copy instead (kernelbase CreateFileW, and GetFileAttributesExW so its size matches). The
// game folder is never written; taking the redirect away gives the original on the next open (the next level load).
//
// A copy can also be made on demand: the first time the game opens such a package, the builder runs right there, in
// the opening thread (a fraction of a second for a map), and its result is opened and remembered.
//
// Once the game has opened a package, it gets the same file for the rest of the session, whatever the table says
// later: the engine keeps file handles open by name and reads a package through more than one of them, so switching
// files under it mixes two layouts (it hung the loader when tried). A change applies to the packages not opened yet,
// and to all of them after a restart.

#include <filesystem>
#include <functional>
#include <map>
#include <set>

namespace mirage::files
{
    // Hooks in place (idempotent). False if a hook couldn't be made, logged.
    bool Install();

    // Hooks gone (at unload: before the hooks are shut down).
    void Uninstall();

    // Builds the copy of `original` and returns its file (empty: none, the original is opened).
    using Builder = std::function<std::filesystem::path(const std::filesystem::path& original)>;

    // The whole table at once: original -> copy for the copies that exist, and the originals whose copy `build` makes
    // when the game first opens them. Paths are compared as full, case-insensitive paths.
    void Set(const std::map<std::filesystem::path, std::filesystem::path>& copies,
             const std::set<std::filesystem::path>& onDemand, Builder build);

    // Virtual file redirects (e.g. CookedPC\MirageRP_*.tfc -> .mrpd shard on disk). Paths are compared as full,
    // case-insensitive paths. Unlike package overlays, absent virtual paths are never frozen into the session table.
    void SetVirtualFiles(const std::map<std::filesystem::path, std::filesystem::path>& virtualFiles);

    // A new table is on its way (a mod's content is being worked out on a worker): while pending, a package the game
    // hasn't opened yet waits for it (at most 20 s) before its file is decided, so a level that loads right after a mod
    // switches on gets the mod's copies, not the originals for the rest of the session. Any thread.
    void SetPending(bool pending);

    // The menu's own reads of the originals, on this thread, while one of these lives: never redirected.
    struct Bypass
    {
        Bypass();

        ~Bypass();

        Bypass(const Bypass&) = delete;

        Bypass& operator=(const Bypass&) = delete;
    };

    // Called with the name of every file the game opens to read (before any redirect), on the opening thread. One
    // observer; null removes it. It must be fast and must not open files through the hooked API itself.
    using OpenObserver = void (*)(const wchar_t* name);
    void SetOpenObserver(OpenObserver observer);

    // Whether an open of `original` now gives a copy (one held for the session, in the table, or to be made on demand)
    bool Redirects(const std::filesystem::path& original);

    // Packages opened this session whose file no longer matches the table (a change waiting for a restart)
    int Held();

    unsigned long long Redirected(); // Opens answered with a copy so far
    unsigned long long Built(); // Copies made on demand so far
}
