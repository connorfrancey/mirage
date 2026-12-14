#include "runtime/content/load_progress.h"

#include "paths.h"
#include "runtime/content/file_redirect.h"
#include "util/glz_compat.h"

#include "sdk/SDK.hpp"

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
#include <thread>

namespace mirage::load_progress
{
    namespace
    {
        using Clock = std::chrono::steady_clock;

        std::mutex g_mutex;
        bool g_loaded = false;                          // The remembered totals are read
        std::map<std::string, Curve> g_curves;          // map package (lower case) -> its last load
        bool g_dirty = false;

        std::atomic<bool> g_loading{false};
        unsigned long long g_units = 0;                 // Objects the engine created so far in this load
        std::string g_key;                              // The map package of this load ("" until it is opened)
        Clock::time_point g_start;
        float g_shown = 0.f;                            // The bar never goes backwards
        double g_eta = -1.0;                            // Smoothed seconds left, -1 unknown
        std::vector<std::pair<unsigned long long, double>> g_samples; // This load so far (objects, seconds)
        long long g_minCount = -1;                      // Fewest objects seen in this load (the old level goes first)
        std::thread g_sampler;

        std::filesystem::path TotalsFile() { return paths::Dir() / "cache" / "level-load-curves.json"; }

        void LoadCurves()
        {
            if (g_loaded) return;
            g_loaded = true;
            std::ifstream in(TotalsFile(), std::ios::binary);
            if (!in) return;
            std::ostringstream ss;
            ss << in.rdbuf();
            const jc::json j = jc::parse(ss.str());
            if (!j.is_object()) return;
            for (const auto& [k, v] : j.get_object()) {
                Curve c;
                c.seconds = jc::as<double>(jc::member(v, "seconds"));
                c.units = static_cast<unsigned long long>(jc::as<double>(jc::member(v, "units")));
                const auto& pts = jc::member(v, "curve");
                if (pts.is_array())
                    for (const auto& p : pts.get_array())
                        if (p.is_array() && p.get_array().size() == 2)
                            c.points.emplace_back(static_cast<unsigned long long>(jc::as<double>(p.get_array()[0])),
                                                  jc::as<double>(p.get_array()[1]));
                if (c.Valid()) g_curves[k] = std::move(c);
            }
        }

        void SaveTotals()
        {
            if (!g_dirty) return;
            g_dirty = false;
            jc::json j = jc::new_object();
            for (const auto& [k, c] : g_curves) {
                jc::json e = jc::new_object();
                e.get_object()["seconds"] = c.seconds;
                e.get_object()["units"] = static_cast<double>(c.units);
                jc::json pts = jc::new_array();
                for (const auto& [b, t] : c.points) {
                    jc::json pt = jc::new_array();
                    jc::push(pt, static_cast<double>(b));
                    jc::push(pt, t);
                    jc::push(pts, std::move(pt));
                }
                e.get_object()["curve"] = std::move(pts);
                j.get_object()[k] = std::move(e);
            }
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

        // The first package the engine opens under CookedPC\Maps while loading names the level
        void OnOpen(const wchar_t* name)
        {
            if (!g_loading.load(std::memory_order_relaxed) || !name) return;
            const std::wstring lower = Lower(name);
            if (!EndsWith(lower, L".upk") && !EndsWith(lower, L".udk")) return;
            if (lower.find(L"\\maps\\") == std::wstring::npos) return;
            std::lock_guard lock(g_mutex);
            if (!g_key.empty()) return;
            const std::size_t slash = lower.find_last_of(L"\\/");
            const std::wstring stem = lower.substr(slash + 1, lower.size() - slash - 1 - 4);
            g_key.assign(stem.begin(), stem.end());
        }

        // Every 50 ms of a load: how many objects the engine has. The old level's objects go before the new one's arrive,
        // so the count is taken from the lowest it reached.
        void SamplerMain()
        {
            while (g_loading.load()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                const long long count = static_cast<long long>(Classes::UObject::GetGlobalObjects().Num());
                std::lock_guard lock(g_mutex);
                if (!g_loading.load()) return;
                if (g_minCount < 0 || count < g_minCount) g_minCount = count;
                g_units = static_cast<unsigned long long>(count - g_minCount);
                g_samples.emplace_back(g_units, std::chrono::duration<double>(Clock::now() - g_start).count());
            }
        }
    } // namespace

    void Init()
    {
        { std::lock_guard lock(g_mutex); LoadCurves(); }
        files::SetOpenObserver(&OnOpen);
    }

    void Shutdown()
    {
        files::SetOpenObserver(nullptr);
        g_loading = false;
        if (g_sampler.joinable()) g_sampler.join();
    }

    void OnLevelLoad(bool finished, const std::string& /*map*/)
    {
        if (!finished) {
            // A sampler from an earlier load ends first (joined without the lock: it takes it)
            g_loading = false;
            if (g_sampler.joinable()) g_sampler.join();
        }
        std::lock_guard lock(g_mutex);
        if (!finished) {
            g_samples.clear();
            g_units = 0;
            g_minCount = -1;
            g_key.clear();
            g_shown = 0.f;
            g_eta = -1.0;
            g_start = Clock::now();
            g_loading = true;
            g_sampler = std::thread(SamplerMain);
            return;
        }
        if (g_loading.exchange(false) && !g_key.empty() && g_units > 0) {
            Curve c;
            c.seconds = std::chrono::duration<double>(Clock::now() - g_start).count();
            c.units = g_units;
            c.points = g_samples;
            c.points.emplace(c.points.begin(), 0ull, 0.0);
            if (c.points.back().first < c.units) c.points.emplace_back(c.units, c.seconds);
            if (c.points.size() > 400) { // Keep the shape: every n-th point, and the last
                std::vector<std::pair<unsigned long long, double>> thin;
                const std::size_t step = c.points.size() / 400 + 1;
                for (std::size_t i = 0; i < c.points.size(); i += step) thin.push_back(c.points[i]);
                if (thin.back() != c.points.back()) thin.push_back(c.points.back());
                c.points = std::move(thin);
            }
            if (c.Valid()) {
                spdlog::debug("Load progress: {} loaded in {:.1f} s, {} objects created", g_key, c.seconds, c.units);
                g_curves[g_key] = std::move(c); // The latest load: a level's size changes when mods change its packages
                g_dirty = true;
                SaveTotals();
            }
        }
    }

    void Draw()
    {
        if (!g_loading.load(std::memory_order_relaxed)) return;
        Estimate est;
        double seconds;
        float shown;
        double eta;
        {
            std::lock_guard lock(g_mutex);
            seconds = std::chrono::duration<double>(Clock::now() - g_start).count();
            const auto it = g_curves.find(g_key);
            if (!g_key.empty() && it != g_curves.end()) est = EstimateLoad(it->second, g_units, seconds);
            if (est.known) {
                g_shown = std::max(g_shown, est.progress); // Never backwards
                if (est.eta >= 0) g_eta = g_eta < 0 ? est.eta : g_eta + (est.eta - g_eta) * 0.1; // Smoothed
                // The time left only counts down between estimates
                else if (g_eta >= 0) g_eta = std::max(0.0, g_eta - ImGui::GetIO().DeltaTime);
            }
            shown = g_shown;
            eta = g_eta;
        }
        ImDrawList* dl = ImGui::GetForegroundDrawList();
        const ImVec2 display = ImGui::GetIO().DisplaySize;
        const float w = display.x * 0.4f, h = 8.f;
        const ImVec2 a{(display.x - w) * 0.5f, display.y * 0.93f}, b{a.x + w, a.y + h};
        dl->AddRectFilled({a.x - 2.f, a.y - 2.f}, {b.x + 2.f, b.y + 2.f}, IM_COL32(0, 0, 0, 170), 3.f);
        dl->AddRectFilled(a, b, IM_COL32(60, 60, 66, 220), 2.f);
        char label[96];
        if (est.known) {
            dl->AddRectFilled(a, {a.x + w * shown, b.y}, IM_COL32(235, 235, 240, 255), 2.f);
            if (eta >= 0) std::snprintf(label, sizeof label, "Loading %d%%  -  about %.0f s left", static_cast<int>(shown * 100.f), std::ceil(eta));
            else std::snprintf(label, sizeof label, "Loading %d%%", static_cast<int>(shown * 100.f));
        } else {
            // The first load of this map: nothing to compare with yet, so a segment sweeps back and forth
            const float t = static_cast<float>(std::fmod(seconds * 0.8, 2.0));
            const float pos = t < 1.f ? t : 2.f - t, seg = w * 0.25f;
            dl->AddRectFilled({a.x + (w - seg) * pos, a.y}, {a.x + (w - seg) * pos + seg, b.y}, IM_COL32(235, 235, 240, 255), 2.f);
            std::snprintf(label, sizeof label, "Loading... %.0f s  (the time left shows from the next load)", seconds);
        }
        const ImVec2 size = ImGui::CalcTextSize(label);
        dl->AddText({(display.x - size.x) * 0.5f, a.y - size.y - 6.f}, IM_COL32(235, 235, 240, 255), label);
    }
} // namespace mirage::load_progress
