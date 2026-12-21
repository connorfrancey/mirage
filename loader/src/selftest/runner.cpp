#include "selftest/harness.h"
#include "config.h"
#include "core/cache/cache.h"
#include "core/module.h"
#include "core/notify.h"
#include "core/scheduler.h"
#include "core/setting.h"
#include "gui.h"
#include "hooks.h"
#include "log.h"
#include "paths.h"
#include "unload.h"
#include "util/glz_compat.h"

#if MIRAGE_GAME
#include "game/levels.h"
#include "game/object_ref.h"
#include "game/uobject.h"
#include "runtime/mods/mod_game.h"
#include "runtime/mods/mods.h"
#if MIRAGE_FEATURE_INPUT
#include "tas/engine.h"
#endif
#endif

#include <Windows.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace selftest
{
    namespace detail
    {
        Options g_options;
        bool g_aborted = false;

#if MIRAGE_GAME
        std::atomic<int> g_loadsFinished{0};
        Classes::FVector g_levelStart{};
        bool g_haveLevelStart = false;
#endif
    } // namespace detail

    namespace
    {
        using namespace detail;
        using jc::json;

        bool g_requested = false;
        std::vector<Step> g_steps;
        std::string g_current; // Step in progress (written to the result, so a crash shows where it was)
        ULONGLONG g_started = 0;

        // Runs from the menu (developer mode, Start): on a thread of their own, published for the Test module's window
        std::atomic<bool> g_stop{false}; // Stop(): the waits give up, the run ends and puts everything back
        std::atomic<bool> g_restoring{false}; // Putting settings back: waits work even after Stop or an unload request
        std::atomic<bool> g_interactive{false}; // A run from the menu is going
        std::thread g_worker;
        std::mutex g_publishMutex;
        Progress g_published;
        int g_runs = 0;

        std::filesystem::path ResultPath() { return paths::Dir() / "selftest-result.json"; }

        // Copies the steps for the Test module's window (any thread reads them through Snapshot)
        void Publish()
        {
            std::lock_guard lock(g_publishMutex);
            g_published.seconds = static_cast<double>(GetTickCount64() - g_started) / 1000.0;
            g_published.steps.clear();
            for (const Step &st: g_steps)
            {
                StepView v;
                v.name = st.name;
                v.seconds = st.seconds;
                v.problems = st.problems;
                v.notes = st.notes;
                const bool current = &st == &g_steps.back() && st.name == g_current;
                v.state = !st.ok
                              ? StepView::State::Failed
                              : current
                                    ? StepView::State::Running
                                    : StepView::State::Passed;
                g_published.steps.push_back(std::move(v));
            }
        }

        void WriteResult(bool finished)
        {
            Publish();
            json root;
            root["finished"] = finished;
            bool passed = !g_steps.empty();
            for (const Step &s: g_steps) passed &= s.ok;
            root["passed"] = finished && passed;
            root["current"] = g_current;
            root["seconds"] = static_cast<double>(GetTickCount64() - g_started) / 1000.0;
            const auto strings = [](const std::vector<std::string> &list)
            {
                json out = jc::new_array();
                for (const std::string &v: list) jc::push(out, v);
                return out;
            };
            json steps = jc::new_array();
            for (const Step &s: g_steps)
            {
                json j;
                j["name"] = s.name;
                j["ok"] = s.ok;
                j["seconds"] = s.seconds;
                j["problems"] = strings(s.problems);
                j["notes"] = strings(s.notes);
                jc::push(steps, std::move(j));
            }
            root["steps"] = std::move(steps);
            const auto path = ResultPath();
            const auto tmp = path.string() + ".tmp";
            {
                std::ofstream out(tmp, std::ios::trunc);
                out << jc::dump(root, true);
            }
            // `mirage game-test` reads the file several times a second: a replace while it is open fails, so try again (the
            // last write, finished = true, once got lost that way and the run waited for nothing)
            for (int attempt = 0; attempt < 20; ++attempt)
            {
                if (MoveFileExA(tmp.c_str(), path.string().c_str(), MOVEFILE_REPLACE_EXISTING)) return;
                Sleep(25);
            }
            spdlog::warn("Self-test: {} couldn't be written ({})", path.string(), GetLastError());
        }

        // ---- Waiting --------------------------------------------------------------------------------------------------------
        // Unload requested or Stop() pressed: the test ends. Not while settings are put back afterwards (that must finish).
        bool Interrupted()
        {
            return !g_restoring && (g_stop || unload::Requested());
        }


        // Work handed to another thread that may outlive the wait for it: callers pass closures that capture their own stack
        // by reference, so a job the wait gave up on (a level load stops the game thread's queue) must never run later.
        // Abandoning takes the lock, so a job is either finished before its wait returns or never runs at all.
        struct Job
        {
            std::mutex mutex;
            bool done = false, abandoned = false;
        };

        template<class Post>
        bool RunAndWait(Post &&post, std::function<void()> fn, double timeout)
        {
            auto job = std::make_shared<Job>();
            post([job, fn = std::move(fn)]
            {
                std::lock_guard lock(job->mutex);
                if (job->abandoned) return;
                fn();
                job->done = true;
            });
            if (WaitFor(timeout, [&]
            {
                std::lock_guard lock(job->mutex);
                return job->done;
            }))
                return true;
            std::lock_guard lock(job->mutex);
            job->abandoned = !job->done;
            return job->done;
        }


#if MIRAGE_GAME
        void OnLevelLoad(bool finished) { if (finished) ++g_loadsFinished; }
#endif

        // Setting values of every module, to put back after the test
        struct Saved
        {
            bool enabled;
            int key;
            json settings;
            std::vector<std::pair<int, int> > keys;
        };

        std::map<Module *, Saved> SaveAll()
        {
            std::map<Module *, Saved> out;
            modules::ForEach([&](modules::Tab &, Module &m)
            {
                Saved sv{m.Enabled(), m.key, jc::new_object(), {}};
                for (ctl::Setting *st: m.Settings())
                {
                    sv.keys.emplace_back(st->key, st->keyAlt);
                    if (!st->Persistent()) continue;
                    json v;
                    st->Save(v);
                    sv.settings[st->Name()] = v;
                }
                out.emplace(&m, std::move(sv));
            });
            return out;
        }

        void RestoreAll(const std::map<Module *, Saved> &saved)
        {
            OnRenderThread([&]
            {
                for (const auto &[m, sv]: saved)
                {
                    std::size_t i = 0;
                    for (ctl::Setting *st: m->Settings())
                    {
                        if (i < sv.keys.size())
                        {
                            st->key = sv.keys[i].first;
                            st->keyAlt = sv.keys[i].second;
                        }
                        ++i;
                        if (st->Persistent() && sv.settings.contains(st->Name())) st->Load(sv.settings[st->Name()]);
                    }
                    m->key = sv.key;
                    if (m->Enabled() != sv.enabled) m->SetEnabled(sv.enabled);
                    m->expanded = false;
                }
            }, 10.0);
        }

        // ---- Core startup steps -------------------------------------------------------------------------------------
        bool TestFrames()
        {
            Step &s = Begin("frames");
            const bool drew = WaitFor(30.0, [] { return hooks::EndSceneCalls() > 0; });
            if (!drew)
            {
                Probe(s).Problem("EndScene never ran in 30 s: the menu can't draw");
                End(s);
                return false;
            }
            Probe p(s);
            OnRenderThread([] { gui::visible = true; });
            WaitTicks(10);
            OnRenderThread([] { gui::visible = false; });
            WaitTicks(5);
            OnRenderThread([] { gui::visible = true; });
            WaitTicks(5);
            p.Check(20, false);
            End(s);
            return s.ok;
        }

#if MIRAGE_GAME
        bool TestGame()
        {
            Step &s = Begin("game");
            Probe p(s);
            if (!game::Ready()) p.Problem("game integration not ready (patterns or hooks failed, see the log)");
            else if (!WaitFor(10.0, [t = Ticks()] { return Ticks() > t + 10; })) p.Problem(
                "the engine tick hook does not run");
            p.Check(1, false);
            End(s);
            return s.ok;
        }

        bool TestLevel()
        {
            if (g_options.keepLevel)
            {
                Step &s = Begin("level (current)");
                Probe p(s);
                if (!game::GetStatus().hasPawn || game::IsLoading())
                    p.Problem("no player here: load a level first, or let the test load one");
                else if (const std::string why = WaitPlayerReady(10.0); !why.empty())
                    p.Problem("the player can't be moved here: " + why);
                p.Check(1, true);
                End(s);
                return s.ok;
            }
            if (Lower(g_options.map) == "none") return true;
            Step &s = Begin("level " + g_options.map);
            Probe p(s);
            // The list fills from the game's own data a moment after startup
            std::vector<levels::MapView> maps;
            WaitFor(15.0, [&]
            {
                maps = levels::Maps();
                return !maps.empty();
            });
            const std::string want = Lower(g_options.map);
            int index = -1;
            for (int i = 0; i < static_cast<int>(maps.size()); ++i)
                if (Lower(maps[i].label).find(want) != std::string::npos)
                {
                    index = i;
                    break;
                }
            if (index < 0)
            {
                p.Problem(
                    "no level matching '" + g_options.map + "' in the level list (" + std::to_string(maps.size()) +
                    " levels)");
                End(s);
                return false;
            }
            const int checkpoint = std::min(g_options.checkpoint, static_cast<int>(maps[index].checkpoints.size()));
            s.notes.push_back("loading " + maps[index].label +
                              (checkpoint > 0
                                   ? ", checkpoint " + maps[index].checkpoints[checkpoint - 1]
                                   : ", level start"));
            const int before = g_loadsFinished.load();
            OnRenderThread([index, checkpoint] { levels::Load(index, checkpoint, levels::Method::Game, false); });
            if (!WaitFor(120.0, [&] { return g_loadsFinished.load() > before; }))
                p.Problem("the level did not finish loading within 120 s");
            else if (!WaitFor(60.0, [] { return game::GetStatus().hasPawn && !game::IsLoading(); }))
                p.Problem("no player pawn 60 s after the level loaded");
            else if (const std::string why = WaitPlayerReady(30.0); !why.empty())
            {
                // Nothing that moves the player could be checked
                p.Problem("30 s after loading, the player can't be moved: " + why + " (pick another checkpoint)");
            }
            s.notes.push_back(levels::LastMessage());
            OnGameThread([]
            {
                if (auto *pawn = game::Pawn())
                {
                    g_levelStart = pawn->Location;
                    g_haveLevelStart = true;
                }
            });
            p.Check(1, true);
            End(s);
            return s.ok;
        }

        // While the menu is open the game must not turn the camera (bIgnoreLookInput), and must get it back when it closes.
        void TestInputBlocking()
        {
            Step &s = Begin("input blocking");
            Probe p(s);
            OnRenderThread([] { gui::visible = false; });
            WaitTicks(3);
            bool before = false;
            OnGameThread([&] { if (auto *c = game::Controller()) before = c->bIgnoreLookInput != 0; });
            OnRenderThread([] { gui::visible = true; });
            WaitTicks(3);
            if (const auto problem = Verify([]
                {
                    return WithPlayer([](ATdPlayerPawn *, ATdPlayerController *c)
                    {
                        return Expect(c->bIgnoreLookInput, "look input not blocked while the menu is open");
                    });
                });
                !problem.empty())
                p.Problem(problem);
            OnRenderThread([] { gui::visible = false; });
            WaitTicks(3);
            if (const auto problem = Verify([before]
                {
                    return WithPlayer([before](ATdPlayerPawn *, ATdPlayerController *c)
                    {
                        return Expect((c->bIgnoreLookInput != 0) == before,
                                      "look input not given back when the menu closed");
                    });
                });
                !problem.empty())
                p.Problem(problem);
            OnRenderThread([] { gui::visible = true; });
            p.Check(1, true);
            End(s);
        }
#endif

        void Performance()
        {
            Step &s = Begin("performance");
            const auto t = sched::Ticks();
            char line[200];
            std::snprintf(line, sizeof line,
                          "menu work per tick: avg %.3f ms, last %.3f ms, budget %.2f ms, pressure x%.2f, %llu ticks",
                          t.avgMs, t.lastMs, t.budgetMs, t.pressure, static_cast<unsigned long long>(t.ticks));
            s.notes.push_back(line);
            for (const auto &e: sched::Snapshot())
            {
                if (e.maxUs < 1000.f && e.renderMaxUs < 1000.f) continue;
                std::snprintf(line, sizeof line, "%s: tick avg %.0f us max %.0f us, render avg %.0f us max %.0f us",
                              e.name.c_str(),
                              e.avgUs, e.maxUs, e.renderAvgUs, e.renderMaxUs);
                s.notes.push_back(line);
            }
            for (const auto &c: cache::Snapshot())
            {
                std::snprintf(line, sizeof line, "cache %s (%s): %llu hits, %llu misses, %.1f ms computing",
                              c.name.c_str(),
                              cache::ScopeName(c.scope), static_cast<unsigned long long>(c.hits),
                              static_cast<unsigned long long>(c.misses), c.computeSeconds * 1000.0);
                s.notes.push_back(line);
            }
            End(s);
        }

        void ReadOptions(std::istream &in)
        {
            std::string line;
            while (std::getline(in, line))
            {
                line = Trim(line);
                if (line.empty() || line[0] == '#') continue;
                const auto eq = line.find('=');
                if (eq == std::string::npos) continue;
                const std::string key = Lower(Trim(line.substr(0, eq))), value = Trim(line.substr(eq + 1));
                if (key == "map") g_options.map = value;
                else if (key == "checkpoint") g_options.checkpoint = std::max(0, std::atoi(value.c_str()));
                else if (key == "ticks") g_options.ticks = static_cast<unsigned>(std::clamp(
                                             std::atoi(value.c_str()), 2, 3600));
                else if (key == "only") g_options.only = SplitList(value);
                else if (key == "modtests")
                {
                    const auto ids = SplitList(value);
                    g_options.modTests.assign(ids.begin(), ids.end());
                } else if (key == "skip") g_options.skip = SplitList(value);
                else if (key == "quit") g_options.quit = value != "0";
                else if (key == "fast") g_options.fast = value != "0";
                else if (key == "safemode") g_options.safeMode = value == "1";
                else spdlog::warn("Self-test: unknown option '{}'", key);
            }
        }

        BOOL CALLBACK CloseGameWindow(HWND h, LPARAM)
        {
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            if (pid == GetCurrentProcessId() && IsWindowVisible(h) && !GetWindow(h, GW_OWNER)) PostMessageW(
                h, WM_CLOSE, 0, 0);
            return TRUE;
        }

        // The feature tests, by name (--only / --skip pick them like modules). `fastTas`: its playbacks don't depend on pacing,
        // so in fast mode they run as fast as they go. `optIn`: measurements, only when picked by name.
        struct Named
        {
            const char *name;

            void (*run)();

            bool fastTas;
            bool optIn = false;
        };

        const Named *FeatureList()
        {
#if MIRAGE_GAME
            static const Named tests[] = {
                {"Collision view inspect", &TestCollisionInspect, false},
                {"Collision view static geometry", &TestCollisionStatic, false},
                {"Mirage runtime", &TestMirageRuntime, false},
                {"Mirage layouts", &TestMirageLayouts, false},
#if MIRAGE_FEATURE_OBJECT_INSPECTOR
                {"Mirage inspector", &TestObjectInspector, false},
#endif
                {"Mirage calls", &TestMirageCalls, false},
                {"Mirage function hooks", &TestMirageFunctionHooks, false},
                {"Mirage mods", &TestMirageMods, false},
                {"Mirage lifecycle", &TestMirageLifecycle, false},
                {"Mirage hooks from mods", &TestMirageModHooks, false},
                {"Mirage engine symbols", &TestEngineSymbols, false},
                {"Mirage movement tuning", &TestMovementTuning, false},
                {"Mirage custom move (probe)", &TestCustomMoveProbe, false},
                {"Mirage custom move", &TestCustomMove, false},
                {"Mirage animation", &TestAnimation, false},
                {"Mirage animation browser", &TestAnimationBrowser, false},
                {"Mirage walkthrough", &TestWalkthrough, false},
                {"Mirage custom animation", &TestCustomAnimation, false},
                {"Mirage conflicts", &TestConflicts, false},
                {"Mirage safe mode", &TestSafeMode, false},
                {"Mirage Kismet (read)", &TestKismetRead, false},
                {"Mirage Kismet (edit)", &TestKismetEdit, false},
                {"Mirage Kismet (layer)", &TestKismetLayer, false},
                {"Mirage physics", &TestPhysics, false},
                {"Mirage triggers", &TestTriggers, false},
                {"Mirage pieces", &TestPieces, false},
                {"Mirage UI layer", &TestMirageUi, false},
                {"Cache system", &TestCacheSystem, false},
                {"Memory manager", &TestMemoryManager, false},
                {"Crash reporter", &TestCrashReporter, false},
                {"Mirage C# mods", &TestCSharpMods, false},
                {"Mirage content", &TestMirageContent, false},
                {"Mirage textures", &TestMirageTextures, false},
                {"Mirage resource packs", &TestMirageResourcePacks, false},
                {"Mirage script patch", &TestMirageScriptPatch, true},
                {"Mirage script injection", &TestScriptInjection, false},
                {"Mirage script injection (Lua)", &TestScriptInjectionMods, true},
                {"Mirage natives (Lua)", &TestNativesLua, false},
                {"Mirage classes (probe)", &TestClassesProbe, false},
                {"Mirage classes (.uc)", &TestClassesSource, false},
                {"Mirage classes (Lua)", &TestClassesLua, false},
                {"Mirage classes (C#)", &TestClassesCSharp, false},
                {"Mirage classes (example mod)", &TestClassesExample, false},
                {"Mirage level additions", &TestLevelLayers, false},
                {"Mirage maps", &TestModMaps, false},
                {"Mirage editor map", &TestEditorMap, false},
                {"Mirage mission", &TestMission, false},
                {"Mirage profiler", &TestProfiler, false},
                {"Mirage console", &TestConsole, false},
                {"Mirage Kismet editor", &TestKismetEditor, false},
                {"Mirage script editor", &TestScriptEditor, false},
                {"Mirage level editor", &TestLevelEditor, false},
                {"Mirage AI", &TestAI, false},
                {"Mirage class states", &TestClassStates, false},
                {"Mirage path building", &TestPathBuilding, false, true},
                {"Mirage models", &TestModels, false},
                {"Mirage materials", &TestMaterials, false},
                {"Mirage Field Lab", &TestFieldLab, false},
#if MIRAGE_FEATURE_TAS
                {"Mirage TAS 2.0", &TestTasEngine, false},
#endif
                {"Mirage mesh replacement", &TestMeshReplacement, false},
                // Opt-in: fails until every point gets reach specs (step 28)
                {"Mirage arms", &TestArms, false},
                {"Mirage options menu", &TestOptionsMenu, false},
                {"Mirage vehicles", &TestVehicles, false},
                {"Mirage grapple", &TestGrapple, false},
                {"Mirage blink", &TestBlink, false},
                {"Mirage sound", &TestSound, false},
                {"Mirage post-processing", &TestPostfx, false},
                {"Mirage world access", &TestWorldAccess, false},
                {"Mirage world access (C#)", &TestWorldAccessCs, false},
                {"Mirage change log", &TestChangeLog, false},
                {"Engine script events", &TestEngineScriptEvents, false},
                {"Engine console", &TestEngineConsole, false},
                {"Mirage declaration reload", &TestDeclarationReload, true},
                {"Mod tests", &TestModTests, false}, // After the loader's own steps: a mod's tests may change the game
                {"Engine death hook", &TestEngineDeath, false}, // Last: it restarts the checkpoint
                {nullptr, nullptr, false},
            };
            return tests;
#else
            static const Named none[] = {{nullptr, nullptr, false}};
            return none;
#endif
        }
    } // namespace

    namespace detail
    {
        std::string Lower(std::string s)
        {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c)
            {
                return static_cast<char>(std::tolower(c));
            });
            return s;
        }

        std::string Trim(const std::string &s)
        {
            const auto b = s.find_first_not_of(" \t\r\n");
            if (b == std::string::npos) return {};
            return s.substr(b, s.find_last_not_of(" \t\r\n") - b + 1);
        }

        std::set<std::string> SplitList(const std::string &s)
        {
            std::set<std::string> out;
            std::stringstream ss(s);
            std::string item;
            while (std::getline(ss, item, ','))
                if (auto t = Trim(item); !t.empty()) out.insert(t);
            return out;
        }

        // Sleeps in small steps; false if unload was requested meanwhile (the test stops then).
        bool Wait(double seconds)
        {
            const ULONGLONG end = GetTickCount64() + static_cast<ULONGLONG>(seconds * 1000.0);
            while (GetTickCount64() < end)
            {
                if (Interrupted())
                {
                    g_aborted = true;
                    return false;
                }
                Sleep(1);
            }
            return true;
        }

        // Waits until `cond` holds or `seconds` pass. True if it held.
        bool WaitFor(double seconds, const std::function<bool()> &cond)
        {
            const ULONGLONG end = GetTickCount64() + static_cast<ULONGLONG>(seconds * 1000.0);
            while (GetTickCount64() < end)
            {
                if (cond()) return true;
                if (Interrupted())
                {
                    g_aborted = true;
                    return false;
                }
                Sleep(1);
            }
            return cond();
        }

#if MIRAGE_GAME
        unsigned long long Ticks() { return game::GetStatus().ticks; }
#endif

        // Waits until `n` more frames are drawn and the game ticked `n` more times (the slower of the two decides; ticks don't
        // count while a level loads). Waiting for ticks and frames instead of seconds keeps the test short on a fast machine
        // and fair on a slow one. A stall of `timeout` seconds is logged as an error, which fails the step it happens in.
        bool WaitTicks(unsigned n, double timeout)
        {
            const unsigned frames0 = hooks::EndSceneCalls();
#if MIRAGE_GAME
            const auto ticks0 = Ticks();
            const auto done = [&]
            {
                const bool ticked = !game::Ready() || game::IsLoading() || Ticks() >= ticks0 + n;
                return hooks::EndSceneCalls() >= frames0 + n && ticked;
            };
#else
            const auto done = [&] { return hooks::EndSceneCalls() >= frames0 + n; };
#endif
            if (WaitFor(timeout, done) || g_aborted) return true;
            spdlog::error("Stall: {} frames and ticks did not come within {:.0f} s (frames {} -> {})", n, timeout,
                          frames0,
                          hooks::EndSceneCalls());
            return false;
        }

        // Runs `fn` on the render thread and waits for it (like a click in the menu). False if no frame came to run it.
        bool OnRenderThread(std::function<void()> fn, double timeout)
        {
            return RunAndWait([](std::function<void()> f) { hooks::RunOnRenderThread(std::move(f)); }, std::move(fn),
                              timeout);
        }

#if MIRAGE_GAME
        // Waits for a level load that may be running (or about to start) to finish and the game to tick again.
        bool SettleAfterLoad(double seconds)
        {
            if (!WaitFor(seconds, [] { return !game::IsLoading(); })) return false;
            const auto t = Ticks();
            return WaitFor(seconds, [&] { return Ticks() > t + 5; });
        }

        // Runs `fn` on the game thread (in the next engine tick) and waits for it. False if the game didn't tick.
        bool OnGameThread(std::function<void()> fn, double timeout)
        {
            return RunAndWait([](std::function<void()> f) { game::RunOnGameThread(std::move(f)); }, std::move(fn),
                              timeout);
        }

        // Why the player can't be moved right now ("" when they can): no pawn, a cutscene, input held back by the level's
        // scripting, frozen. After a load the game holds the player for a moment; a count of ticks is no measure of that (with
        // the frame rate cap off, 30 ticks pass in a tenth of a second), this is.
        std::string PlayerNotReady()
        {
            std::string why = "the game thread did not answer";
            OnGameThread([&]
            {
                auto *pawn = game::Pawn();
                auto *pc = game::Controller();
                if (!pawn || !pc) why = "no player";
                else if (pawn->bCutsceneIsSkippable || pc->bCinematicMode) why = "in a cutscene";
                else if (pc->bIgnoreMoveInput) why = "the level holds back the player's input";
                else if (pc->bFrozen) why = "the player is frozen";
                else why.clear();
            }, 1.0);
            return why;
        }

        // Waits until the player can be moved, then a quarter second more (the level's own scripts settle). The reason when not.
        std::string WaitPlayerReady(double timeout)
        {
            std::string why;
            if (!WaitFor(timeout, [&]
            {
                why = PlayerNotReady();
                return why.empty();
            }))
                return why;
            Wait(0.25);
            return PlayerNotReady();
        }

        // Evaluates `check` on the game thread: "" when it holds, else what is wrong.
        std::string Verify(const std::function<std::string()> &check)
        {
            std::string result = "the game thread did not run the check";
            OnGameThread([&] { result = check(); });
            return result;
        }

        std::string Expect(bool ok, const char *what) { return ok ? std::string() : std::string(what); }

        float Distance(const Classes::FVector &a, const Classes::FVector &b)
        {
            const float dx = a.X - b.X, dy = a.Y - b.Y, dz = a.Z - b.Z;
            return std::sqrt(dx * dx + dy * dy + dz * dz);
        }

        // A value a mod shares (mirage.share), as a number
        int SharedInt(const char *mod, const char *key)
        {
            char v[32]{};
            mirage::mods::game_api::ShareGet(mod, key, v, sizeof v);
            return std::atoi(v);
        }

        // The player's own key for a binding command ("GBA_MoveForward"): keyboard keys only, no modifier combos. Game thread.
        std::string KeyFor(ATdPlayerController *pc, const std::string &command, const char *fallback)
        {
            if (pc && pc->PlayerInput)
            {
                auto &binds = pc->PlayerInput->Bindings;
                for (std::size_t i = 0; i < binds.Num(); ++i)
                {
                    const auto &b = binds[i];
                    if (b.Control || b.Shift || b.Alt || !b.Command.IsValid()) continue;
                    const std::string cmd = b.Command.ToString(), key = b.Name.GetName();
                    if (key.rfind("XboxTypeS_", 0) == 0 || key.rfind("GBA_", 0) == 0) continue; // Gamepad, or an alias
                    if (cmd.rfind(command, 0) == 0 && (cmd.size() == command.size() || cmd[command.size()] == ' ' ||
                                                       cmd[command.size()] == '|'))
                        return key;
                }
            }
            return fallback;
        }

        // Back on the ground and walking (or 10 s passed). The kick tests jump and fall: in fast mode a tick count is almost
        // no game time, so the next test would start with the player still in the air.
        void WaitGrounded()
        {
            WaitFor(10.0, []
            {
                bool ok = false;
                OnGameThread([&]
                {
                    auto *pawn = game::Pawn();
                    // Walking, not only on the ground: after a high fall the landing moves hold the player's velocity for a
                    // while, and a step that launches the player (the bounce pads) would measure the landing instead
                    ok = pawn && pawn->Physics == Classes::EPhysics::PHYS_Walking &&
                         pawn->MovementState == Classes::EMovement::MOVE_Walking;
                }, 1.0);
                return ok;
            });
            WaitTicks(5);
        }

        // Whether a mod is loaded (false: switched off in the mod manager, left out, or not installed)
        bool ModLoaded(const std::string &id)
        {
            for (const auto &m: mirage::mods::List())
                if (m.id == id) return m.loaded;
            return false;
        }

        // A checkpoint restart, waited out: the restart runs on a later tick, so the pawn there now is the old one until a new
        // one (another ObjectId: a new pawn can take the old one's memory) is in and ready. False if none came.
        bool RestartAndWait(double timeout)
        {
            game::ObjectId before{};
            OnGameThread([&]
            {
                before = game::IdOf(game::Pawn());
                levels::RestartFromLastCheckpoint();
            });
            const bool came = WaitFor(timeout, [&]
            {
                bool fresh = false;
                OnGameThread([&]
                {
                    const auto *now = game::Pawn();
                    fresh = now && !game::IsLoading() && !(game::IdOf(now) == before);
                }, 1.0);
                return fresh;
            });
            WaitPlayerReady(5.0); // Frozen a while after a Prologue restart: what's checked next doesn't need it moving
            return came;
        }

        // The game's own clock (WorldInfo.TimeSeconds): what a wait in game time measures. -1 without a world.
        double GameSeconds()
        {
            double t = -1.0;
            OnGameThread([&]
            {
                if (auto *w = static_cast<Classes::AWorldInfo *>(game::World())) t = w->TimeSeconds;
            }, 1.0);
            return t;
        }

        // A key pressed or let go as if on the keyboard, through the engine's input (the loader's input service): the player's
        // own bindings decide what it does. False if the engine's input isn't there.
        bool KeyEvent(const std::string &key, bool down)
        {
            bool ok = false;
            OnGameThread([&]
            {
                const Classes::FName name(key.c_str());
                tas::engine::RawInput in;
                in.nameIndex = name.Index;
                in.nameNumber = name.Number;
                in.event = down ? 0 : 1;
                in.value = 1.f;
                ok = name.Index != 0 && tas::engine::Inject(in);
            });
            return ok;
        }

        // Holds `key` for `seconds` of game time (the self-test runs uncapped: a count of ticks is almost no game time),
        // calling `each` on the game thread every tick meanwhile. False if the key couldn't be pressed.
        bool HoldKey(const std::string &key, double seconds, const std::function<void()> &each)
        {
            if (!KeyEvent(key, true)) return false;
            const double start = GameSeconds();
            while (!g_aborted)
            {
                if (each) OnGameThread(each, 1.0);
                const double now = GameSeconds();
                if (now < 0.0 || now - start >= seconds) break;
                WaitTicks(1);
            }
            KeyEvent(key, false);
            return true;
        }

        // A standing jump: how high the player gets above where it started (-1: it couldn't be done)
        float StandingJump()
        {
            std::string jumpKey;
            OnGameThread([&] { jumpKey = KeyFor(game::Controller(), "GBA_Jump", "SpaceBar"); });
            WaitGrounded();
            float startZ = 0.f, topZ = 0.f;
            bool ok = false;
            OnGameThread([&]
            {
                if (auto *pawn = game::Pawn()) startZ = topZ = pawn->Location.Z, ok = true;
            });
            if (!ok) return -1.f;
            const auto sample = [&]
            {
                if (auto *pawn = game::Pawn()) topZ = std::max(topZ, pawn->Location.Z);
            };
            // Pressed briefly (a tap), then watched for the rest of a jump's time in the air
            if (!HoldKey(jumpKey, 0.05, sample)) return -1.f;
            const double start = GameSeconds();
            while (!g_aborted && GameSeconds() - start < 1.5)
            {
                OnGameThread(sample, 1.0);
                WaitTicks(1);
            }
            WaitGrounded();
            return topZ - startZ;
        }
#endif

        Probe::Probe(Step &step) : step_(step)
        {
            frames_ = hooks::EndSceneCalls();
#if MIRAGE_GAME
            ticks_ = Ticks();
#endif
            std::vector<logging::Entry> ignored;
            logId_ = logging::CopySince(0, ignored); // Newest id
            start_ = GetTickCount64();
        }

        void Probe::Check(unsigned minFrames, bool expectTicks)
        {
            const unsigned frames = hooks::EndSceneCalls() - frames_;
            if (frames < minFrames)
                Problem(
                    "only " + std::to_string(frames) + " frames drawn (expected at least " + std::to_string(
                        minFrames) +
                    "): rendering stalled");
#if MIRAGE_GAME
            const auto ticks = Ticks() - ticks_;
            if (expectTicks && game::Ready() && !game::IsLoading() && ticks == 0)
                Problem("the game did not tick: game thread stalled");
#else
            (void) expectTicks;
#endif
            std::vector<logging::Entry> entries;
            logging::CopySince(logId_, entries);
            for (const auto &e: entries)
            {
                if (e.text.rfind("Self-test", 0) == 0) continue;
                const bool expected = std::any_of(expected_.begin(), expected_.end(),
                                                  [&](const std::string &part)
                                                  {
                                                      return e.text.find(part) != std::string::npos;
                                                  });
                if (e.level >= logging::Level::Error && !expected) Problem("log: " + e.text);
                else if (e.level >= logging::Level::Warn) step_.notes.push_back(
                    "log " + std::string(expected ? "(expected)" : "warning") + ": " + e.text);
            }
            step_.seconds = static_cast<double>(GetTickCount64() - start_) / 1000.0;
        }

        void Probe::Expect(std::string part) { expected_.push_back(std::move(part)); }

        void Probe::Problem(std::string text)
        {
            spdlog::error("Self-test: {}: {}", step_.name, text);
            step_.ok = false;
            step_.problems.push_back(std::move(text));
            Publish();
        }

        Step &Begin(std::string name)
        {
            spdlog::info("Self-test: {}...", name);
            g_current = name;
            g_steps.push_back({std::move(name)});
            WriteResult(false);
            return g_steps.back();
        }

        void End(Step &s)
        {
            spdlog::info("Self-test: {} {}{}", s.name, s.ok ? "ok" : "FAILED",
                         s.problems.empty() ? "" : ": " + s.problems.front());
            g_current.clear();
            WriteResult(false);
        }
    } // namespace detail

    using namespace detail;

    bool Requested()
    {
        const auto path = paths::Dir() / "selftest";
        std::ifstream in(path);
        if (!in) return false;
        ReadOptions(in);
        in.close();
        std::error_code ec;
        std::filesystem::remove(path, ec); // Once: a crash must not make every later start a test
        std::filesystem::remove(ResultPath(), ec);
        g_requested = true;
        g_started = GetTickCount64();
        spdlog::info("Self-test requested: map={} checkpoint={} ticks={} quit={}", g_options.map, g_options.checkpoint,
                     g_options.ticks, g_options.quit);
        WriteResult(false);
        return true;
    }

    // The engine's frame rate cap (UGameEngine.bSmoothFrameRate, 62 fps): off while testing, so frame and tick counted waits
    // go as fast as the PC draws. Put back as it was.
    void SetFrameRateCap(bool on)
    {
#if MIRAGE_GAME
        static bool was = true, changed = false;
        if (on && !changed) return;
        OnGameThread([&]
        {
            const auto &objects = Classes::UObject::GetGlobalObjects();
            for (std::size_t i = 0; i < objects.Num(); ++i)
            {
                auto *o = objects.GetByIndex(i);
                if (!o || !game::IsA(o, Classes::UGameEngine::StaticClass()) || o->GetName().rfind("Default__", 0) == 0)
                    continue;
                auto *engine = static_cast<Classes::UGameEngine *>(o);
                if (on) engine->bSmoothFrameRate = was ? 1 : 0;
                else
                {
                    was = engine->bSmoothFrameRate != 0;
                    engine->bSmoothFrameRate = 0;
                    changed = true;
                }
                spdlog::info("Self-test: frame rate cap {}", on ? "back on" : "off (fast mode)");
                break;
            }
        });
        if (on) changed = false;
#else
        (void) on;
#endif
    }

    // The whole test (both ways: the `selftest` file and the Test module). Leaves the menu open when run from the menu.
    static void RunTests(bool fromMenu)
    {
#if MIRAGE_GAME
        static bool listening = false; // Once: every run would add another callback
        if (!listening) game::OnLevelLoad(&OnLevelLoad);
        listening = true;
#endif
        const auto saved = SaveAll();
        // The player moving as the game makes it: modules the player left on that change movement (the Level Editor's Fly
        // is No Clip) are off for the run, and back as they were after it (RestoreAll)
        OnRenderThread([]
        {
            for (const char *name: {"No Clip", "Flight", "Game Speed"})
                if (Module *m = modules::Find(name); m && m->Enabled())
                {
                    spdlog::info("Self-test: {} was on: off for the run", name);
                    m->SetEnabled(false);
                }
        });
        notify::SetMuted(true); // Nothing on screen but what the modules draw (the HUD checks measure it)
        if (g_options.fast) SetFrameRateCap(false);

        if (TestFrames())
        {
#if MIRAGE_GAME
            if (TestGame() && !g_aborted && TestLevel() && !g_aborted &&
                (g_options.keepLevel || Lower(g_options.map) != "none"))
            {
                TestInputBlocking();
                const Named *tests = FeatureList();
                for (const Named *t = tests; t->name && !g_aborted; ++t)
                {
                    if (!g_options.only.empty() && !g_options.only.count(t->name)) continue;
                    if (t->optIn && !g_options.only.count(t->name)) continue;
                    if (g_options.skip.count(t->name)) continue;
                    t->run();
                }
            }
#endif
            std::vector<Module *> mods;
            // Hidden ones aren't in the menu (a crashed mod's, developer-only ones while developer mode is off)
            // Modules that fail on purpose are left to their own steps (Throw (C#): "Mirage C# mods")
            static const std::set<std::string> kFailsOnPurpose = {"Throw (C#)"};
            modules::ForEach([&](modules::Tab &, Module &m)
            {
                if (Selected(m) && !m.Hidden() && !kFailsOnPurpose.count(m.Name())) mods.push_back(&m);
            });
            // Actions that leave the level go last
            std::stable_partition(mods.begin(), mods.end(), [](Module *m) { return m->Name() != "Main Menu"; });
            for (Module *m: mods)
            {
                if (g_aborted) break;
                TestModule(*m);
            }
            if (!g_aborted && g_options.only.empty()) TestAllOn(mods);
        }
        if (!g_aborted) Performance();
        g_restoring = true; // Stopped or not: everything goes back the way it was
        if (g_options.fast) SetFrameRateCap(true);
        notify::SetMuted(false);
        RestoreAll(saved);
        g_restoring = false;
        gui::visible = fromMenu; // From the menu: the menu stays open on the results
    }

    void Run()
    {
        if (!g_requested) return;
        RunTests(false);
        spdlog::info("Self-test: done, unloading");
    }

    void Finish(bool unloadedCleanly)
    {
        if (!g_requested) return;
        Step &s = Begin("unload");
        if (!unloadedCleanly)
        {
            s.ok = false;
            s.problems.push_back("hooks were not removed cleanly");
        }
        End(s);
        if (g_aborted)
        {
            Step &a = Begin("aborted");
            a.ok = false;
            a.problems.push_back("unload was requested in the middle of the test (END, or the unload event)");
            End(a);
        }
        WriteResult(true);
        bool passed = true;
        for (const Step &st: g_steps) passed &= st.ok;
        spdlog::info("Self-test {}: {} steps", passed ? "PASSED" : "FAILED", g_steps.size());
        if (g_options.quit)
        {
            spdlog::info("Self-test: closing the game");
            EnumWindows(CloseGameWindow, 0);
        }
    }

    // ---- Runs from the menu (developer mode) --------------------------------------------------------------------------------
    std::vector<TestInfo> FeatureTests()
    {
        std::vector<TestInfo> out;
        for (const Named *t = FeatureList(); t->name; ++t) out.push_back({t->name, t->optIn});
        return out;
    }

    bool Running() { return g_interactive.load(); }

    void Stop()
    {
        if (!g_interactive) return;
        g_stop = true;
        spdlog::info("Self-test: stopping...");
    }

    bool Start(RunOptions o)
    {
        if (g_requested || g_interactive.exchange(true)) return false; // A run (or the file's test) is going
        if (g_worker.joinable()) g_worker.join(); // The last run's thread: already done

        g_options = Options{};
        g_options.only = std::move(o.only);
        g_options.keepLevel = !o.loadLevel;
        g_options.map = o.map.empty() ? "edge_p" : o.map;
        g_options.checkpoint = std::max(0, o.checkpoint);
        g_options.ticks = std::clamp(o.ticks, 2u, 3600u);
        g_options.fast = o.fast;
        g_options.quit = false;
        g_steps.clear();
        g_current.clear();
        g_aborted = false;
        g_stop = false;
        g_started = GetTickCount64();

        // How many steps to expect, for the progress bar: frames, game, level, input blocking, the picked feature tests and
        // modules, all modules on (full runs), performance
        int planned = 2;
#if MIRAGE_GAME
        planned += 2;
        for (const Named *t = FeatureList(); t->name; ++t)
            if (g_options.only.empty() ? !t->optIn : g_options.only.count(t->name) != 0) ++planned;
#endif
        modules::ForEach([&](modules::Tab &, Module &m) { if (Selected(m)) ++planned; });
        if (g_options.only.empty()) ++planned;

        std::vector<logging::Entry> ignored;
        const std::uint64_t firstLog = logging::CopySince(0, ignored);
        {
            std::lock_guard lock(g_publishMutex);
            g_published = Progress{};
            g_published.running = true;
            g_published.run = ++g_runs;
            g_published.planned = planned;
            g_published.firstLogId = firstLog;
        }
        spdlog::info("Self-test: run {} started: {}, {}, {} ticks per module, {}", g_runs,
                     g_options.only.empty() ? "everything" : std::to_string(g_options.only.size()) + " test(s) picked",
                     g_options.keepLevel ? "current level" : "level " + g_options.map, g_options.ticks,
                     g_options.fast ? "fast mode" : "real speed");

        g_worker = std::thread([]
        {
            config::SetAutoSave(false); // The test switches settings: never into the player's config (put back after)
            // The crash reporter and hang detector on for the run, whatever the player's config says: a crash or a hang
            // mid-test is reported with where it happened, and the "Crash reporter" step tests the module it needs
            if (Module *reporter = modules::Find("Crash Reporter"); reporter && !reporter->Enabled())
                OnRenderThread([reporter] { reporter->SetEnabled(true); });
            RunTests(true);
            WriteResult(true); // selftest-result.json, like `mirage game-test`
            int failed = 0;
            for (const Step &st: g_steps) failed += st.ok ? 0 : 1;
            const double seconds = static_cast<double>(GetTickCount64() - g_started) / 1000.0;
            if (g_aborted)
                spdlog::warn("Self-test: run stopped after {} steps ({} failed), {:.1f} s", g_steps.size(), failed,
                             seconds);
            else if (failed)
                spdlog::error("Self-test: run FAILED: {} of {} steps failed, {:.1f} s", failed, g_steps.size(),
                              seconds);
            else
                spdlog::info("Self-test: run PASSED: {} steps, {:.1f} s", g_steps.size(), seconds);
            config::SetAutoSave(true);
            {
                std::lock_guard lock(g_publishMutex);
                g_published.running = false;
                g_published.stopped = g_aborted;
                g_published.seconds = seconds;
            }
            g_interactive = false;
        });
        return true;
    }

    void Shutdown()
    {
        if (g_interactive) g_stop = true;
        if (g_worker.joinable()) g_worker.join();
    }

    Progress Snapshot()
    {
        std::lock_guard lock(g_publishMutex);
        Progress p = g_published;
        if (p.running) p.seconds = static_cast<double>(GetTickCount64() - g_started) / 1000.0;
        return p;
    }
} // namespace selftest
