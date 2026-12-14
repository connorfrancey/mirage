#include "runtime/content/load_progress.h"

#include "paths.h"
#include "runtime/content/file_redirect.h"
#include "util/glz_compat.h"

#include <Windows.h>
#include <imgui.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cwchar>
#include <cwctype>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <unordered_set>

namespace mirage::load_progress
{
    namespace
    {
        using Clock = std::chrono::steady_clock;

        std::mutex g_mutex;
        bool g_loaded = false;                          // The remembered totals are read
        std::map<std::string, unsigned long long> g_totals; // map package (lower case) -> bytes opened in its last load
        bool g_dirty = false;

        std::atomic<bool> g_loading{false};
        std::unordered_set<std::wstring> g_seen;        // Files already counted in this load (lower case)
        unsigned long long g_opened = 0;                // Bytes of the packages opened in this load
        std::string g_key;                              // The map package of this load ("" until it is opened)
        Clock::time_point g_start;
        float g_shown = 0.f;                            // The bar never goes backwards

        std::filesystem::path TotalsFile() { return paths::Dir() / "cache" / "level-load-sizes.json"; }

        void LoadTotals()
        {
            if (g_loaded) return;
            g_loaded = true;
            std::ifstream in(TotalsFile(), std::ios::binary);
            if (!in) return;
            std::ostringstream ss;
            ss << in.rdbuf();
            const jc::json j = jc::parse(ss.str());
            if (!j.is_object()) return;
            for (const auto& [k, v] : j.get_object())
                if (v.is_number()) g_totals[k] = static_cast<unsigned long long>(v.as<double>());
        }

        void SaveTotals()
        {
            if (!g_dirty) return;
            g_dirty = false;
            jc::json j = jc::new_object();
            for (const auto& [k, v] : g_totals) j.get_object()[k] = static_cast<double>(v);
            std::error_code ec;
            std::filesystem::create_directories(TotalsFile().parent_path(), ec);
            std::ofstream out(TotalsFile(), std::ios::binary | std::ios::trunc);
            if (out) out << jc::dump(j, true);
        }

        std::wstring Lower(const wchar_t* s)
        {
            std::wstring out(s);
            std::transform(out.begin(), out.end(), out.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
            return out;
        }

        bool EndsWith(const std::wstring& s, const wchar_t* suffix)
        {
            const std::size_t n = std::wcslen(suffix);
            return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
        }

        // The engine opens a level's packages (and its textures' .tfc files) as it loads
        void OnOpen(const wchar_t* name)
        {
            if (!g_loading.load(std::memory_order_relaxed) || !name) return;
            const std::wstring lower = Lower(name);
            if (!(EndsWith(lower, L".upk") || EndsWith(lower, L".u") || EndsWith(lower, L".tfc") || EndsWith(lower, L".udk")))
                return;
            files::Bypass bypass; // Our own size query is never redirected or built on demand
            WIN32_FILE_ATTRIBUTE_DATA info{};
            if (!GetFileAttributesExW(name, GetFileExInfoStandard, &info)) return;
            const unsigned long long size = (static_cast<unsigned long long>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
            std::lock_guard lock(g_mutex);
            if (!g_loading.load() || !g_seen.insert(lower).second) return;
            g_opened += size;
            if (g_key.empty()) {
                const std::size_t maps = lower.find(L"\\maps\\");
                if (maps != std::wstring::npos) {
                    const std::size_t slash = lower.find_last_of(L"\\/");
                    const std::wstring stem = lower.substr(slash + 1, lower.size() - slash - 1 - (EndsWith(lower, L".udk") ? 4 : 4));
                    g_key.assign(stem.begin(), stem.end());
                }
            }
        }
    } // namespace

    void Init()
    {
        { std::lock_guard lock(g_mutex); LoadTotals(); }
        files::SetOpenObserver(&OnOpen);
    }

    void OnLevelLoad(bool finished, const std::string& /*map*/)
    {
        std::lock_guard lock(g_mutex);
        if (!finished) {
            g_seen.clear();
            g_opened = 0;
            g_key.clear();
            g_shown = 0.f;
            g_start = Clock::now();
            g_loading = true;
            return;
        }
        if (g_loading.exchange(false) && !g_key.empty() && g_opened > 0) {
            g_totals[g_key] = g_opened; // The latest load: a level's size changes when mods change its packages
            g_dirty = true;
            SaveTotals();
            spdlog::debug("Load progress: {} loaded, {:.0f} MB of packages opened in {:.1f} s", g_key,
                          g_opened / 1048576.0, std::chrono::duration<double>(Clock::now() - g_start).count());
        }
    }

    void Draw()
    {
        if (!g_loading.load(std::memory_order_relaxed)) return;
        float fraction;
        double seconds;
        {
            std::lock_guard lock(g_mutex);
            seconds = std::chrono::duration<double>(Clock::now() - g_start).count();
            const auto it = g_totals.find(g_key);
            fraction = (g_key.empty() || it == g_totals.end()) ? -1.f : Ratio(g_opened, it->second);
            if (fraction >= 0.f) g_shown = std::max(g_shown, fraction);
        }
        ImDrawList* dl = ImGui::GetForegroundDrawList();
        const ImVec2 display = ImGui::GetIO().DisplaySize;
        const float w = display.x * 0.4f, h = 8.f;
        const ImVec2 a{(display.x - w) * 0.5f, display.y * 0.93f}, b{a.x + w, a.y + h};
        dl->AddRectFilled({a.x - 2.f, a.y - 2.f}, {b.x + 2.f, b.y + 2.f}, IM_COL32(0, 0, 0, 170), 3.f);
        dl->AddRectFilled(a, b, IM_COL32(60, 60, 66, 220), 2.f);
        char label[64];
        if (fraction >= 0.f) {
            dl->AddRectFilled(a, {a.x + w * g_shown, b.y}, IM_COL32(235, 235, 240, 255), 2.f);
            std::snprintf(label, sizeof label, "Loading %d%%", static_cast<int>(g_shown * 100.f));
        } else {
            // No total yet (the first load of this map): a segment sweeps back and forth
            const float t = static_cast<float>(std::fmod(seconds * 0.8, 2.0));
            const float pos = t < 1.f ? t : 2.f - t, seg = w * 0.25f;
            dl->AddRectFilled({a.x + (w - seg) * pos, a.y}, {a.x + (w - seg) * pos + seg, b.y}, IM_COL32(235, 235, 240, 255), 2.f);
            std::snprintf(label, sizeof label, "Loading... %.0f s", seconds);
        }
        const ImVec2 size = ImGui::CalcTextSize(label);
        dl->AddText({(display.x - size.x) * 0.5f, a.y - size.y - 6.f}, IM_COL32(235, 235, 240, 255), label);
    }
} // namespace mirage::load_progress
