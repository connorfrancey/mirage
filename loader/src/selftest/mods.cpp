#include "selftest/harness.h"

#if MIRAGE_GAME
#include "core/clock.h"
#include "core/setting.h"
#include "game/object_cache.h"
#include "game/object_query.h"
#include "game/uobject.h"
#include "gui.h"
#include "hooks.h"
#include "log.h"
#include "paths.h"
#include "render/postfx.h"
#include "runtime/engine/call.h"
#include "runtime/engine/fhooks.h"
#include "runtime/engine/reflect.h"
#include "runtime/engine/resolve.h"
#include "runtime/memory.h"
#include "runtime/mods/mod_dotnet.h"
#include "runtime/mods/mod_game.h"
#include "runtime/mods/mod_identity.h"
#include "runtime/mods/mod_internal.h"
#include "runtime/mods/mod_profile.h"
#include "runtime/mods/mods.h"
#include "runtime/options_menu.h"
#include "util/glz_compat.h"

#include <Windows.h>
#include <imgui.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

namespace selftest::detail
{
    using jc::json;
    // Mirage step 4: the example mods (examples/mods: hello built by its own CMake project with clang-cl, hello-lua), put in
    // selftest-mods by `mirage game-test`, are loaded; their modules are in the menu, run, draw, save and load their
    // settings like built-in ones, and keep their own config.
    void TestMirageMods()
    {
        Step &s = Begin("Mirage mods");
        Probe p(s);
        const auto mods = mirage::mods::List();
        for (const char *id: {"hello", "hello-lua"})
        {
            const auto it = std::find_if(mods.begin(), mods.end(), [&](const auto &m) { return m.id == id; });
            if (it == mods.end())
            {
                p.Problem(std::string(id) + " was not found (is selftest-mods there? mirage game-test puts it)");
                continue;
            }
            if (!it->loaded) p.Problem(std::string(id) + " was not loaded: " + it->problem);
            else s.notes.push_back(
                it->id + " " + it->version + " (" + it->kind + "): " + std::to_string(it->modules.size()) +
                " module(s)");
            for (const auto &w: it->warnings) p.Problem(std::string(id) + ": " + w);
        }

        // hello.dll's MEMID identity, read from the file before it loaded (runtime/mods/mod_identity.h; the example's
        // CMake embeds it when MEMID's source is next to Mirage's)
        if (const auto id = mirage::mods::identity::Find("hello"))
        {
            const bool identified = id->status == mirage::mods::identity::Status::identified;
            s.notes.push_back(identified
                                  ? fmt::format("hello's MEMID identity: {} {} ({}, {})", id->name, id->version,
                                                id->reverse_domain, id->uuid)
                                  : "hello has no usable MEMID identity: " + id->message);
            if (identified && (id->reverse_domain != "com.mirage.examples.hello" ||
                               id->uuid != "3d2c1b0a-5e4f-4a6b-8c7d-9e0f1a2b3c4d"))
                p.Problem("hello's MEMID identity isn't the one its CMake embedded");
            if (identified && mirage::mods::identity::FindByUuid(id->uuid)->mod != "hello")
                p.Problem("hello's MEMID identity isn't registered under its UUID");
        }
        else
            p.Problem("hello.dll's MEMID identity wasn't read before it loaded");

        for (const char *name: {"Hello (native)", "Hello (Lua)"})
        {
            Module *m = modules::Find(name);
            if (!m)
            {
                p.Problem(std::string(name) + " is not in the menu");
                continue;
            }
            if (m->Tab() != "Mods") p.Problem(std::string(name) + " is in the " + m->Tab() + " column, not Mods");
            auto *greeting = dynamic_cast<ctl::Value<std::string> *>(m->FindSetting("Greeting"));
            auto *height = dynamic_cast<ctl::Value<float> *>(m->FindSetting("Height"));
            auto *ticks = dynamic_cast<ctl::Value<int> *>(m->FindSetting("Ticks"));
            auto *status = dynamic_cast<ctl::Value<std::string> *>(m->FindSetting("Status"));
            if (!greeting || !height || !ticks || !status)
            {
                p.Problem(std::string(name) + ": its settings are missing or of the wrong type");
                continue;
            }
            // Greeting, Height and Color come from mod.toml ([settings.*]): first in the panel, in the file's order
            auto *color = dynamic_cast<ctl::Combo *>(m->FindSetting("Color"));
            if (!color) p.Problem(std::string(name) + ": the choice setting Color from mod.toml is missing");
            else if (m->Settings().size() < 3 || m->Settings()[0]->Name() != "Greeting" || m->Settings()[2]->Name()
                     != "Color")
                p.Problem(std::string(name) + ": the mod.toml settings aren't first, in the file's order");

            // Settings save and load like the menu's own (the config writes each with Save, reads it with Load)
            {
                json saved;
                const std::string before = greeting->Get();
                greeting->Set("saved greeting");
                greeting->Save(saved["Greeting"]);
                height->Set(0.5f);
                height->Save(saved["Height"]);
                greeting->Set("changed");
                height->Set(0.1f);
                greeting->Load(saved["Greeting"]);
                height->Load(saved["Height"]);
                if (greeting->Get() != "saved greeting" || std::fabs(height->Get() - 0.5f) > 1e-6f)
                    p.Problem(std::string(name) + ": settings didn't load back what was saved");
                height->Set(2.0f);
                if (height->Get() > 0.95f) p.Problem(std::string(name) + ": Height isn't clamped to its range");
                greeting->Set(before);
                height->Set(0.3f);
            }

            // On: on_enable, on_tick (Ticks counts) and on_render (it draws); off: on_disable
            const int ticksBefore = ticks->Get();
            OnRenderThread([] { gui::visible = false; });
            WaitTicks(3);
            const unsigned drawnBefore = hooks::MenuVertices();
            OnRenderThread([m] { m->SetEnabled(true); });
            WaitTicks(10);
            const unsigned drawnOn = hooks::MenuVertices();
            if (!m->Enabled()) p.Problem(std::string(name) + " didn't switch on");
            if (status->Get().rfind("on (", 0) != 0) p.Problem(
                std::string(name) + ": on_enable didn't run (Status '" + status->Get() + "')");
            if (ticks->Get() <= ticksBefore) p.Problem(std::string(name) + ": on_tick didn't run");
            if (drawnOn <= drawnBefore) p.Problem(std::string(name) + ": on_render drew nothing");
            OnRenderThread([m] { m->SetEnabled(false); });
            OnRenderThread([] { gui::visible = true; });
            WaitTicks(3);
            if (status->Get() != "off") p.Problem(std::string(name) + ": on_disable didn't run");
            s.notes.push_back(
                std::string(name) + ": " + std::to_string(ticks->Get() - ticksBefore) + " ticks, drew " +
                std::to_string(drawnOn - drawnBefore) + " vertices, " + status->Get());
        }

        // Each mod's own config (config.toml in its folder, written by mirage.config.set / mirage::SetConfig)
        for (const char *id: {"hello", "hello-lua"})
        {
            const auto file = paths::Dir() / "selftest-mods" / id / "config.toml";
            std::ifstream in(file);
            std::stringstream text;
            text << in.rdbuf();
            if (text.str().find("times_enabled") == std::string::npos)
                p.Problem(std::string(id) + ": config.toml has no times_enabled");
        }
        p.Check(1, true);
        End(s);
    }

    // Mirage step 5, with the self-test's own mods (tests/mods, put in selftest-mods by `mirage game-test`): load order and
    // what is left out, the world phase, a crashing mod caught and named while the rest go on (and left out next time),
    // hot reload ten times in a row (Lua and native, settings and state kept, no memory left behind), and the file watcher.
    void TestMirageLifecycle()
    {
        Step &s = Begin("Mirage lifecycle");
        Probe p(s);
        namespace mm = mirage::mods;
        const auto find = [](const std::string &id)
        {
            const auto all = mm::List();
            const auto it = std::find_if(all.begin(), all.end(), [&](const mm::Info &i) { return i.id == id; });
            return it == all.end() ? std::optional<mm::Info>{} : std::optional<mm::Info>{*it};
        };
        const auto has = [](const std::string &text, const char *part)
        {
            return text.find(part) != std::string::npos;
        };

        // ---- Order: order-c (early), then order-b (wants order-c), then order-a (needs order-b)
        {
            const auto a = find("order-a"), b = find("order-b"), c = find("order-c");
            if (!a || !b || !c || !a->loaded || !b->loaded || !c->loaded)
            {
                p.Problem("order-a, order-b and order-c should all be loaded");
            } else
            {
                if (!(c->loadIndex < b->loadIndex && b->loadIndex < a->loadIndex))
                    p.Problem(
                        "load order " + std::to_string(c->loadIndex) + "/" + std::to_string(b->loadIndex) + "/" +
                        std::to_string(a->loadIndex) + ": expected order-c, then order-b, then order-a");
                s.notes.push_back("order: order-c #" + std::to_string(c->loadIndex) + " (early), order-b #" +
                                  std::to_string(b->loadIndex) + ", order-a #" + std::to_string(a->loadIndex));
            }
            for (const auto &[id, why]: {
                     std::pair{"order-missing", "isn't installed"}, {"cycle-1", "cycle"}, {"cycle-2", "cycle"}
                 })
            {
                const auto m = find(id);
                if (!m) p.Problem(std::string(id) + " was not found");
                else if (m->loaded || !has(m->problem, why))
                    p.Problem(
                        std::string(id) + " should be left out (" + why + "), it is: " + (
                            m->loaded ? "loaded" : m->problem));
            }
        }

        // ---- World phase: loaded once the level was in, its module joined the menu on the render thread
        {
            const auto w = find("world-lua");
            if (!w || !w->loaded) p.Problem(
                "world-lua (world phase) didn't load: " + (w ? w->problem : std::string("not found")));
            else if (!WaitFor(5.0, [] { return modules::Find("Test world-lua") != nullptr; }))
                p.Problem("world-lua's module never joined the menu");
            else s.notes.push_back("world phase: world-lua loaded #" + std::to_string(w->loadIndex));
        }

        // ---- A crash: caught, named, the mod stopped, the others go on, and it won't load next time
        {
            Module *crasher = modules::Find("Crasher");
            Module *hello = modules::Find("Hello (Lua)");
            if (!crasher || !hello)
            {
                p.Problem("the Crasher or Hello (Lua) module is missing");
            } else
            {
                p.Expect("[mod crasher] CRASHED");
                OnRenderThread([crasher] { crasher->SetEnabled(true); });
                WaitTicks(3);
                const auto c = find("crasher");
                if (!c || c->loaded || !has(c->problem, "crashed") || !has(c->problem, "crasher.dll+0x"))
                    p.Problem("the crash wasn't caught and named: " + (c
                                                                           ? c->problem
                                                                           : std::string("crasher not found")));
                else s.notes.push_back("crasher: " + c->problem);
                if (crasher->Enabled()) p.Problem("Crasher is still on after crashing");
                if (!crasher->Hidden()) p.Problem("Crasher is still listed after crashing");
                const auto crashed = mm::CrashedMods(paths::Dir() / "selftest-mods");
                const auto it = crashed.find("crasher");
                if (it == crashed.end()) p.Problem("crashes.toml doesn't name crasher");
                else
                {
                    // The next start: the same mods, resolved with that list, leave crasher out
                    std::vector<mm::Manifest> manifests;
                    for (const auto &e: std::filesystem::directory_iterator(paths::Dir() / "selftest-mods"))
                        if (auto parsed = mm::Load(e.path()); parsed.manifest) manifests.
                                push_back(*parsed.manifest);
                    const auto next = mm::Resolve(manifests, *mirage::semver::Version::Parse(mm::kRuntimeVersion),
                                                  crashed);
                    if (!next.excluded.count("crasher") || !has(next.excluded.at("crasher"),
                                                                "crashed the last time"))
                        p.Problem("crasher would load again next time");
                }
                // The rest go on
                auto *ticks = dynamic_cast<ctl::Value<int> *>(hello->FindSetting("Ticks"));
                const int before = ticks ? ticks->Get() : 0;
                OnRenderThread([hello] { hello->SetEnabled(true); });
                WaitTicks(10);
                if (!ticks || ticks->Get() <= before) p.
                        Problem("Hello (Lua) stopped running after crasher crashed");
                OnRenderThread([hello] { hello->SetEnabled(false); });
            }
        }

        // ---- Hot reload, Lua, ten times: new code each time, the setting and the on state kept, no memory left behind
        {
            Module *m = modules::Find("Reload (Lua)");
            const auto file = paths::Dir() / "selftest-mods" / "reload-lua" / "main.lua";
            std::string code;
            {
                std::ifstream in(file, std::ios::binary);
                std::stringstream t;
                t << in.rdbuf();
                code = t.str();
            }
            const auto write = [&](int version)
            {
                std::string c = code;
                const auto at = c.find("local VERSION = 0");
                if (at != std::string::npos) c.replace(at, 17, "local VERSION = " + std::to_string(version));
                std::ofstream(file, std::ios::binary | std::ios::trunc) << c;
            };
            auto *kept = m ? dynamic_cast<ctl::Value<std::string> *>(m->FindSetting("Kept")) : nullptr;
            if (!m || !kept || code.find("local VERSION = 0") == std::string::npos)
            {
                p.Problem("Reload (Lua) or its Kept setting is missing");
            } else
            {
                kept->Set("kept across reloads");
                OnRenderThread([m] { m->SetEnabled(true); });
                WaitTicks(3);
                std::int64_t memoryAfterFirst = 0;
                std::int64_t leftBehind = 0;
                // By reloads 2..10 themselves (memory::Tally: their own thread, their own work)
                for (int i = 1; i <= 10; ++i)
                {
                    write(i);
                    std::string result = "timed out";
                    OnGameThread([&]
                    {
                        mirage::memory::Tally tally;
                        result = mm::Reload("reload-lua");
                        if (i > 1) leftBehind += tally.Bytes();
                    }, 10.0);
                    if (i == 1) memoryAfterFirst = mirage::memory::LiveBytes();
                    auto *status = dynamic_cast<ctl::Value<std::string> *>(m->FindSetting("Status"));
                    if (!result.empty())
                    {
                        p.Problem("reload " + std::to_string(i) + ": " + result);
                        break;
                    }
                    if (modules::Find("Reload (Lua)") != m)
                    {
                        p.Problem("reload " + std::to_string(i) + ": a different module");
                        break;
                    }
                    if (!status || status->Get() != "v" + std::to_string(i))
                    {
                        p.Problem(
                            "reload " + std::to_string(i) + ": the new code didn't run (Status '" + (
                                status ? status->Get() : "") + "')");
                        break;
                    }
                    if (!m->Enabled())
                    {
                        p.Problem("reload " + std::to_string(i) + ": the module isn't on any more");
                        break;
                    }
                    if (kept->Get() != "kept across reloads")
                    {
                        p.Problem("reload " + std::to_string(i) + ": the setting was reset");
                        break;
                    }
                }
                // The menu's memory as a whole also moves with what else runs meanwhile (scans, caches, the log): only noted
                const std::int64_t grown = mirage::memory::LiveBytes() - memoryAfterFirst;
                if (leftBehind > 64 * 1024) p.Problem(
                    "9 more Lua reloads left " + std::to_string(leftBehind / 1024) + " KB behind");
                s.notes.push_back(
                    "Lua: 10 reloads; reloads 2-10 left " + std::to_string(leftBehind / 1024) + " KB behind (the "
                    "whole menu's memory: " + std::to_string(grown / 1024) + " KB)");

                // The watcher: a changed file reloads it by itself
                const int reloadsBefore = find("reload-lua")->reloads;
                write(42);
                if (!WaitFor(5.0, [&] { return find("reload-lua")->reloads > reloadsBefore; }))
                    p.Problem("changing main.lua didn't reload the mod by itself");
                else
                {
                    auto *status = dynamic_cast<ctl::Value<std::string> *>(m->FindSetting("Status"));
                    if (!status || status->Get() != "v42") p.
                            Problem("the watcher's reload didn't run the new code");
                    else s.notes.push_back("watcher: main.lua changed, reloaded by itself");
                }
                write(0);
                OnRenderThread([m] { m->SetEnabled(false); });
            }
        }

        // ---- Hot reload, native (from a copy of its DLL), ten times with the module on
        {
            Module *m = modules::Find("Hello (native)");
            auto *ticks = m ? dynamic_cast<ctl::Value<int> *>(m->FindSetting("Ticks")) : nullptr;
            if (!m || !ticks)
            {
                p.Problem("Hello (native) is missing");
            } else
            {
                OnRenderThread([m] { m->SetEnabled(true); });
                WaitTicks(3);
                for (int i = 1; i <= 10; ++i)
                {
                    std::string result = "timed out";
                    OnGameThread([&] { result = mm::Reload("hello"); }, 10.0);
                    const int before = ticks->Get();
                    WaitTicks(3);
                    if (!result.empty())
                    {
                        p.Problem("native reload " + std::to_string(i) + ": " + result);
                        break;
                    }
                    if (!m->Enabled())
                    {
                        p.Problem("native reload " + std::to_string(i) + ": the module isn't on");
                        break;
                    }
                    if (ticks->Get() <= before)
                    {
                        p.Problem("native reload " + std::to_string(i) + ": its on_tick doesn't run");
                        break;
                    }
                }
                std::size_t copies = 0;
                std::error_code ec;
                for (const auto &e: std::filesystem::directory_iterator(
                         paths::Dir() / "selftest-mods" / "hello" / ".mirage", ec))
                    copies += e.path().extension() == ".dll";
                if (copies != 1) p.Problem(
                    std::to_string(copies) + " copies of hello.dll in .mirage (one is loaded)");
                OnRenderThread([m] { m->SetEnabled(false); });
                s.notes.push_back("native: 10 reloads of hello, ticks " + std::to_string(ticks->Get()));
            }
        }
        p.Check(1, true);
        End(s);
    }

    void TestMirageModHooks()
    {
        Step &s = Begin("Mirage hooks from mods");
        Probe p(s);
        namespace mm = mirage::mods;
        Module *native = modules::Find("Hook (native)");
        Module *lua = modules::Find("Hook (Lua)");
        if (!native || !lua)
        {
            p.Problem("the Hook (native) or Hook (Lua) module is missing (tests/mods)");
            p.Check(1, true);
            End(s);
            return;
        }
        const auto value = [](Module *m, const char *name)
        {
            auto *v = dynamic_cast<ctl::Value<float> *>(m->FindSetting(name));
            return v ? v->Get() : -999.f;
        };
        // One call of CheckMaxEffectDistance from 0, `count` times: the time per call (us)
        const auto calls = [&](int count)
        {
            double us = -1.0;
            OnGameThread([&]
            {
                auto *pc = game::Controller();
                auto *pawn = game::Pawn();
                if (!pc || !pawn) return;
                mirage::call::Params params(pawn, "CheckMaxEffectDistance");
                const Classes::FVector at = pawn->Location;
                const clk::Ticks start = clk::Now();
                for (int i = 0; i < count; ++i)
                {
                    params.Set("P", static_cast<Classes::UObject *>(pc));
                    params.SetRaw("SpawnLocation", &at, sizeof at);
                    params.Set("CullDistance", 0.f);
                    mirage::call::Call(pawn, params);
                }
                us = clk::Micros(clk::Now() - start) / count;
            }, 30.0);
            return us;
        };
        const auto set = [](Module *m, bool on) { OnRenderThread([m, on] { m->SetEnabled(on); }); };
        constexpr int kCalls = 2000;

        set(native, false);
        set(lua, false);
        const auto baseline = mirage::hooks::GetStats(); // Other mods' own hooks (first-party mods keep some)
        const double bare = calls(kCalls);
        set(native, true);
        const double withNative = calls(kCalls);
        if (value(native, "Saw") != 1.f) p.Problem(
            "hook-native alone saw " + std::to_string(value(native, "Saw")) + ", not 1");
        set(native, false);
        set(lua, true);
        const double withLua = calls(kCalls);
        if (value(lua, "Saw") != 2.f) p.Problem(
            "hook-lua alone saw " + std::to_string(value(lua, "Saw")) + ", not 2");

        // Both: priority 20 (native) first
        set(native, true);
        calls(1);
        if (value(native, "Saw") != 1.f || value(lua, "Saw") != 12.f)
            p.Problem(
                "both on: native saw " + std::to_string(value(native, "Saw")) + ", Lua " + std::to_string(
                    value(lua, "Saw")) +
                " (expected 1 then 12: priority order)");

        // Reloaded with their hooks on: the same order, no hook doubled or lost
        for (int i = 1; i <= 3; ++i)
        {
            for (const char *id: {"hook-native", "hook-lua"})
            {
                std::string result = "timed out";
                OnGameThread([&] { result = mm::Reload(id); }, 10.0);
                if (!result.empty()) p.Problem(std::string("reload of ") + id + ": " + result);
            }
            calls(1);
            const auto st = mirage::hooks::GetStats();
            if (st.hooks - baseline.hooks != 2)
                p.Problem(
                    "reload " + std::to_string(i) + ": " + std::to_string(st.hooks - baseline.hooks) +
                    " hooks, not 2");
            if (value(native, "Saw") != 1.f || value(lua, "Saw") != 12.f)
                p.Problem(
                    "reload " + std::to_string(i) + ": the order changed (native " + std::to_string(
                        value(native, "Saw")) +
                    ", Lua " + std::to_string(value(lua, "Saw")) + ")");
        }

        // Objects by name, events
        WaitTicks(5);
        float pawnZ = 0.f;
        OnGameThread([&] { if (auto *pawn = game::Pawn()) pawnZ = pawn->Location.Z; });
        if (std::fabs(value(native, "Pawn Z") - pawnZ) > 50.f || std::fabs(value(lua, "Pawn Z") - pawnZ) > 50.f)
            p.Problem(
                "the pawn's Location.Z read by name: native " + std::to_string(value(native, "Pawn Z")) + ", Lua " +
                std::to_string(value(lua, "Pawn Z")) + ", the pawn " + std::to_string(pawnZ));
        auto *ticks = dynamic_cast<ctl::Value<int> *>(lua->FindSetting("Ticks"));
        auto *lastMap = dynamic_cast<ctl::Value<std::string> *>(lua->FindSetting("Last map"));
        if (!ticks || ticks->Get() == 0) p.Problem("hook-lua got no tick events");
        if (!lastMap || lastMap->Get().empty()) p.Problem("hook-lua got no level load event (with the map)");

        // Off: nothing left hooked
        set(native, false);
        set(lua, false);
        if (const auto left = mirage::hooks::GetStats().hooks - baseline.hooks; left != 0)
            p.Problem(std::to_string(left) + " hooks left with both modules off");

        // Costs. The calls go through ProcessEvent and run the function, so the hooks' share is the difference.
        const double lookupNs = mirage::hooks::UnhookedLookupNanoseconds();
        const double nativeUs = withNative - bare, luaUs = withLua - bare;
        char line[256];
        std::snprintf(line, sizeof line,
                      "a call: %.2f us; a native hook adds %.2f us, a Lua hook %.2f us; an unhooked script "
                      "call pays %.1f ns for the detour's lookup", bare, nativeUs, luaUs, lookupNs);
        s.notes.push_back(line);
        // The budgets are release numbers (measured there: 0.44 us native, 1.25 us Lua). A debug build runs everything
        // 7-20 times slower (the bare call too), so it gets ten times the budget: still far below what a real regression costs.
#ifdef NDEBUG
        constexpr double kScale = 1.0;
#else
        constexpr double kScale = 10.0;
#endif
        const auto budget = [&](double limit) { return std::to_string(static_cast<int>(limit * kScale)); };
        if (lookupNs > 100.0 * kScale) p.Problem(
            "the detour's lookup costs " + std::to_string(lookupNs) + " ns (budget " + budget(100) + ")");
        if (nativeUs > 5.0 * kScale) p.Problem(
            "a native hook adds " + std::to_string(nativeUs) + " us a call (budget " + budget(5) + ")");
        if (luaUs > 50.0 * kScale) p.Problem(
            "a Lua hook adds " + std::to_string(luaUs) + " us a call (budget " + budget(50) + ")");
        s.notes.push_back(
            "map " + (lastMap ? lastMap->Get() : std::string()) + ", " + std::to_string(ticks ? ticks->Get() : 0) +
            " tick events");
        p.Check(1, true);
        End(s);
    }

    // C# mods (runtime/mods/mod_dotnet.h): the .NET runtime starts, examples/mods/hello-cs (built by game-test with the .NET
    // SDK) ticks and reads the player, an exception in a module switches it off, hot reload unloads the old assembly, and
    // C# scripts (examples/mods/hello-script, tests/mods/script-error) compile in the game or say why not.
    void TestCSharpMods()
    {
        Step &s = Begin("Mirage C# mods");
        Probe p(s);
        namespace mm = mirage::mods;
        bool found = false;
        for (const mm::Info &i: mm::List())
            if (i.id == "hello-cs")
            {
                found = true;
                if (!i.loaded) p.Problem("hello-cs didn't load: " + i.problem);
                if (i.kind.find("C#") == std::string::npos) p.Problem("hello-cs is listed as " + i.kind);
            }
        if (!found)
        {
            p.Problem("hello-cs isn't installed (game-test builds it with the .NET SDK)");
            End(s);
            return;
        }
        const auto st = mirage::dotnet::GetStatus();
        if (!st.started)
        {
            p.Problem("the C# runtime didn't start: " + st.problem);
            End(s);
            return;
        }
        char line[200];
        std::snprintf(line, sizeof line, ".NET %s started in %.0f ms, %.1f MB of address space", st.version.c_str(),
                      st.startMs,
                      (static_cast<double>(st.addressBefore) - static_cast<double>(st.addressAfter)) / 1048576.0);
        s.notes.push_back(line);

        Module *hello = nullptr;
        Module *thrower = nullptr;
        modules::ForEach([&](modules::Tab &, Module &m)
        {
            if (m.Name() == "Hello (C#)") hello = &m;
            if (m.Name() == "Throw (C#)") thrower = &m;
        });
        if (!hello || !thrower)
        {
            p.Problem("the C# modules aren't in the menu");
            End(s);
            return;
        }
        const auto intOf = [](Module *m, const char *name)
        {
            auto *v = dynamic_cast<ctl::SliderInt *>(m->FindSetting(name));
            return v ? v->Get() : -1;
        };
        const auto floatOf = [](Module *m, const char *name)
        {
            auto *v = dynamic_cast<ctl::Slider *>(m->FindSetting(name));
            return v ? v->Get() : -1e9f;
        };

        // 1. It ticks, gets events, reads the player
        if (!hello->Enabled()) OnRenderThread([&] { hello->SetEnabled(true); });
        const int ticksBefore = intOf(hello, "Ticks");
        WaitTicks(30);
        if (intOf(hello, "Ticks") <= ticksBefore) p.Problem("Hello (C#) doesn't tick");
        if (intOf(hello, "Tick events") <= 0) p.Problem("the C# tick event never arrived");
        float pawnZ = 0.f;
        OnGameThread([&] { if (auto *pawn = game::Pawn()) pawnZ = pawn->Location.Z; });
        if (std::fabs(floatOf(hello, "Pawn Z") - pawnZ) > 50.f)
            p.Problem(
                "C# read Location.Z " + std::to_string(floatOf(hello, "Pawn Z")) + ", the pawn is at " +
                std::to_string(pawnZ));
        for (const auto &e: sched::Snapshot())
            if (e.name == "Hello (C#)")
            {
                std::snprintf(line, sizeof line, "C# module tick %.1f us average (reads the pawn by path)",
                              e.avgUs);
                s.notes.push_back(line);
            }

        // 2. An exception in a module: logged, the module off, the game untouched
        p.Expect("thrown on purpose by the self-test");
        const auto logContains = [](const std::string &part)
        {
            std::vector<logging::Entry> entries;
            logging::CopySince(0, entries);
            return std::any_of(entries.begin(), entries.end(), [&](const logging::Entry &e)
            {
                return e.text.find(part) != std::string::npos;
            });
        };
        OnRenderThread([&] { thrower->SetEnabled(true); });
        if (!WaitFor(5.0, [&] { return !thrower->Enabled(); })) p.Problem("a C# module that throws stayed on");
        if (!WaitFor(2.0, [&] { return logContains("Throw (C#): OnTick threw InvalidOperationException"); }))
            p.Problem("the C# exception wasn't logged with its module");

        // 3. Hot reload: the old assembly context unloads (nothing kept it alive), the module comes back and ticks
        std::string reload = "timed out";
        OnGameThread([&] { reload = mm::Reload("hello-cs"); }, 15.0);
        if (!reload.empty()) p.Problem("hot reload of hello-cs: " + reload);
        Module *again = nullptr;
        modules::ForEach([&](modules::Tab &, Module &m) { if (m.Name() == "Hello (C#)") again = &m; });
        if (!again) p.Problem("Hello (C#) is gone after the reload");
        else
        {
            if (!again->Enabled()) OnRenderThread([&] { again->SetEnabled(true); });
            const int t0 = intOf(again, "Ticks");
            WaitTicks(20);
            if (intOf(again, "Ticks") <= t0) p.Problem("Hello (C#) doesn't tick after the reload");
        }
        // 4. Scripts: examples/mods/hello-script is compiled in the game and ticks; tests/mods/script-error doesn't compile,
        //    and why names the file and line; the editor's check sees unsaved text
        const mm::Info *script = nullptr;
        const mm::Info *broken = nullptr;
        const auto mods = mm::List();
        for (const mm::Info &i: mods)
        {
            if (i.id == "hello-script") script = &i;
            if (i.id == "script-error") broken = &i;
        }
        if (!script || !script->loaded) p.Problem(
            "the C# script mod hello-script didn't load: " + (script ? script->problem : "not installed"));
        else
        {
            Module *sm = nullptr;
            modules::ForEach([&](modules::Tab &, Module &m) { if (m.Name() == "Script (C#)") sm = &m; });
            if (!sm) p.Problem("the script's module isn't in the menu");
            else
            {
                if (!sm->Enabled()) OnRenderThread([&] { sm->SetEnabled(true); });
                const int t0 = intOf(sm, "Ticks");
                WaitTicks(20);
                if (intOf(sm, "Ticks") <= t0) p.Problem("the C# script's module doesn't tick");
            }
            // The script cache (managed Scripts.CompileCached): loaded again, the same sources are the kept assembly, not
            // compiled again
            std::vector<logging::Entry> none, since;
            const auto mark = logging::CopySince(0, none);
            std::string why;
            OnGameThread([&] { why = mm::Reload("hello-script"); });
            logging::CopySince(mark, since);
            std::string how;
            for (const auto &e: since)
                if (e.text.find("[mod hello-script] ") != std::string::npos &&
                    (e.text.find("script cache") != std::string::npos || e.text.find("compiled in") !=
                     std::string::npos))
                    how = e.text.substr(e.text.find("[mod hello-script] ") + 19);
            s.notes.push_back("hello-script reloaded: " + (why.empty() ? how : why));
            if (!why.empty()) p.Problem("hello-script didn't reload: " + why);
            else if (how.find("loaded from the script cache") == std::string::npos)
                p.Problem("hello-script reloaded with the same sources wasn't taken from the script cache: " + how);
            const auto clean = mirage::dotnet::CheckScripts(script->dir, {}, {});
            if (clean.errors != 0) p.Problem(
                "checking hello-script found " + std::to_string(clean.errors) + " error(s): " + clean.output);
            const auto dirty = mirage::dotnet::CheckScripts(script->dir, script->dir / "main.cs",
                                                            "public sealed class X : Mod { int y = ; }");
            if (dirty.errors <= 0 || dirty.output.find("main.cs(1,") == std::string::npos)
                p.Problem(
                    "checking unsaved text with an error: " + std::to_string(dirty.errors) + " error(s), " + dirty.
                    output);
            if (const auto ms = dirty.output.rfind('('); ms != std::string::npos) s.notes.push_back(
                "script check " + dirty.output.substr(ms));
        }
        if (!broken) p.Problem("tests/mods/script-error isn't installed");
        else if (broken->loaded) p.Problem("script-error loaded although it doesn't compile");
        else if (broken->problem.find("main.cs(5,") == std::string::npos || broken->problem.find("CS0029") ==
                 std::string::npos)
            p.Problem("script-error's problem doesn't name the file, line and error: " + broken->problem);
        for (const auto &w: script ? script->warnings : std::vector<std::string>{}) s.notes.push_back(
            "hello-script: " + w);

        const auto after = mirage::dotnet::GetStatus(true);
        if (after.stillLoaded != 0) p.Problem(
            std::to_string(after.stillLoaded) + " unloaded C# mod context(s) still alive (a reference kept it)");
        std::snprintf(line, sizeof line, "managed heap %.2f MB after a reload, %d old contexts alive",
                      after.managedBytes / 1048576.0,
                      after.stillLoaded);
        s.notes.push_back(line);
        End(s);
    }

    // Step 10: the touch sets of the mods that load, read before any of them ran (runtime/touch). tests/mods/overlap-a and
    // overlap-b overlap on purpose (a property, a texture, a Kismet op's property: conflicts; a key: a note) on things the
    // game doesn't have; nothing else is expected between the first-party mods (no false positives there).
    void TestConflicts()
    {
        Step &s = Begin("Mirage conflicts");
        Probe p(s);
        WaitTicks(2);
        const auto overlaps = mirage::mods::Overlaps();
        using K = mirage::touch::Kind;
        const auto between = [](const mirage::touch::Overlap &o, const char *a, const char *b)
        {
            return std::find(o.mods.begin(), o.mods.end(), a) != o.mods.end() && std::find(
                       o.mods.begin(), o.mods.end(), b) != o.mods.end();
        };
        bool property = false, texture = false, kismet = false, key = false;
        int conflicts = 0;
        for (const auto &o: overlaps)
        {
            conflicts += o.conflict ? 1 : 0;
            s.notes.push_back(std::string(o.conflict ? "conflict: " : "overlap: ") + o.text);
            if (between(o, "overlap-a", "overlap-b"))
            {
                property |= o.kind == K::Property && o.conflict && o.what ==
                        "MirageTest.Default__NoSuchObject.OverlapValue";
                texture |= o.kind == K::Texture && o.conflict;
                kismet |= o.kind == K::KismetSet && o.conflict;
                key |= o.kind == K::ActionKey && !o.conflict;
            }
            bool firstPartyOnly = !o.mods.empty();
            for (const auto &m: o.mods) firstPartyOnly &= m == "mirage-levels" || m == "mirage-collision" || m ==
                                        "mirage-grapple" || m == "mirage-ai";
            if (firstPartyOnly) p.Problem("an overlap between first-party mods only: " + o.text);
        }
        s.notes.push_back(fmt::format("{} overlaps, {} of them conflicts", overlaps.size(), conflicts));
        if (!property) p.Problem("overlap-a and overlap-b's shared property wasn't reported as a conflict");
        if (!texture) p.Problem("their shared texture wasn't reported as a conflict");
        if (!kismet) p.Problem("their shared Kismet op property wasn't reported as a conflict");
        if (!key) p.Problem("their shared action key wasn't reported");
        p.Check(1, true);
        End(s);
    }

    // Step 10: safe mode. A normal run: no safe mode, and the start marker (<mods>/starting.toml) is gone once the level is
    // in. `mirage game-test --safe-mode` plants the marker with a reason before the start: no mod loads, each says why,
    // and the marker goes once the level is in (the next start is a normal one).
    void TestSafeMode()
    {
        Step &s = Begin("Mirage safe mode");
        Probe p(s);
        WaitTicks(2);
        const std::string why = mirage::mods::SafeModeReason();
        int loaded = 0, saying = 0, total = 0;
        for (const auto &m: mirage::mods::List())
        {
            ++total;
            loaded += m.loaded ? 1 : 0;
            saying += m.problem.rfind("safe mode", 0) == 0 ? 1 : 0;
        }
        const std::filesystem::path marker = paths::Dir() / "mods" / "starting.toml";
        std::error_code ec;
        const bool markerLeft = std::filesystem::exists(marker, ec);
        s.notes.push_back(fmt::format(
            "safe mode: {}; {} mods, {} loaded, {} saying safe mode; the start marker left: {}",
            why.empty() ? "no" : "yes (" + why + ")", total, loaded, saying, markerLeft));
        if (markerLeft) p.Problem(
            "the start marker is still there with the level in (the next start would be a safe one)");
        if (g_options.safeMode)
        {
            if (why.empty()) p.Problem("the planted start marker didn't give a safe start");
            if (loaded != 0) p.Problem(fmt::format("{} mods loaded in safe mode", loaded));
            if (saying != total) p.Problem(fmt::format("{} of {} mods say they weren't loaded for safe mode",
                                                       saying, total));
        } else if (!why.empty())
        {
            p.Problem("a normal run started in safe mode: " + why);
        }
        p.Check(1, true);
        End(s);
    }

    void TestDeclarationReload()
    {
        Step &s = Begin("Mirage declaration reload");
        Probe p(s);
        namespace mm = mirage::mods;
        const auto lookup = []
        {
            for (const auto &info: mm::List())
                if (info.id == "tech-demo") return info;
            return mm::Info{};
        };
        const auto say = [](const char *lua)
        {
            mm::EvalResult result;
            OnGameThread([&] { result = mm::Eval("tech-demo", lua); });
            return result.ok && result.value == "true";
        };
        const auto lab = lookup();
        if (!lab.loaded || lab.dir.parent_path().filename() != "selftest-mods")
        {
            p.Problem("the Field Lab self-test copy is unavailable");
        } else
        {
            const auto actions = lab.dir / "config/actions.toml";
            const auto settings = lab.dir / "config/settings.toml";
            const auto read = [](const auto &path)
            {
                std::ifstream in(path, std::ios::binary);
                return std::string(std::istreambuf_iterator<char>(in), {});
            };
            const auto write = [](const auto &path, const std::string &text)
            {
                std::ofstream out(path, std::ios::binary | std::ios::trunc);
                return bool(out << text);
            };
            const auto originalActions = read(actions), originalSettings = read(settings);
            std::string changedSettings = originalSettings;
            const auto volume = changedSettings.find("default = 0.2");
            if (volume == std::string::npos || originalActions.empty())
            {
                p.Problem("the declaration fixtures are missing");
            } else
            {
                if (!say("mirage_declaration_probe = true; mirage.setting('volume'):set(0.2); "
                    "mirage.setting('launch_speed'):set(420); return true"))
                    p.Problem("could not seed the Field Lab settings");
                if (!write(actions,
                           "clear = \"Shift+F7\"\n" + originalActions.substr(originalActions.find('\n') + 1)) ||
                    !WaitFor(5.0, [&]
                    {
                        const auto current = lookup();
                        return std::ranges::any_of(current.actions, [](const auto &a)
                        {
                            return a.name == "clear" && a.defaultKey == "Shift+F7";
                        });
                    }))
                    p.Problem("editing the action file did not publish the new binding");

                changedSettings.replace(volume, std::strlen("default = 0.2"), "default = 0.35");
                if (!write(settings, changedSettings) || !WaitFor(5.0, [&]
                {
                    return say(
                        "return mirage_declaration_probe and math.abs(mirage.setting('volume'):get() - 0.35) < 0.001 "
                        "and mirage.setting('launch_speed'):get() == 420");
                }))
                    p.Problem(
                        "editing the settings file did not apply the new default and preserve the user's value and Lua state");
                if (lookup().reloads != lab.reloads) p.Problem("declaration edits reloaded the Field Lab code");
                if (!write(actions, originalActions) || !write(settings, originalSettings))
                    p.Problem("could not restore the self-test fixture files");
            }
        }
        p.Check(1, true);
        End(s);
    }

    // Mirage step 6's milestone, with the self-test's own mods: hook-native (C++, priority 20) and hook-lua (priority 10)
    // hook the same function while their modules are on, and run in priority order (each turns CullDistance into
    // x * 10 + its number: 1 then 12); they read game objects by name and get events; reloading them keeps that up and
    // switching them off leaves no hook behind. Measured: what an unhooked script call pays for the detour (its lookup),
    // and what a native and a Lua hook add to a call.
    // The mods' own tests (test_register; mirage.test in Lua, mirage::Test in C++, Mod.Test in C#): each runs on the game
    // thread with the level loaded and its mod's modules on. `mirage mod test <folder>` runs only that mod's (option
    // modtests=<id>); a full run runs every installed mod's.
    void TestModTests()
    {
        Step &s = Begin("Mod tests");
        Probe p(s);
        namespace mm = mirage::mods;
        // The mods under test (`mirage mod test`) have their modules on: a test checks what the mod does. A full run
        // switches nothing (the self-test's own mods include ones that crash or change the game on purpose): their tests
        // run with the modules as the other steps left them.
        std::vector<Module *> switched;
        for (const auto &info: mm::List())
        {
            if (!info.loaded || g_options.modTests.empty()) continue;
            if (std::find(g_options.modTests.begin(), g_options.modTests.end(), info.id) == g_options.modTests.
                end())
                continue;
            for (const std::string &name: info.modules)
                if (Module *m = modules::Find(name); m && !m->Enabled())
                {
                    OnRenderThread([m] { m->SetEnabled(true); });
                    switched.push_back(m);
                }
        }
        WaitTicks(5);
        std::vector<mm::TestResult> results;
        OnGameThread([&] { results = mm::RunTests(g_options.modTests); }, 120.0);
        for (const auto &r: results)
        {
            s.notes.push_back(fmt::format("{} {}: {} ({:.1f} ms){}", r.ok ? "PASS" : "FAIL", r.mod, r.name, r.ms,
                                          r.ok ? std::string() : " - " + r.message));
            if (!r.ok) p.Problem(fmt::format("{}: {}: {}", r.mod, r.name, r.message));
        }
        if (results.empty())
        {
            std::string names;
            for (const auto &id: g_options.modTests) names += (names.empty() ? "" : ", ") + id;
            s.notes.push_back(names.empty()
                                  ? std::string("no mod has tests")
                                  : "no tests from " + names +
                                    " (does it call test_register / mirage.test / Mod.Test?)");
        }
        if (!g_options.modTests.empty() && results.empty()) p.Problem("the mod under test registered no tests");
        for (Module *m: switched) OnRenderThread([m] { m->SetEnabled(false); });
        p.Check(1, true);
        End(s);
    }

    // Step 27's profiler per mod (runtime/mods/mod_profile.h), with tests/mods/profile-lua: idle, the mod's tick event is listed
    // and cheap; asked to do busy work every tick, its tick event becomes its slowest callback and the mod goes over the
    // budget within two seconds; asked to stop, it is under again. Every loaded mod with code is listed (none with negative
    // times).
    void TestProfiler()
    {
        Step &s = Begin("Mirage profiler");
        Probe p(s);
        namespace pr = mirage::mods::profile;
        static MirageMod self; // The self-test's shares
        self.id = "selftest";
        const auto busy = [](int rounds)
        {
            mirage::mods::game_api::ShareSet(&self, "busy", std::to_string(rounds).c_str());
        };
        const auto mod = []
        {
            for (auto &m: pr::List())
                if (m.id == "profile-lua") return std::optional<pr::Mod>(m);
            return std::optional<pr::Mod>();
        };
        busy(0);
        if (!WaitFor(5.0, [&]
        {
            const auto m = mod();
            return m && !m->callbacks.empty();
        }))
        {
            p.Problem("profile-lua's tick event isn't in the profiler (is the mod loaded?)");
            End(s);
            return;
        }
        Wait(2.5); // Two full seconds idle
        const auto idle = *mod();
        s.notes.push_back(fmt::format("idle: {:.3f} ms per tick, {} ({} calls)", idle.msPerTick,
                                      idle.callbacks[0].what,
                                      idle.callbacks[0].calls));
        if (idle.callbacks[0].what != "tick event") p.Problem(
            "profile-lua's slowest callback is " + idle.callbacks[0].what + ", not its tick event");
        if (idle.overBudget) p.Problem("profile-lua is over the budget while idle");

        busy(400000);
        const bool over = WaitFor(5.0, [&]
        {
            const auto m = mod();
            return m && m->overBudget;
        });
        const auto working = *mod();
        s.notes.push_back(fmt::format(
            "busy: {:.2f} ms per tick (budget {:.1f}), its tick event {:.1f} ms in the last second, longest "
            "call {:.2f} ms", working.msPerTick, pr::kBudgetMs, working.callbacks[0].lastSecondMs,
            working.callbacks[0].maxMs));
        if (!over) p.Problem(fmt::format(
            "busy work every tick didn't put profile-lua over the budget ({:.2f} ms per tick)", working.msPerTick));
        else if (working.callbacks[0].what != "tick event") p.Problem(
            "the busy mod's slowest callback isn't its tick event");

        busy(0);
        if (!WaitFor(5.0, [&]
        {
            const auto m = mod();
            return m && !m->overBudget;
        }))
            p.Problem("profile-lua stayed over the budget after its work stopped");
        int listed = 0;
        for (const auto &m: pr::List())
        {
            ++listed;
            for (const auto &c: m.callbacks)
                if (c.totalMs < 0.0 || c.maxMs < 0.0) p.Problem(m.id + ": negative time for " + c.what);
        }
        s.notes.push_back(fmt::format("{} mods with code in the profiler; the most per tick: {}", listed,
                                      pr::List().front().id));
        End(s);
    }

    // Mirage step 9's UI layer, with tests/mods/ui-lua: its window (most widgets, every frame), its module panel, and a
    // window and a color it leaves open on purpose, which the runtime closes for it: frames keep coming, and the menu's
    // own windows still draw after it.
    void TestMirageUi()
    {
        Step &s = Begin("Mirage UI layer");
        Probe p(s);
        {
            bool docking = false;
            OnRenderThread([&]
            {
                docking = ImGui::GetCurrentContext() && (
                              ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_DockingEnable);
            });
            if (!docking) p.
                    Problem("ImGui's docking isn't on (the docking branch, ImGuiConfigFlags_DockingEnable)");
        }
        Module *m = modules::Find("UI test (Lua)");
        if (!m)
        {
            p.Problem("the ui-lua test mod's module was not found (is tests/mods deployed?)");
            p.Check(1, false);
            End(s);
            return;
        }
        const auto shared = [](const char *key)
        {
            char v[32]{};
            mirage::mods::game_api::ShareGet("ui-lua", key, v, sizeof v);
            return std::atoi(v);
        };
        gui::OpenColumnForTest(m->Tab().c_str());
        const bool expandedWas = m->expanded, visibleWas = gui::visible;
        OnRenderThread([&]
        {
            gui::visible = true; // The panel draws in the menu
            m->expanded = true;
            m->SetEnabled(true);
        });
        const int framesBefore = shared("frames"), panelBefore = shared("panel_frames");
        const bool drew = WaitFor(5.0, [&]
        {
            return shared("frames") >= framesBefore + 20 && shared("panel_frames") >=
                   panelBefore + 20;
        });
        const int frames = shared("frames") - framesBefore, panel = shared("panel_frames") - panelBefore;
        OnRenderThread([&]
        {
            m->SetEnabled(false);
            m->expanded = expandedWas;
            gui::visible = visibleWas;
        });
        gui::OpenColumnForTest("");
        WaitTicks(3);
        s.notes.push_back("window drawn " + std::to_string(frames) + " frames, panel " + std::to_string(panel));
        if (!drew) p.
                Problem("the mod's window or panel did not keep drawing (an unclosed window broke the frame?)");
        p.Check(1, false);
        End(s);
    }

    // Step 31's milestone (runtime/options_menu.h): a mod's post-process pass with a slider in the game's own options
    // menu. tests/mods/postfx-lua's "Tint strength" slider is on the "Mod settings" page of the pause menu (Escape, then
    // Options: the page is opened by the button the menu got, through the scene's own HandleOptionButton). Moving it on
    // the page tints the frame green; the page's Defaults takes it back to 0 and Cancel undoes a change; set to 1 and the
    // menus closed, the game plays on tinted; opened again, the page shows 1, and Defaults turns the tint off.
    void TestOptionsMenu()
    {
        Step &s = Begin("Mirage options menu");
        Probe p(s);
        const auto strength = []
        {
            mirage::mods::EvalResult r;
            OnGameThread([&] { r = mirage::mods::Eval("postfx-lua", "return menu_strength()"); });
            return r.value.empty() ? -1.f : std::strtof(r.value.c_str(), nullptr);
        };
        // The centre pixel after the effects of a frame drawn from now, and whether it is the full green tint
        const auto green = []
        {
            WaitTicks(3);
            postfx::Probe();
            std::uint32_t argb = 0;
            WaitFor(3.0, [&] { return postfx::ProbeResult(&argb); });
            return ((argb >> 16) & 0xFF) < 12 && ((argb >> 8) & 0xFF) > 243 && (argb & 0xFF) < 12;
        };
        // The open pause menus, last opened last (a closed scene keeps its SceneClient: the client's list says what is open)
        const auto pauses = []
        {
            std::vector<Classes::UObject *> open;
            for (auto *c: game::ObjectsOf<Classes::UGameUISceneClient>(game::Freshness::Exact))
                for (std::size_t i = 0; i < c->ActiveScenes.Num(); ++i)
                    if (c->ActiveScenes[i] && c->ActiveScenes[i]->IsA(Classes::UTdUIScene_Pause::StaticClass()))
                        open.push_back(c->ActiveScenes[i]);
            return open;
        };
        // Closed by its scene client, as a scene's own closing animation ends (keys pressed through the player's input don't
        // reach the menus)
        const auto close = [](Classes::UObject *scene)
        {
            auto *client = scene
                               ? static_cast<Classes::UObject *>(static_cast<Classes::UUIScene *>(scene)->
                                   SceneClient)
                               : nullptr;
            if (!client) return;
            mirage::call::Params c(client, "CloseScene");
            c.Set("Scene", scene);
            mirage::call::Call(client, c);
        };
        const auto onPage = [&](const char *function)
        {
            OnGameThread([&]
            {
                if (auto *page = static_cast<Classes::UObject *>(mirage::options_menu::OpenPage()))
                {
                    mirage::call::Params c(page, function);
                    mirage::call::Call(page, c);
                }
            });
            WaitTicks(3);
        };
        // Escape, Options, Mod settings: the page open, or a problem saying where it stopped
        const auto openPage = [&]() -> bool
        {
            KeyEvent("Escape", true);
            WaitTicks(2);
            KeyEvent("Escape", false);
            Classes::UObject *pause = nullptr;
            WaitFor(5.0, [&]
            {
                OnGameThread([&]
                {
                    const auto open = pauses();
                    pause = open.empty() ? nullptr : open.back();
                });
                return pause != nullptr;
            });
            if (!pause) return p.Problem("Escape didn't open the pause menu"), false;
            WaitTicks(20);
            OnGameThread([&]
            {
                auto *content = game::FindObject<Classes::UObject>("TdHUDContent TdGame.Default__TdHUDContent");
                if (!content) return;
                mirage::call::Params get(content, "GetUISceneByName");
                get.SetName("UISceneName", "TdPauseOptions");
                Classes::UObject *archetype = nullptr; // GetRaw: windows.h makes GetObject GetObjectA here
                if (mirage::call::Call(content, get)) get.GetRaw("ReturnValue", &archetype, sizeof archetype);
                if (!archetype) return;
                mirage::call::Params open(pause, "OpenScene"); // What the pause menu's Options button does
                open.Set("SceneToOpen", archetype);
                mirage::call::Call(pause, open);
            });
            void *options = nullptr;
            WaitFor(5.0, [&]
            {
                OnGameThread([&] { options = mirage::options_menu::OpenOptionsScene(); });
                return options != nullptr;
            });
            if (!options) return p.Problem("the pause menu's Options didn't open"), false;
            WaitTicks(30); // Its opening animation
            OnGameThread([] { game::ConsoleCommand("shot"); }); // The Options list with its Mod settings button
            OnGameThread([&] { s.notes.push_back("the button: " + mirage::options_menu::DescribeButton()); });
            bool clicked = false;
            OnGameThread([&] { clicked = mirage::options_menu::ClickModSettings(); });
            if (!clicked) return p.Problem("Options has no Mod settings button (or its click wasn't taken)"), false;
            void *page = nullptr;
            WaitFor(5.0, [&]
            {
                OnGameThread([&] { page = mirage::options_menu::OpenPage(); });
                return page != nullptr;
            });
            if (!page) return p.Problem("the Mod settings page didn't open"), false;
            WaitTicks(30); // Its opening animation
            return true;
        };
        const auto closeAll = [&]
        {
            OnGameThread([&] { close(static_cast<Classes::UObject *>(mirage::options_menu::OpenPage())); });
            for (int i = 0; i < 4; ++i)
            {
                Classes::UObject *top = nullptr;
                OnGameThread([&]
                {
                    const auto open = pauses();
                    top = open.empty() ? nullptr : open.back();
                    close(top);
                });
                if (!top) break;
                WaitFor(3.0, [&]
                {
                    bool still = false;
                    OnGameThread([&] { for (auto *o: pauses()) still |= o == top; });
                    return !still;
                });
            }
            WaitTicks(10);
            bool open = false;
            OnGameThread([&] { open = !pauses().empty() || mirage::options_menu::OpenPage(); });
            if (open) p.Problem("the menus didn't close");
        };

        if (strength() != 0.f) p.Problem(fmt::format("postfx-lua's Tint strength starts at {:.2f}, not 0",
                                                     strength()));
        if (openPage())
        {
            OnGameThread([] { game::ConsoleCommand("shot"); }); // The page, for a person to look at
            WaitTicks(3);
            OnGameThread([&] { mirage::options_menu::SetPageSlider(0, 1.f); });
            WaitTicks(3);
            const float full = strength();
            const bool tinted = green();
            onPage("ResetSettingsToDefault");
            const float defaulted = strength();
            const bool clear = !green();
            OnGameThread([&] { mirage::options_menu::SetPageSlider(0, 0.6f); });
            WaitTicks(3);
            onPage("OnCancelChanges"); // The player's Cancel: the change not kept
            WaitTicks(10);
            const float cancelled = strength();
            s.notes.push_back(fmt::format(
                "Tint strength: {:.2f} moved to 1 ({}), {:.2f} after Defaults ({}), {:.2f} after a Cancel",
                full, tinted ? "green" : "not green", defaulted, clear ? "not green" : "still green", cancelled));
            if (full != 1.f || !tinted) p.Problem("moving the page's slider to 1 didn't tint the frame");
            if (defaulted != 0.f || !clear) p.Problem(
                "Defaults didn't take the slider back to 0 (and the tint off)");
            if (cancelled != 0.f) p.Problem(fmt::format("after Cancel the slider is {:.2f}, not 0", cancelled));
        }
        closeAll();
        // Kept: set to 1, the menus closed, the game plays on tinted; the page shows 1 again, and Defaults turns it off
        if (openPage())
        {
            OnGameThread([&] { mirage::options_menu::SetPageSlider(0, 1.f); });
            WaitTicks(3);
            closeAll();
            const bool playing = green();
            float shown = -1.f;
            if (openPage())
            {
                OnGameThread([&]
                {
                    if (auto *slider = static_cast<Classes::UUISlider *>(mirage::options_menu::PageSlider(0)))
                        shown = slider->SliderValue.CurrentValue;
                });
                onPage("ResetSettingsToDefault");
                closeAll();
            }
            const bool off = !green();
            s.notes.push_back(fmt::format(
                "set to 1 and closed: {}; the page opened again shows {:.2f}; Defaults: {}",
                playing ? "green" : "not green",
                shown, off ? "off" : "still green"));
            if (!playing) p.Problem("the tint didn't stay with the menus closed");
            if (shown != 1.f) p.Problem(
                fmt::format("the page opened again shows {:.2f}, not the slider's 1", shown));
            if (!off) p.Problem("Defaults didn't turn the tint off");
        }
        p.Check(1, true);
        End(s);
    }
} // namespace selftest::detail
#endif
