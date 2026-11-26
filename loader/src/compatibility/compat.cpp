#include "compat.h"

#include <Windows.h>
#include <spdlog/spdlog.h>

#include <mutex>

namespace mirage::compat
{
    namespace
    {
        std::once_flag g_once;
        Install g_install;
        std::map<std::string, semver::Version> g_components;

        void Run()
        {
            wchar_t buffer[MAX_PATH]{};
            GetModuleFileNameW(nullptr, buffer, MAX_PATH);
            const std::filesystem::path exe(buffer);
            // <game>\Binaries\MirrorsEdge.exe: Tweaks' packages are under <game>\TdGame, its other files beside the exe
            g_install = Inspect(exe.parent_path().parent_path(), exe);
            g_components = mirage::compat::Components(g_install);
            for (const std::string& line : Describe(g_install)) spdlog::info("Compat: {}", line);
            if (!g_components.empty()) {
                std::string ids;
                for (const auto& [id, version] : g_components) ids += (ids.empty() ? "" : ", ") + id;
                spdlog::info("Compat: mods can name {}", ids);
            }
        }
    }

    void Init() { std::call_once(g_once, Run); }

    const Install& Get()
    {
        Init();
        return g_install;
    }

    bool InCaveRva(std::size_t rva)
    {
        const ExeState& exe = Get().exe;
        return exe.cave && exe.caveSize != 0 && rva >= exe.caveRva && rva - exe.caveRva < exe.caveSize;
    }

    bool InCave(std::uintptr_t address)
    {
        const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
        return address >= base && InCaveRva(address - base);
    }

    const std::map<std::string, semver::Version>& Components()
    {
        Init();
        return g_components;
    }
}
