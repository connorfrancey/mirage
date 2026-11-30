#include "selftest.h"
#include "diag.h"

#include "config.h"
#include "core/devmode.h"
#include "core/module.h"
#include "core/notify.h"
#include "core/scheduler.h"
#include "core/cache/cache.h"
#include "core/setting.h"
#include "core/input/keys.h"
#include "gui.h"
#include "hooks.h"
#include "log.h"
#include "paths.h"
#include "unload.h"
#if MIRAGE_GAME
#include "game/game.h"
#include "game/uobject.h"
#include "game/levels.h"
#include "game/object_cache.h"
#include "game/player_state.h"
#include "runtime/mods/mod_game.h"
#include "runtime/engine/call.h"
#include "runtime/engine/engine_calls.h"
#include "runtime/engine/fhooks.h"
#include "runtime/content/file_redirect.h"
#include "runtime/content/model_files.h"
#include "runtime/content/models.h"
#include "runtime/options_menu.h"
#include "runtime/content/resource_pack.h"
#include "runtime/content/resource_packs.h"
#include "runtime/content/texture_overlays.h"
#include "core/cache/cache_evict.h"
#include "core/cache/cache_sched.h"
#include "game/object_query.h"
#include "runtime/content/class_source.h"
#include "runtime/classes.h"
#include "runtime/world/layers.h"
#include "runtime/world/maps.h"
#include "render/postfx.h"
#include "runtime/world/routes.h"
#include <imgui.h>
#include "runtime/engine/inject.h"
#include "runtime/kismet/kismet.h"
#include "runtime/mods/mod_internal.h"
#include "runtime/world/physics.h"
#include "runtime/kismet/kismet_trace.h"
#include "runtime/kismet/kismet_layers.h"
#include "runtime/mods/mod_profile.h"
#include "runtime/mods/mod_world.h"
#include "runtime/world/navigation.h"
#include "runtime/engine/detours.h"
#include "runtime/engine/symbols.h"
#include "runtime/engine/natives.h"
#include "runtime/engine/script_patch.h"
#include "runtime/engine/reflect.h"
#include "runtime/world/layout.h"
#include "runtime/lua/lua_vm.h"
#include "core/events.h"
#include "core/tasks.h"
#include "runtime/crash_reporter.h"
#include "crashhandler/window.h"
#include "crashhandler/symbols.h"
#include "runtime/mods/mod_dotnet.h"
#include "runtime/mem/arena.h"
#include "runtime/mem/manager.h"
#include "runtime/mem/pool.h"
#include "runtime/memory.h"
#include "runtime/mods/mods.h"
#include "runtime/engine/resolve.h"
#include "runtime/content/packages.h"
#if MIRAGE_FEATURE_MOD_MANAGER
#include "features/misc/mod_manager.h"
#endif
#if MIRAGE_FEATURE_OBJECT_INSPECTOR
#include "features/misc/object_inspector.h"
#endif
#if MIRAGE_GAME
#include "runtime/lua/repl.h"
#endif
#if MIRAGE_FEATURE_KISMET_EDITOR
#include "features/misc/kismet_editor.h"
#endif
#if MIRAGE_FEATURE_SCRIPT_EDITOR
#include "features/misc/script_editor.h"
#include "font.h"
#endif
#if MIRAGE_FEATURE_LEVEL_EDITOR
#include "features/misc/level_editor/level_editor.h"
#include "features/misc/level_editor/scene.h"
#include "features/misc/level_editor/camera.h"
#endif
#include "runtime/mods/mod_identity.h"
#if MIRAGE_FEATURE_ANIMATION_BROWSER
#include "features/misc/animation_browser.h"
#include "runtime/anim/anim.h"
#endif
#include <shlobj.h>
#if MIRAGE_FEATURE_INPUT
#include "tas/engine.h"
#include "tas/input_monitor.h"
#endif

#include "sdk/SDK.hpp"
#include <cmath>
#include <cstdio>
#endif

#include <Windows.h>
#include "game/object_ref.h"
#include "util/float_util.h"
#include "runtime/world/world_events.h"
#include "runtime/changes.h"
#include "runtime/actions.h"
#include "runtime/anim/moves.h"
#include "runtime/anim/anim.h"
#include "util/glz_compat.h"
#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <unordered_map>
#include <string>
#include <thread>
#include <vector>

namespace selftest
{
    namespace
    {
        using jc::json;

        struct Options
        {
            std::vector<std::string> modTests;
            // "Mod tests": only these mods' tests (all when empty): `mirage mod test`
            std::string map = "edge_p";
            int checkpoint = 2; // 0/1 = start of the level: the Prologue's intro cutscene holds the player there
            unsigned ticks = 10; // Engine ticks (and frames) each module stays on
            std::set<std::string> only, skip;
            bool quit = true;
            // The engine's frame rate cap (62) off while testing, and TAS playbacks that don't depend on pacing as fast as they
            // go: the waits count frames and ticks, so they pass as fast as the PC draws. Off: the game as players run it.
            bool fast = true;
            bool keepLevel = false; // Run from the menu: test in the level the player is in (no level load)
            bool safeMode = false; // mirage game-test --safe-mode: the tool planted the start marker, so no mod loads
        };

        struct Step
        {
            std::string name;
            bool ok = true;
            std::vector<std::string> problems, notes;
            double seconds = 0.0;
        };

        bool g_requested = false;
        Options g_options;
        std::vector<Step> g_steps;
        std::string g_current; // Step in progress (written to the result, so a crash shows where it was)
        ULONGLONG g_started = 0;
        bool g_aborted = false; // Unload requested (or Stop) in the middle: stop testing

        // Runs from the menu (developer mode, Start): on a thread of their own, published for the Test module's window
        std::atomic<bool> g_stop{false}; // Stop(): the waits give up, the run ends and puts everything back
        std::atomic<bool> g_restoring{false}; // Putting settings back: waits work even after Stop or an unload request
        std::atomic<bool> g_interactive{false}; // A run from the menu is going
        std::thread g_worker;
        std::mutex g_publishMutex;
        Progress g_published;
        int g_runs = 0;

        // Buttons that would open windows on the desktop, delete files or run for minutes: never pressed
        const std::set<std::string> kNoPress = {
            "Open log file", "Open themes folder", "Open save states folder",
            "Clear saved state"
        }; // Load State is tested next and needs it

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
        bool WaitTicks(unsigned n, double timeout = 10.0)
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

        // Runs `fn` on the render thread and waits for it (like a click in the menu). False if no frame came to run it.
        bool OnRenderThread(std::function<void()> fn, double timeout = 5.0)
        {
            return RunAndWait([](std::function<void()> f) { hooks::RunOnRenderThread(std::move(f)); }, std::move(fn),
                              timeout);
        }

#if MIRAGE_GAME
        std::atomic<int> g_loadsFinished{0};
        void OnLevelLoad(bool finished) { if (finished) ++g_loadsFinished; }

        // Waits for a level load that may be running (or about to start) to finish and the game to tick again.
        bool SettleAfterLoad(double seconds)
        {
            if (!WaitFor(seconds, [] { return !game::IsLoading(); })) return false;
            const auto t = Ticks();
            return WaitFor(seconds, [&] { return Ticks() > t + 5; });
        }

        // Runs `fn` on the game thread (in the next engine tick) and waits for it. False if the game didn't tick.
        bool OnGameThread(std::function<void()> fn, double timeout = 5.0)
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
        std::string WaitPlayerReady(double timeout = 30.0)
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

        using Classes::ATdPlayerController;
        using Classes::ATdPlayerPawn;

        // The player, for checks: both or a problem text.
        template<class F>
        std::string WithPlayer(F &&f)
        {
            ATdPlayerPawn *pawn = game::Pawn();
            ATdPlayerController *pc = game::Controller();
            if (!pawn || !pc) return "no player to check";
            return f(pawn, pc);
        }

        std::string Expect(bool ok, const char *what) { return ok ? std::string() : std::string(what); }

        float Distance(const Classes::FVector &a, const Classes::FVector &b)
        {
            const float dx = a.X - b.X, dy = a.Y - b.Y, dz = a.Z - b.Z;
            return std::sqrt(dx * dx + dy * dy + dz * dz);
        }

        Classes::FVector g_savedAt{}; // Where Save State was taken (Load State must come back to it)

        // What a module must do to the game, beyond not breaking anything. Each part optional:
        //   setup     game thread, before it is switched on / triggered
        //   whileOn   game thread, half way through (actions: after the trigger)
        //   afterOff  game thread, after it is switched off again
        struct Expectation
        {
            std::function<void()> setup;
            std::function<std::string()> whileOn, afterOff;
        };

        // A value a mod shares (mirage.share), as a number
        int SharedInt(const char *mod, const char *key)
        {
            char v[32]{};
            mirage::mods::game_api::ShareGet(mod, key, v, sizeof v);
            return std::atoi(v);
        }

        Expectation ExpectationFor(Module &m)
        {
            const std::string &name = m.Name();
            if (name == "God Mode")
                return {
                    {},
                    []
                    {
                        return WithPlayer([](ATdPlayerPawn *p, ATdPlayerController *c)
                        {
                            return Expect(c->bGodMode && p->Health == p->MaxHealth,
                                          "bGodMode not set or health not full");
                        });
                    },
                    []
                    {
                        return WithPlayer([](ATdPlayerPawn *, ATdPlayerController *c)
                        {
                            return Expect(!c->bGodMode, "bGodMode still set after switching off");
                        });
                    }
                };
            if (name == "No Clip")
                return {
                    {},
                    []
                    {
                        return WithPlayer([](ATdPlayerPawn *p, ATdPlayerController *)
                        {
                            return Expect(!p->bCollideWorld && p->Physics == Classes::EPhysics::PHYS_None,
                                          "the player still collides or has physics");
                        });
                    },
                    []
                    {
                        return WithPlayer([](ATdPlayerPawn *p, ATdPlayerController *)
                        {
                            return Expect(p->bCollideWorld, "collision not back on after switching off");
                        });
                    }
                };
            if (name == "Flight")
                return {
                    {},
                    []
                    {
                        return WithPlayer([](ATdPlayerPawn *p, ATdPlayerController *)
                        {
                            return Expect(p->Physics == Classes::EPhysics::PHYS_None, "the player still has physics");
                        });
                    },
                    []
                    {
                        return WithPlayer([](ATdPlayerPawn *p, ATdPlayerController *)
                        {
                            return Expect(p->Physics != Classes::EPhysics::PHYS_None,
                                          "physics not back after switching off");
                        });
                    }
                };
            if (name == "Game Speed")
            {
                auto *slider = dynamic_cast<ctl::Slider *>(m.FindSetting("Multiplier"));
                return {
                    [slider] { if (slider) slider->Set(0.5f); },
                    []
                    {
                        auto *w = game::World();
                        return Expect(w && std::fabs(w->TimeDilation - 0.5f) < 0.01f,
                                      "TimeDilation is not the multiplier (0.5)");
                    },
                    []
                    {
                        auto *w = game::World();
                        return Expect(w && std::fabs(w->TimeDilation - 1.f) < 0.01f, "TimeDilation not back to 1");
                    }
                };
            }
            if (name == "Info Lines")
            {
                // A native first-party mod (mods/mirage-menu): what it drew comes from what it shares (status.*), a line
                // is evaluated by asking it (mirage/info_lines.eval -> eval.*). The built-in example (a profile without a file),
                // never the player's own: it must parse and evaluate without a problem, draw lines with a player in the level,
                // and its values must be the game's (x through fmt).
                static std::string savedProfile;
                static bool savedExpanded = false;
                static int editorFramesBefore = 0;
                static constexpr const char *kTestProfile = "selftest (built-in example)";
                static constexpr const char *kLine = "{x:.0f}|{statename}|{map}";
                const auto text = [](const char *key)
                {
                    char v[512]{};
                    mirage::mods::game_api::ShareGet("mirage-menu", key, v, sizeof v);
                    return std::string(v);
                };
                // The setting is read on the render thread: changed there too.
                return {
                    [&m]
                    {
                        editorFramesBefore = SharedInt("mirage-menu", "status.editor_frames");
                        mirage::mods::Share("info_lines.open_for_test", "1");
                        mirage::mods::Share("info_lines.eval", kLine);
                        hooks::RunOnRenderThread([&m]
                        {
                            if (auto *t = dynamic_cast<ctl::Text *>(m.FindSetting("Profile")))
                            {
                                savedProfile = t->Get();
                                t->Set(kTestProfile);
                            }
                            savedExpanded = m.expanded;
                            m.expanded = true; // Its editor is drawn while the menu is open
                        });
                    },
                    [text]
                    {
                        return WithPlayer([text](ATdPlayerPawn *p, ATdPlayerController *) -> std::string
                        {
                            WaitFor(2.0, [text]
                            {
                                return text("status.profile") == kTestProfile && text("eval.of") == kLine;
                            });
                            if (SharedInt("mirage-menu", "status.frames") == 0) return "it never drew";
                            if (text("status.profile") != kTestProfile) return
                                    "it shows profile '" + text("status.profile") + "', not the test's";
                            if (SharedInt("mirage-menu", "status.errors") != 0) return
                                    "the example has problems: " + text("status.first_error");
                            if (SharedInt("mirage-menu", "status.lines") == 0) return
                                    "the example drew no lines with a player in the level";
                            if (!text("eval.error").empty()) return "evaluating values: " + text("eval.error");
                            const std::string t = text("eval.text");
                            const std::size_t bar = t.find('|');
                            const double x = std::atof(t.substr(0, bar).c_str());
                            if (std::fabs(x - p->Location.X) > 100.0)
                                return "{x} is " + t.substr(0, bar) + ", the player is at X " + std::to_string(
                                           p->Location.X);
                            if (t.find("|?") != std::string::npos || t.empty() || t.back() == '|') return
                                    "a value is missing: '" + t + "'";
                            return std::string();
                        });
                    },
                    [&m]
                    {
                        hooks::RunOnRenderThread([&m]
                        {
                            if (auto *t = dynamic_cast<ctl::Text *>(m.FindSetting("Profile"))) t->Set(savedProfile);
                            m.expanded = savedExpanded;
                        });
                        mirage::mods::Share("info_lines.open_for_test", "");
                        mirage::mods::Share("info_lines.eval", "");
                        if (SharedInt("mirage-menu", "status.editor_frames") == editorFramesBefore)
                            return std::string("its editor was never drawn");
                        return std::string();
                    }
                };
            }
#if MIRAGE_FEATURE_SCRIPT_EDITOR
            if (name == "Script Editor")
            {
                static std::uint64_t framesBefore = 0;
                // A file open, so the window draws the editor widget itself, not only the "open a file" line
                return {
                    []
                    {
                        framesBefore = script_editor::Frames();
                        OnRenderThread([] { script_editor::Open("profile-lua", "main.lua"); });
                    },
                    []
                    {
                        if (script_editor::Frames() == framesBefore) return std::string("its window was never drawn");
                        std::string text;
                        OnRenderThread([&text] { text = script_editor::Text(); });
                        return text.empty() ? std::string("its editor had no file open") : std::string();
                    }
                };
            }
#endif
#if MIRAGE_FEATURE_MOD_MANAGER
            if (name == "Mod Manager")
            {
                // Its window is drawn while the menu is open, and lists every mod found (the first-party ones at least)
                static std::uint64_t framesBefore = 0;
                return {
                    [] { framesBefore = mod_manager::Frames(); },
                    []
                    {
                        if (mod_manager::Frames() == framesBefore) return std::string("its window was never drawn");
                        const std::size_t found = mirage::mods::List().size();
                        if (found == 0) return std::string("no mods found (the first-party ones are always there)");
                        if (mod_manager::Rows() != found)
                            return "it listed " + std::to_string(mod_manager::Rows()) + " mods of " + std::to_string(
                                       found);
                        return std::string();
                    },
                    {}
                };
            }
#endif
            // Save State, Load State, Save States, Refill Reaction Time: mods/mirage-menu (native); what it shares, and the
            // commands the menu hands it (mirage/save_states.*)
            if (name == "Save State")
                return {
                    []
                    {
                        static int n = 0;
                        mirage::mods::Share("save_states.command", std::to_string(++n) + " clear");
                        if (auto *p = game::Pawn()) g_savedAt = p->Location;
                    },
                    [] { return Expect(SharedInt("mirage-menu", "has_save") == 1, "no state was saved"); }, {}
                };
            if (name == "Load State")
                return {
                    []
                    {
                        if (auto *p = game::Pawn())
                        {
                            p->Location.X += 2000.f;
                            p->Velocity = Classes::FVector{};
                        }
                    }, // Move away
                    []
                    {
                        return WithPlayer([](ATdPlayerPawn *p, ATdPlayerController *c)
                        {
                            const float d = Distance(p->Location, g_savedAt);
                            if (d >= 150.f)
                                return "the player is " + std::to_string(static_cast<int>(d)) +
                                       " units from the saved position after loading it";
                            // The controller left in its default state ignores movement and jump input after a load. (The SDK's
                            // GetStateName() always answers None; game::IsInState works.)
                            if (game::IsInState(c, "Dead")) return std::string(
                                "the controller reads as Dead: the state check is broken");
                            return game::IsInState(c, "PlayerWalking")
                                       ? std::string()
                                       : std::string(
                                           "the controller is not in PlayerWalking after loading (no move or jump input)");
                        });
                    },
                    {}
                };
            if (name == "Refill Reaction Time")
                return {
                    [] { if (auto *c = game::Controller()) c->ReactionTimeEnergy = 0.f; },
                    []
                    {
                        return WithPlayer([](ATdPlayerPawn *, ATdPlayerController *c)
                        {
                            return Expect(c->ReactionTimeEnergy >= 99.f, "the reaction time meter was not refilled");
                        });
                    },
                    {}
                };
            if (name == "Save States")
            {
                // In a folder of its own (in the mod's folder), never the player's states. The check reads the file back from
                // disk and puts its state back after moving away: the stored format must bring the player back, walking.
                static std::filesystem::path folder;
                return {
                    []
                    {
                        folder = paths::Dir() / "mods" / "mirage-menu" / "selftest-savestates";
                        std::error_code ec;
                        std::filesystem::remove_all(folder, ec);
                        mirage::mods::Share("save_states.folder", "selftest-savestates");
                        if (auto *p = game::Pawn()) g_savedAt = p->Location;
                    },
                    []
                    {
                        return WithPlayer([](ATdPlayerPawn *p, ATdPlayerController *c) -> std::string
                        {
                            if (SharedInt("mirage-menu", "states") != 1) return "running it did not add one state";
                            char map[64]{};
                            mirage::mods::game_api::ShareGet("mirage-menu", "map", map, sizeof map);
                            const auto file = folder / (std::string(map) + ".json");
                            std::ifstream in(file, std::ios::binary);
                            if (!in) return "no file was written";
                            const json j = jc::parse(std::string{std::istreambuf_iterator<char>(in), {}});
                            const auto &states = jc::items(j, "states");
                            if (states.empty() || !jc::contains(states[0], "state")) return "the file has no states";
                            p->Location.X += 2000.f;
                            p->Velocity = Classes::FVector{};
                            if (!player_state::Apply(states[0]["state"])) return std::string(
                                "putting the stored state back failed");
                            const float d = Distance(p->Location, g_savedAt);
                            if (d >= 150.f)
                                return "the player is " + std::to_string(static_cast<int>(d)) +
                                       " units from the stored position after loading it";
                            return Expect(game::IsInState(c, "PlayerWalking"),
                                          "the controller is not in PlayerWalking after loading");
                        });
                    },
                    []
                    {
                        mirage::mods::Share("save_states.folder", "");
                        std::error_code ec;
                        std::filesystem::remove_all(folder, ec);
                        return std::string();
                    }
                };
            }
            if (name == "Clear Frame")
            {
                // The live engine (not its class default): one walk of the object list, it lives as long as the game
                static Classes::UEngine *engine = nullptr;
                static bool was = false;
                return {
                    []
                    {
                        engine = nullptr;
                        const auto &objects = Classes::UObject::GetGlobalObjects();
                        for (std::size_t i = 0; i < objects.Num() && !engine; ++i)
                        {
                            auto *o = objects.GetByIndex(i);
                            if (o && game::IsA(o, Classes::UGameEngine::StaticClass()) && o->GetName().rfind(
                                    "Default__", 0) != 0)
                                engine = static_cast<Classes::UEngine *>(o);
                        }
                        if (engine) was = engine->bEnableColorClear != 0;
                    },
                    []
                    {
                        return Expect(engine && engine->bEnableColorClear, "the engine's bEnableColorClear is not set");
                    },
                    []
                    {
                        return Expect(engine && (engine->bEnableColorClear != 0) == was,
                                      "bEnableColorClear not put back after switching off");
                    }
                };
            }
            if (name == "FOV")
            {
                auto *slider = dynamic_cast<ctl::Slider *>(m.FindSetting("Degrees"));
                return {
                    [slider] { if (slider) slider->Set(110.f); },
                    []
                    {
                        return WithPlayer([](ATdPlayerPawn *, ATdPlayerController *c)
                        {
                            if (!c->PlayerCamera) return std::string("no player camera");
                            const float fov = c->PlayerCamera->GetFOVAngle(); // What the view is rendered with
                            return std::fabs(fov - 110.f) < 0.5f
                                       ? std::string()
                                       : "the camera renders at " + std::to_string(fov) + " degrees, not 110";
                        });
                    },
                    []
                    {
                        return WithPlayer([](ATdPlayerPawn *, ATdPlayerController *c)
                        {
                            return Expect(c->PlayerCamera && !c->PlayerCamera->bLockedFOV,
                                          "the camera's FOV is still locked");
                        });
                    }
                };
            }
            if (name == "Teleport to Spawn")
            {
                // Moved away and turned a quarter: the teleport must bring both back (the turn is SetRotation, a native-index
                // function the SDK's call never ran)
                static int turnedYaw = 0;
                return {
                    []
                    {
                        if (auto *p = game::Pawn())
                        {
                            p->Location.Z += 600.f;
                            p->Location.X += 300.f;
                            g_savedAt = p->Location;
                        }
                        if (auto *c = game::Controller())
                        {
                            c->Rotation.Yaw += 16384;
                            turnedYaw = static_cast<int>(c->Rotation.Yaw);
                        }
                    },
                    []
                    {
                        return WithPlayer([](ATdPlayerPawn *p, ATdPlayerController *c)
                        {
                            char where[160];
                            std::snprintf(where, sizeof where,
                                          "the player was not moved: at (%.0f, %.0f, %.0f), moved away to (%.0f, %.0f, %.0f)",
                                          p->Location.X, p->Location.Y, p->Location.Z, g_savedAt.X, g_savedAt.Y,
                                          g_savedAt.Z);
                            if (Distance(p->Location, g_savedAt) <= 200.f) return std::string(where);
                            return Expect(static_cast<int>(c->Rotation.Yaw) != turnedYaw,
                                          "the view was not turned to the spawn point (SetRotation)");
                        });
                    },
                    {}
                };
            }
            // Levels and Sublevels are mods/mirage-levels: what they read, from what it shares (refreshed every 60 ticks)
            if (name == "Levels")
                return {
                    {}, []
                    {
                        WaitFor(3.0, [] { return SharedInt("mirage-levels", "game_maps") > 0; });
                        return Expect(
                            SharedInt("mirage-levels", "game_maps") > 0 && SharedInt("mirage-levels", "maps") > 0,
                            "the level list is not the game's (or is empty)");
                    },
                    {}
                };
            if (name == "Sublevels")
                return {
                    {}, []
                    {
                        WaitFor(3.0, [] { return SharedInt("mirage-levels", "sublevels") > 0; });
                        return Expect(SharedInt("mirage-levels", "sublevels") > 0,
                                      "no streaming sublevels listed for this level");
                    },
                    {}
                };
            return {};
        }
#endif

        // ---- Checks around a step -------------------------------------------------------------------------------------------
        // Records the frame/tick counters and the log position when a step starts, and checks them when it ends.
        class Probe
        {
        public:
            explicit Probe(Step &step) : step_(step)
            {
                frames_ = hooks::EndSceneCalls();
#if MIRAGE_GAME
                ticks_ = Ticks();
#endif
                std::vector<logging::Entry> ignored;
                logId_ = logging::CopySince(0, ignored); // Newest id
                start_ = GetTickCount64();
            }

            // `minFrames` frames must have been drawn, the game must have ticked (unless a level load may have stopped it),
            // and nothing may have logged an error. Warnings become notes.
            void Check(unsigned minFrames, bool expectTicks)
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

            // An error the step causes on purpose (a crash it provokes): log lines containing `part` aren't problems
            void Expect(std::string part) { expected_.push_back(std::move(part)); }

            void Problem(std::string text)
            {
                spdlog::error("Self-test: {}: {}", step_.name, text);
                step_.ok = false;
                step_.problems.push_back(std::move(text));
                Publish();
            }

        private:
            Step &step_;
            std::vector<std::string> expected_;
            unsigned frames_ = 0;
            unsigned long long ticks_ = 0;
            std::uint64_t logId_ = 0;
            ULONGLONG start_ = 0;
        };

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

        // ---- Steps ----------------------------------------------------------------------------------------------------------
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

        // Where the level step left the player (a step that needs room around the player goes back there: earlier steps can
        // reach later checkpoints, so a checkpoint restart may be somewhere else)
        Classes::FVector g_levelStart{};
        bool g_haveLevelStart = false;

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

        // The TAS module's "As fast as possible" for the length of a test (its playbacks then run unpaced), put back after.
        class ScopedTasSpeed
        {
        public:
            explicit ScopedTasSpeed(bool fast)
            {
                if (!fast) return;
                modules::ForEach([&](modules::Tab &, Module &m)
                {
                    if (m.Name() == "TAS / Macro") box_ = dynamic_cast<ctl::Checkbox *>(m.FindSetting(
                                                       "As fast as possible"));
                });
                if (!box_) return;
                was_ = box_->Get();
                OnRenderThread([this] { box_->Set(true); });
                WaitTicks(2);
            }

            ~ScopedTasSpeed()
            {
                if (!box_) return;
                OnRenderThread([this] { box_->Set(was_); });
                WaitTicks(2);
            }

            ScopedTasSpeed(const ScopedTasSpeed &) = delete;

            ScopedTasSpeed &operator=(const ScopedTasSpeed &) = delete;

        private:
            ctl::Checkbox *box_ = nullptr;
            bool was_ = false;
        };


        // The collision view's inspector: with the panel open it lists the volumes near the player; facing one of them (the
        // Nearby list's click) must make the look-at report that same volume: as the one looked at, or on the line behind
        // another volume that hides it (the "behind" list). Volumes the player is inside can't be checked that way: up to five
        // are tried, and one has to match.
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

        // What Auto Kickglitch's kick buffer did (mods/mirage-menu shares it: kick_buffer.*)
        struct KickBufferStats
        {
            int held = 0, onWall = 0, late = 0, dropped = 0;
            bool hooked = false;
        };

        KickBufferStats KickBuffer()
        {
            const auto get = [](const char *key)
            {
                char v[32]{};
                mirage::mods::game_api::ShareGet("mirage-menu", key, v, sizeof v);
                return std::atoi(v);
            };
            return {
                get("kick_buffer.held"), get("kick_buffer.on_wall"), get("kick_buffer.late"),
                get("kick_buffer.dropped"),
                get("kick_buffer.hooked") != 0
            };
        }

        // ---- Engine hooks ---------------------------------------------------------------------------------------------------
        Step &BeginEngine(const char *name, Probe *&probe, std::unique_ptr<Probe> &holder)
        {
            Step &s = Begin(name);
            holder = std::make_unique<Probe>(s);
            probe = holder.get();
            return s;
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

        std::atomic<int> g_tickBefore{0}, g_tickAfter{0};
        std::atomic<bool> g_blockTick{false};

        // Before, after and blocking watches on the controller's PlayerTick, an event the engine calls every tick.
        void TestEngineScriptEvents()
        {
            Probe *p;
            std::unique_ptr<Probe> holder;
            Step &s = BeginEngine("Engine script events", p, holder);
            static bool added = false;
            if (!added)
            {
                added = true;
                for (const char *fn: {
                         "Function TdGame.TdPlayerController.PlayerTick", "Function Engine.PlayerController.PlayerTick"
                     })
                {
                    game::OnScriptEvent(fn, [](Classes::UObject *, void *) { ++g_tickBefore; });
                    game::OnScriptEvent(fn, [](Classes::UObject *, void *) { ++g_tickAfter; }, true);
                    game::BlockScriptEvent(fn, [](Classes::UObject *, void *) { return g_blockTick.load(); });
                }
            }
            WaitTicks(10); // Looked up on the next tick
            const int b0 = g_tickBefore, a0 = g_tickAfter;
            WaitTicks(10);
            const int b1 = g_tickBefore, a1 = g_tickAfter;
            if (b1 <= b0) p->Problem("the before-watch on PlayerTick never ran");
            else if (a1 <= a0) p->Problem("the after-watch on PlayerTick never ran");
            else
            {
                g_blockTick = true;
                WaitTicks(2);
                const int b2 = g_tickBefore, a2 = g_tickAfter;
                WaitTicks(5);
                const int b3 = g_tickBefore, a3 = g_tickAfter;
                g_blockTick = false;
                WaitTicks(5);
                const int a4 = g_tickAfter;
                if (b3 <= b2) p->Problem("while blocked, PlayerTick stopped being called at all");
                else if (a3 != a2) p->Problem("blocked, PlayerTick still ran (its after-watch did)");
                else if (a4 <= a3) p->Problem("PlayerTick did not run again after unblocking");
                else s.notes.push_back(
                    "before/after/block all work (" + std::to_string(b1 - b0) + " calls in 10 ticks)");
            }
            p->Check(1, false);
            End(s);
        }

        // "set" on the engine object, read back from the object itself.
        // Mirage step 1: UnrealLib reads the game's script packages inside the game, and Lua runs, without stopping the game
        // (the parse runs on this thread while the game keeps ticking and drawing), within a time and memory budget.
        void TestMirageRuntime()
        {
            constexpr double kMaxSeconds = 20.0;
            constexpr std::int64_t kMaxPeakBytes = 512ll << 20;
            // Still allocated after the release, on a second run (the first keeps one-time setup): counted from the menu's own
            // allocations (runtime/memory.h), so only the menu's other threads add a little noise. A leak repeats every run.
            constexpr std::int64_t kMaxRetainedBytes = 1ll << 20;

            Step &s = Begin("Mirage runtime");
            Probe p(s);
            const mirage::packages::Report pk = mirage::packages::Probe();
            if (!pk.ok)
            {
                p.Problem("UnrealLib: " + pk.error);
            } else
            {
                for (const auto &pkg: pk.packages)
                    s.notes.push_back(
                        pkg.name + ": " + std::to_string(pkg.exports) + " exports, " + std::to_string(pkg.classes) +
                        " classes, " + std::to_string(pkg.functions) + " functions");
                char line[160];
                std::snprintf(line, sizeof line,
                              "UnrealLib: %zu classes, %zu properties in %.2f s, +%.0f MB loaded, +%.1f MB after",
                              pk.classesRead, pk.properties, pk.seconds, static_cast<double>(pk.peakBytes) / 1048576.0,
                              static_cast<double>(pk.retainedBytes) / 1048576.0);
                s.notes.push_back(line);
                if (pk.seconds > kMaxSeconds)
                    p.Problem("reading the script packages took " + std::to_string(pk.seconds) + " s (budget " +
                              std::to_string(kMaxSeconds) + " s)");
                const mirage::packages::Report again = mirage::packages::Probe();
                std::snprintf(line, sizeof line, "second run: %.2f s, +%.0f MB loaded, +%.1f MB after", again.seconds,
                              static_cast<double>(again.peakBytes) / 1048576.0,
                              static_cast<double>(again.retainedBytes) / 1048576.0);
                s.notes.push_back(line);
                const std::int64_t peak = std::max(pk.peakBytes, again.ok ? again.peakBytes : 0);
                if (peak > kMaxPeakBytes)
                    p.Problem("reading the script packages used " + std::to_string(peak >> 20) + " MB (budget " +
                              std::to_string(kMaxPeakBytes >> 20) + " MB)");
                if (!again.ok) p.Problem("UnrealLib, second run: " + again.error);
                else if (again.retainedBytes > kMaxRetainedBytes)
                    p.Problem("a second run left " + std::to_string(again.retainedBytes >> 10) +
                              " KB more allocated after UnrealLib released everything: a leak");
            }

            const mirage::lua::ProbeReport lua = mirage::lua::Probe();
            for (const std::string &problem: lua.problems) p.Problem("Lua: " + problem);
            if (lua.ok)
                s.notes.push_back(
                    std::string(mirage::lua::Version()) + ": " + std::to_string(lua.notes.size()) + " checks passed");

            p.Check(1, true); // The game kept drawing and ticking meanwhile
            End(s);
        }

        // Mirage step 2: the layouts UnrealLib computes from the script packages are the engine's own, for every class, struct,
        // function and state of Core, Engine and TdGame. Every difference goes to mirage\mirage-layouts.txt.
        // Mirage step 2: calls with the engine's own parameter layout, native functions with a native index included (the SDK's
        // IsInState and SetLocation answered garbage: ProcessEvent refuses those, and its bool parameters were 1 byte).
        void TestMirageCalls()
        {
            Step &s = Begin("Mirage calls");
            Probe p(s);
            std::vector<std::string> problems;
            OnGameThread([&]
            {
                auto *pawn = game::Pawn();
                auto *pc = game::Controller();
                if (!pawn || !pc)
                {
                    problems.push_back("no player");
                    return;
                }
                std::string why;
                if (!mirage::call::LayoutChecked(&why))
                {
                    problems.push_back("UFunction layout: " + why);
                    return;
                }
                const auto call = [&](Classes::UObject *o, mirage::call::Params &params, const char *what)
                {
                    std::string error;
                    if (!params.Valid() || !mirage::call::Call(o, params, &error))
                        problems.push_back(std::string(what) + ": " + (params.Valid() ? error : params.Error()));
                };

                // IsInState (native 281), against the state read from the state frame
                for (const char *state: {"PlayerWalking", "Dead"})
                {
                    mirage::call::Params is(pc, "IsInState");
                    is.SetName("TestState", state);
                    is.Set("bTestStateStack", false);
                    call(pc, is, "IsInState");
                    const bool want = game::IsInState(pc, state);
                    if (is.GetBool("ReturnValue") != want)
                        problems.push_back(
                            std::string("IsInState(") + state + ") answered " + (want ? "false" : "true"));
                }

                // SetLocation (native 267): the player really moves
                const Classes::FVector before = pawn->Location;
                Classes::FVector target = before;
                target.Z += 64.f;
                mirage::call::Params at(pawn, "SetLocation");
                at.SetRaw("NewLocation", &target, sizeof target);
                call(pawn, at, "SetLocation");
                const float moved = pawn->Location.Z - before.Z;
                if (!at.GetBool("ReturnValue")) problems.push_back("SetLocation returned false");
                else if (std::fabs(moved - 64.f) > 1.f)
                    problems.push_back(
                        "SetLocation returned true but the player moved " + std::to_string(moved) + " up, not 64");
                pawn->Location = before;

                // SetMove (script, two bools before a bool return value). It returns false for the move the player is already in
                // (`if (NewMove == MovementState) return false;`), true for a change: both answers must come back right.
                const auto setMove = [&](Classes::EMovement m)
                {
                    mirage::call::Params move(pawn, "SetMove");
                    move.Set("NewMove", std::uint8_t{static_cast<std::uint8_t>(m)});
                    move.Set("bViaReplication", false);
                    move.Set("bCheckCanDo", false);
                    call(pawn, move, "SetMove");
                    return move.GetBool("ReturnValue");
                };
                using Classes::EMovement;
                if (pawn->MovementState == EMovement::MOVE_Walking && setMove(EMovement::MOVE_Walking))
                    problems.push_back("SetMove(Walking) while walking returned true (the script returns false)");
                if (!setMove(EMovement::MOVE_Crouch)) problems.push_back("SetMove(Crouch) returned false");
                else if (pawn->MovementState != EMovement::MOVE_Crouch) problems.push_back(
                    "SetMove(Crouch) did not crouch");
                if (!setMove(EMovement::MOVE_Walking)) problems.push_back(
                    "SetMove(Walking) after crouching returned false");
                else if (pawn->MovementState != EMovement::MOVE_Walking) problems.push_back(
                    "SetMove(Walking) did not walk");

                // Wrong types are refused, not written
                mirage::call::Params wrong(pc, "IsInState");
                if (wrong.Set("TestState", 1.f)) problems.push_back("a float was accepted for a name parameter");
                if (wrong.Set("NoSuchParameter", true)) problems.push_back("an unknown parameter was accepted");
                if (!problems.empty()) return;
                s.notes.push_back("IsInState, SetLocation (native) and SetMove (script) answered like the engine");
            }, 10.0);
            for (const auto &problem: problems) p.Problem(problem);
            WaitGrounded();
            p.Check(1, true);
            End(s);
        }

        void TestMirageLayouts()
        {
            Step &s = Begin("Mirage layouts");
            Probe p(s);
            // Every package the SDK covers. The native-only ones have no .u file: Compute skips what it can't find
            const std::vector<std::string> &packages = mirage::layout::SdkPackages();
            std::vector<std::string> scripts;
            for (const auto &name: packages)
                if (std::filesystem::exists(mirage::packages::CookedDir() / (name + ".u"))) scripts.push_back(name);

            mirage::layout::Layouts live;
            const clk::Ticks t0 = clk::Now();
            if (!OnGameThread([&] { live = mirage::layout::Live(packages); }, 30.0)) p.Problem(
                "reading the live layouts timed out");
            const double liveSeconds = clk::SecondsSince(t0);
            const clk::Ticks t1 = clk::Now();
            const mirage::layout::Computed computed = mirage::layout::Compute(mirage::packages::CookedDir(), scripts);
            const double computeSeconds = clk::SecondsSince(t1);
            if (!computed.error.empty()) p.Problem("UnrealLib: " + computed.error);

            const mirage::layout::Report r = mirage::layout::Compare(live, computed.layouts);
            char line[200];
            std::snprintf(line, sizeof line,
                          "%zu live (%.2f s), %zu computed (%.2f s); %zu compared: %zu match; properties %zu of %zu",
                          live.size(), liveSeconds, computed.layouts.size(), computeSeconds, r.structs,
                          r.structsMatching,
                          r.propertiesMatching, r.properties);
            s.notes.push_back(line);
            if (r.onlyLive || r.onlyComputed)
                s.notes.push_back(
                    std::to_string(r.onlyLive) + " only in the engine, " + std::to_string(r.onlyComputed) +
                    " only computed");
            for (const auto &[cause, n]: r.byCause) s.notes.push_back("  " + std::to_string(n) + "x " + cause);

            // Everything into a file, to read the differences one by one
            const std::filesystem::path file = paths::Dir() / "mirage-layouts.txt";
            {
                std::ofstream out(file, std::ios::trunc);
                out << line << "\n\n";
                for (const auto &[cause, n]: r.byCause) out << n << "  " << cause << "\n";
                out << "\n";
                for (const auto &m: r.mismatches) out << m.path << ": " << m.what << "\n";
                out << "\nOnly in the engine:\n";
                for (const auto &path: r.onlyLivePaths) out << "  " << path << "\n";
                out << "Only computed:\n";
                for (const auto &path: r.onlyComputedPaths) out << "  " << path << "\n";
                // Both sides of the structs named in MIRAGE_LAYOUT_DETAIL (comma separated paths), property by property
                out << "\n";
                char *detail = nullptr;
                std::size_t len = 0;
                if (_dupenv_s(&detail, &len, "MIRAGE_LAYOUT_DETAIL") == 0 && detail)
                {
                    std::string list = detail;
                    std::free(detail);
                    std::size_t start = 0;
                    while (start <= list.size())
                    {
                        const std::size_t comma = list.find(',', start);
                        const std::string path = list.substr(
                            start, comma == std::string::npos ? std::string::npos : comma - start);
                        start = comma == std::string::npos ? list.size() + 1 : comma + 1;
                        const mirage::layout::Layouts *const sides[] = {&live, &computed.layouts};
                        for (const auto *side: sides)
                        {
                            const auto it = side->find(path);
                            out << (side == &live ? "live     " : "computed ") << path;
                            if (it == side->end())
                            {
                                out << ": none\n";
                                continue;
                            }
                            char head[96];
                            std::snprintf(head, sizeof head, " (%s, size %#x, align %u, super %s)\n",
                                          it->second.kind.c_str(),
                                          it->second.size, it->second.alignment, it->second.super.c_str());
                            out << head;
                            for (const auto &prop: it->second.properties)
                            {
                                char row[160];
                                std::snprintf(row, sizeof row, "    %#06x %-10s x%u size %-4u mask %#x  %s %s\n",
                                              prop.offset,
                                              mirage::layout::KindName(prop.kind), prop.arrayDim, prop.elementSize,
                                              prop.boolMask,
                                              prop.name.c_str(), prop.type.c_str());
                                out << row;
                            }
                        }
                    }
                }
            }
            // What only the engine knows (intrinsic classes, native-only packages): the SDK generator's second input
            {
                mirage::layout::Layouts onlyLive;
                for (const auto &[path, l]: live)
                    if (!computed.layouts.count(path)) onlyLive.emplace(path, l);
                std::ofstream(paths::Dir() / "mirage-live-layouts.json", std::ios::trunc) << mirage::layout::ToJson(
                    onlyLive);
                s.notes.push_back(
                    std::to_string(onlyLive.size()) + " engine-only layouts saved to mirage-live-layouts.json");
            }
            // The generated SDK's checks the compiler can't make (each bool's bit in its dword; offsets and sizes are
            // static_asserts): its bitfields as MSVC packs them, against the masks the engine uses
            {
                std::string first;
                if (const int failures = Classes::detail::CheckLayouts(&first))
                    p.Problem(
                        "the SDK has " + std::to_string(failures) + " bool bits where the engine doesn't (first: " +
                        first + ")");
                else
                    s.notes.push_back("SDK bitfields match the engine");
            }
            if (!r.mismatches.empty())
                p.Problem(std::to_string(r.mismatches.size()) + " structs differ from the engine (first: " +
                          r.mismatches[0].path + ": " + r.mismatches[0].what + "); all in " + file.string());
            if (r.structs == 0) p.Problem("nothing was compared");

            p.Check(1, true);
            End(s);
        }

        void TestEngineConsole()
        {
            Probe *p;
            std::unique_ptr<Probe> holder;
            Step &s = BeginEngine("Engine console", p, holder);
            Classes::UEngine *engine = nullptr;
            bool was = false, now = false, ran = false;
            OnGameThread([&]
            {
                const auto &objects = Classes::UObject::GetGlobalObjects();
                for (std::size_t i = 0; i < objects.Num() && !engine; ++i)
                {
                    auto *o = objects.GetByIndex(i);
                    if (o && game::IsA(o, Classes::UGameEngine::StaticClass()) && o->GetName().rfind("Default__", 0) !=
                        0)
                        engine = static_cast<Classes::UEngine *>(o);
                }
                if (!engine) return;
                was = engine->bEnableColorClear != 0;
                ran = game::ConsoleCommand(std::string("set Engine bEnableColorClear ") + (was ? "false" : "true"));
            });
            WaitTicks(2);
            if (engine) OnGameThread([&] { now = engine->bEnableColorClear != 0; });
            if (!engine) p->Problem("no engine object");
            else if (!ran) p->Problem("ConsoleCommand had no controller to run it");
            else if (now == was) p->Problem("\"set Engine bEnableColorClear\" did not change the engine");
            else s.notes.push_back("set changed bEnableColorClear");
            if (engine) OnGameThread([&]
            {
                game::ConsoleCommand(std::string("set Engine bEnableColorClear ") + (was ? "true" : "false"));
            });
            WaitTicks(2);
            p->Check(1, false);
            End(s);
        }

        std::atomic<int> g_deathBefore{0}, g_deathAfter{0};

        // Kills the player: the death hooks must see it, and the game must bring the player back (checkpoint restart).
        void TestEngineDeath()
        {
            Probe *p;
            std::unique_ptr<Probe> holder;
            Step &s = BeginEngine("Engine death hook", p, holder);
            static bool added = false;
            if (!added)
            {
                added = true;
                game::OnPlayerDeath([](bool after) { ++(after ? g_deathAfter : g_deathBefore); });
            }
            if (!game::DeathHooked())
            {
                p->Problem("the death functions are not hooked");
                p->Check(1, false);
                End(s);
                return;
            }
            if (Module *god = modules::Find("God Mode")) OnRenderThread([god] { god->SetEnabled(false); });
            WaitTicks(2);
            const int before = g_deathBefore, after = g_deathAfter;
            const void *pawnBefore = nullptr;
            std::string nameBefore;
            // Objects are named uniquely (TdPlayerPawn_N): the new pawn may get the old one's memory
            OnGameThread([&]
            {
                auto *pawn = game::Pawn();
                auto *pc = game::Controller();
                if (!pawn || !pc) return;
                pawnBefore = pawn;
                nameBefore = pawn->GetName();
                Classes::FTraceHitInfo hit{};
                pawn->TakeDamage(pawn->Health + 10000, nullptr, pawn->Location, Classes::FVector{},
                                 Classes::UTdDmgType_Fell::StaticClass(), hit, nullptr);
            });
            if (!WaitFor(10.0, [&] { return g_deathBefore > before; }))
            {
                std::string state = "no player";
                OnGameThread([&]
                {
                    if (auto *pawn = game::Pawn())
                        state = "health " + std::to_string(pawn->Health) + ", physics " + std::to_string(
                                    static_cast<int>(pawn->Physics.GetValue())) +
                                ", move " + std::to_string(static_cast<int>(pawn->MovementState.GetValue())) +
                                (pawn == pawnBefore ? ", same pawn" : ", another pawn");
                }, 2.0);
                p->Problem("no death seen by the hook within 10 s (" + state + ")");
            } else
            {
                if (!WaitFor(10.0, [&] { return g_deathAfter > after; })) p->Problem("the after-death call never came");
                // Back in the game: a new pawn, alive and movable
                const bool back = WaitFor(60.0, [&]
                {
                    bool ok = false;
                    OnGameThread([&]
                    {
                        auto *pw = game::Pawn();
                        ok = pw && pw->GetName() != nameBefore && pw->Health > 0;
                    }, 1.0);
                    return ok;
                });
                // Walking again, with no cutscene or input hold. Not PlayerNotReady(): the engine leaves the controller's
                // bFrozen (set while dead; it only gates "fire to respawn") after the game's own checkpoint restart.
                bool walking = false, frozen = false;
                if (back)
                    walking = WaitFor(30.0, [&]
                    {
                        OnGameThread([&]
                        {
                            auto *pc = game::Controller();
                            walking = pc && game::Pawn() && game::IsInState(pc, "PlayerWalking") &&
                                      !pc->bCinematicMode && !pc->bIgnoreMoveInput;
                            frozen = pc && pc->bFrozen;
                        }, 1.0);
                        return walking;
                    });
                if (!back) p->Problem("the player did not respawn within 60 s");
                else if (!walking) p->Problem("after respawning, the player is not back in PlayerWalking");
                else
                    s.notes.push_back(std::string("death seen before and after, player respawned and walking") +
                                      (frozen ? " (bFrozen left set by the engine)" : ""));
            }
            p->Check(1, false);
            End(s);
        }

        // The game's TdInput.ini (SetBind saves it): kept as it was before the test and written back after.
        std::filesystem::path TdInputIni()
        {
            wchar_t docs[MAX_PATH]{};
            if (FAILED(SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, 0, docs))) return {};
            return std::filesystem::path(docs) / L"EA Games" / L"Mirror's Edge" / L"TdGame" / L"Config" /
                   L"TdInput.ini";
        }

        // Collision View is a native first-party mod (mods/mirage-collision): what it sees comes from what it shares (JSON).
        json CollisionShared(const char *key)
        {
            std::string v(1 << 16, '\0');
            const uint32_t n = mirage::mods::game_api::ShareGet("mirage-collision", key, v.data(),
                                                                static_cast<uint32_t>(v.size()));
            v.resize(std::min<std::size_t>(n, v.size() - 1));
            const json j = jc::parse(v);
            return j.is_object() ? j : jc::new_object();
        }

        // Turns the player's view toward a point (what the panel's Nearby click does)
        void FaceTowards(float x, float y, float z)
        {
            OnGameThread([x, y, z]
            {
                auto *pc = game::Controller();
                const rmath::Camera cam = game::GetCamera();
                if (!pc || !cam.valid) return;
                const float dx = x - cam.pos.x, dy = y - cam.pos.y, dz = z - cam.pos.z;
                const float flat = std::sqrt(dx * dx + dy * dy);
                constexpr float kUnits = 65536.f / (2.f * 3.14159265f);
                pc->Rotation.Yaw = static_cast<int>(std::atan2(dy, dx) * kUnits) & 0xFFFF;
                pc->Rotation.Pitch = static_cast<int>(std::atan2(dz, flat) * kUnits) & 0xFFFF;
            });
        }

        // Whether a mod is loaded (false: switched off in the mod manager, left out, or not installed)
        bool ModLoaded(const std::string &id)
        {
            for (const auto &m: mirage::mods::List())
                if (m.id == id) return m.loaded;
            return false;
        }

        void TestCollisionInspect()
        {
            Step &s = Begin("Collision view inspect");
            Probe p(s);
            Module *view = modules::Find("Collision View");
            auto *inspect = view ? dynamic_cast<ctl::Checkbox *>(view->FindSetting("Inspect")) : nullptr;
            if (!view || !inspect)
            {
                if (!ModLoaded("mirage-collision")) s.notes.push_back(
                    "left out: mirage-collision isn't loaded (switched off in the mod manager?)");
                else p.Problem("the Collision View module or its Inspect section was not found");
                End(s);
                return;
            }
            auto *labels = dynamic_cast<ctl::Checkbox *>(view->FindSetting("Labels")); // Drawn meanwhile (on screen)
            const bool labelsWas = labels && labels->Get();
            const bool enabledWas = view->Enabled(), expandedWas = view->expanded, inspectWas = inspect->Get();
            unsigned yawWas = 0, pitchWas = 0;
            OnGameThread([&]
            {
                if (auto *pc = game::Controller())
                {
                    yawWas = pc->Rotation.Yaw;
                    pitchWas = pc->Rotation.Pitch;
                }
            });
            game::SetCameraTracking(true);
            OnRenderThread([&]
            {
                view->expanded = true;
                inspect->Set(true);
                if (labels) labels->Set(true);
                if (!view->Enabled()) view->SetEnabled(true);
            });

            json nearby = jc::new_array();
            WaitFor(10.0, [&]
            {
                nearby = jc::value(CollisionShared("inspect"), "nearby", jc::new_array());
                return !nearby.empty();
            });
            if (nearby.empty()) p.Problem("no volumes listed near the player");
            int tried = 0, matched = 0;
            for (const auto &n: jc::items(nearby))
            {
                if (tried >= 5 || g_aborted) break;
                const std::string name = jc::value(n, "name", std::string());
                const float distance = jc::value(n, "distance", 0.f);
                if (distance <= 0.f || name.empty()) continue; // Inside it: the view ray starts in it
                ++tried;
                FaceTowards(jc::value(n, "x", 0.f), jc::value(n, "y", 0.f), jc::value(n, "z", 0.f));
                WaitTicks(45); // The mod shares twice a second
                const json look = jc::value(CollisionShared("inspect"), "look", jc::new_object());
                const bool valid = jc::value(look, "valid", false);
                const std::string lookName = jc::value(look, "name", std::string());
                bool behindIt = false;
                std::string behind;
                for (const auto &b: jc::items(look, "behind"))
                {
                    const std::string bn = jc::value(b, "name", std::string());
                    behindIt |= valid && bn == name;
                    behind += " " + bn + "@" + std::to_string(static_cast<int>(jc::value(b, "at", 0.f)));
                }
                const bool front = valid && lookName == name;
                const bool ok = front || behindIt;
                matched += ok ? 1 : 0;
                const std::string what = front
                                             ? "looked at it"
                                             : behindIt
                                                   ? "on the line behind " + lookName
                                                   : valid
                                                         ? "looked at " + lookName
                                                         : "looked at nothing";
                char note[200];
                std::snprintf(note, sizeof note, "faced %s (center %.0f away): %s, hit %.0f away", name.c_str(),
                              distance,
                              what.c_str(), jc::value(look, "distance", 0.f));
                s.notes.push_back(note);
                if (!behind.empty()) s.notes.push_back("  also on the line:" + behind);
                if (ok) break;
            }
            s.notes.push_back(std::to_string(nearby.size()) + " volumes listed nearby");
            if (!nearby.empty() && tried == 0) p.Problem(
                "the player is inside every volume listed nearby: nothing to face");
            if (tried > 0 && matched == 0) p.Problem("facing a nearby volume never made the look-at report it");

            OnGameThread([&]
            {
                if (auto *pc = game::Controller())
                {
                    pc->Rotation.Yaw = yawWas;
                    pc->Rotation.Pitch = pitchWas;
                }
            });
            OnRenderThread([&]
            {
                if (labels) labels->Set(labelsWas);
                inspect->Set(inspectWas);
                view->expanded = expandedWas;
                view->SetEnabled(enabledWas);
            });
            WaitTicks(5);
            p.Check(1, true);
            End(s);
        }

        // Static geometry in the collision view: the level is read (a slice per tick), real collision comes out of it (not only
        // bounding boxes), something is drawn near the player, and the game thread never pays for it in one go.
        void TestCollisionStatic()
        {
            Step &s = Begin("Collision view static geometry");
            Probe p(s);
            Module *view = modules::Find("Collision View");
            auto *on = view ? dynamic_cast<ctl::Checkbox *>(view->FindSetting("Show static geometry")) : nullptr;
            auto *other = view ? dynamic_cast<ctl::Checkbox *>(view->FindSetting("Static: other")) : nullptr;
            if (!view || !on || !other)
            {
                if (!ModLoaded("mirage-collision")) s.notes.push_back(
                    "left out: mirage-collision isn't loaded (switched off in the mod manager?)");
                else p.Problem("the Collision View module or its static geometry settings were not found");
                End(s);
                return;
            }
            const bool enabledWas = view->Enabled(), onWas = on->Get(), otherWas = other->Get();
            OnRenderThread([&]
            {
                on->Set(true);
                other->Set(true);
                if (!view->Enabled()) view->SetEnabled(true);
            });

            json info;
            const bool read = WaitFor(30.0, [&]
            {
                info = CollisionShared("static");
                return !jc::value(info, "map", std::string()).empty() && !jc::value(info, "scanning", true) &&
                       jc::value(info, "meshes", 0) > 0;
            });
            WaitFor(5.0, [&]
            {
                info = CollisionShared("static");
                return jc::value(info, "vertices", 0) > 0;
            });
            WaitTicks(120); // The steady state: the level read, the drawing kept up to date
            info = CollisionShared("static");
            std::size_t found = 0, drawn = 0;
            std::string per;
            const json foundList = jc::value(info, "found", jc::new_array()), drawnList = jc::value(
                info, "drawn", jc::new_array());
            for (std::size_t c = 0; c < foundList.size() && c < drawnList.size(); ++c)
            {
                found += foundList[c].as<std::size_t>();
                drawn += drawnList[c].as<std::size_t>();
                per += std::string(per.empty() ? "" : ", ") + std::to_string(drawnList[c].as<std::size_t>()) + "/" +
                        std::to_string(foundList[c].as<std::size_t>());
            }
            const double tickMax = jc::value(info, "tick_max_ms", 0.0), tickAvg = jc::value(info, "tick_ms", 0.0);
            char note[240];
            std::snprintf(note, sizeof note,
                          "%s: %d meshes with simple collision, %zu placed; drawn/found per kind: %s",
                          jc::value(info, "map", std::string()).c_str(), jc::value(info, "meshes", 0), found,
                          per.c_str());
            s.notes.push_back(note);
            std::snprintf(note, sizeof note,
                          "%d k vertices built in %.1f ms (worker); game thread %.3f ms a tick on average, "
                          "slowest %.1f ms%s", jc::value(info, "vertices", 0) / 1000, jc::value(info, "build_ms", 0.0),
                          tickAvg, tickMax,
                          jc::value(info, "budget_hit", false) ? "; vertex limit hit" : "");
            s.notes.push_back(note);
            if (!read) p.Problem("the level was never read");
            else if (jc::value(info, "meshes", 0) == 0) p.Problem(
                "no mesh had simple collision we could read (only bounding boxes)");
            if (read && drawn == 0) p.Problem("nothing drawn near the player");
            if (tickMax > 4.0) p.Problem("a game thread tick took " + std::to_string(tickMax) + " ms");
            if (tickAvg > 0.5) p.Problem("the game thread spends " + std::to_string(tickAvg) + " ms a tick on it");

            OnRenderThread([&]
            {
                on->Set(onWas);
                other->Set(otherWas);
                view->SetEnabled(enabledWas);
            });
            WaitTicks(5);
            p.Check(1, true);
            End(s);
        }

        // The speedrun timer (mods/memenu-speedrun, a native first-party mod) against the game, through what it shares
        // (memenu-speedrun/run.*) and the commands the menu hands it (mirage/speedrun.command):
        //   1. the game's level completed event (the auto split) is hooked
        //   2. reloading the level starts an individual level run (auto start)
        //   3. a second reload while it runs (auto reset off) is not counted: real time grows, load removed time doesn't
        //   4. a manual split finishes it (one segment) and sets a personal best; undo takes it back
        // The level's record file is put back the way it was.
        namespace speedrun_test
        {
            std::string Get(const char *key)
            {
                char v[256]{};
                mirage::mods::game_api::ShareGet("memenu-speedrun", key, v, sizeof v);
                return v;
            }

            double Num(const char *key) { return std::atof(Get(key).c_str()); }

            void Command(const char *what)
            {
                static int n = 0;
                mirage::mods::Share("speedrun.command", std::to_string(++n) + " " + what);
            }
        }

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

        bool Selected(const Module &m)
        {
            // The developer tools themselves: switching them would close the Test window (or developer mode) under the run
            if (m.Name() == devmode::kModuleName || m.Name() == "Test") return false;
            if (!g_options.only.empty() && !g_options.only.count(m.Name())) return false;
            return !g_options.skip.count(m.Name());
        }

        const sched::EntryView *FindEntry(const std::vector<sched::EntryView> &entries, const std::string &name)
        {
            for (const auto &e: entries) if (e.name == name) return &e;
            return nullptr;
        }

        // Modules that draw on the screen every frame while on (a HUD, a counter): with the menu closed, the frame must have more
        // in it while they are on than before, and no more after they are switched off.
        const std::set<std::string> kDrawsHud = {
            "Crosshair", "Show FPS", "Watermark", "Speedometer", "Input Overlay", "Kickglitch Helper",
            "Speedrun Timer"
        };

        // What the menu draws with its window closed (the modules' HUDs), a few frames after a change.
        unsigned HudVertices()
        {
            hooks::DescribeDrawLists(true);
            OnRenderThread([] { gui::visible = false; });
            // Until the count settles: in fast mode a few ticks can pass before the next frame is drawn, and the frame drawn
            // just before a module switched off still holds what it drew (a HUD that changes every frame, like the speedometer's
            // digits, never settles: then the last count)
            WaitTicks(3);
            unsigned last = hooks::MenuVertices();
            for (int i = 0; i < 20; ++i)
            {
                WaitTicks(3);
                const unsigned now = hooks::MenuVertices();
                if (now == last) break;
                last = now;
            }
            return last;
        }

#if MIRAGE_GAME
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

        // Mirage step 6: UnrealScript function hooks (runtime/engine/fhooks.h). The offsets they need are found (UFunction::Func,
        // the frame's Locals); a script function called through ProcessEvent (CheckMaxEffectDistance, whose answer depends on
        // its parameters) runs hooks in priority order, sees and changes its parameters, can be replaced; a script function
        // called from script every tick (UpdateMomentumStats) is caught too; removing the hooks puts the function back.
        void TestMirageFunctionHooks()
        {
            Step &s = Begin("Mirage function hooks");
            Probe p(s);
            namespace mh = mirage::hooks;
            struct Seen
            {
                std::vector<std::string> order;
                float cull = -1.f, z = 0.f;
                bool after = false, afterResult = false;
                int momentumCalls = 0;
                float momentumDelta = 0.f;
                Classes::UObject *momentumObject = nullptr;
            } seen;
            const char *kCheck = "Engine.Actor.CheckMaxEffectDistance";
            const auto checkOnce = [&](bool &answer, std::string &error)
            {
                auto *pc = game::Controller();
                auto *pawn = game::Pawn();
                if (!pc || !pawn)
                {
                    error = "no player";
                    return false;
                }
                mirage::call::Params params(pawn, "CheckMaxEffectDistance");
                params.Set("P", static_cast<Classes::UObject *>(pc));
                Classes::FVector at = pc->ViewTarget ? pc->ViewTarget->Location : pawn->Location;
                params.SetRaw("SpawnLocation", &at, sizeof at);
                params.Set("CullDistance", 0.f);
                if (!mirage::call::Call(pawn, params, &error)) return false;
                answer = params.GetBool("ReturnValue");
                return true;
            };

            std::string why;
            // First-party mods keep hooks of their own (Speedrun Timer, Keep Key Bindings, the kick tools): only ours count
            const auto before = mh::GetStats();
            std::vector<int> ids;
            OnGameThread([&]
            {
                if (!mh::Ready(&why)) return;
                std::string error;
                // Two before hooks: priority 20 first. The second moves the spawn point far away and sets a cull distance, so
                // the function answers false where it would answer true
                ids.push_back(mh::Add(kCheck, mh::When::Before, 10, [](void *u, mh::Call &c)
                {
                    auto &sn = *static_cast<Seen *>(u);
                    sn.order.push_back("low");
                    sn.cull = mirage::reflect::GetFloat(c.Param("CullDistance"));
                    const auto z = c.Param("SpawnLocation.Z");
                    mirage::reflect::SetFloat(z, mirage::reflect::GetFloat(z) + 100000.f);
                    sn.z = mirage::reflect::GetFloat(z);
                    mirage::reflect::SetFloat(c.Param("CullDistance"), 1.f);
                }, &seen, &error));
                ids.push_back(mh::Add(kCheck, mh::When::Before, 20, [](void *u, mh::Call &)
                                      {
                                          static_cast<Seen *>(u)->order.push_back("high");
                                      },
                                      &seen, &error));
                ids.push_back(mh::Add(kCheck, mh::When::After, 0, [](void *u, mh::Call &c)
                {
                    auto &sn = *static_cast<Seen *>(u);
                    sn.after = true;
                    sn.afterResult = mirage::reflect::GetInt(c.Param("ReturnValue")) != 0;
                }, &seen, &error));
                ids.push_back(mh::Add("TdGame.TdPlayerController.UpdateMomentumStats", mh::When::Before, 0,
                                      [](void *u, mh::Call &c)
                                      {
                                          auto &sn = *static_cast<Seen *>(u);
                                          ++sn.momentumCalls;
                                          sn.momentumDelta = mirage::reflect::GetFloat(c.Param("DeltaTime"));
                                          sn.momentumObject = c.object;
                                      }, &seen, &error));
                if (!error.empty()) why = error;
            });
            if (!why.empty())
            {
                p.Problem("hooks: " + why);
            } else
            {
                bool plain = false, hooked = true;
                std::string error;
                // Hooked: the before hooks change its parameters, so it answers false
                OnGameThread([&] { checkOnce(hooked, error); });
                if (!error.empty()) p.Problem("CheckMaxEffectDistance: " + error);
                if (seen.order != std::vector<std::string>{"high", "low"}) p.Problem(
                    "before hooks didn't run high priority first");
                if (seen.cull != 0.f) p.Problem("the hook read CullDistance " + std::to_string(seen.cull) + ", not 0");
                if (!seen.after) p.Problem("the after hook didn't run");
                if (hooked) p.Problem(
                    "changing its parameters didn't change its answer (true with the point 100000 away)");
                if (seen.afterResult != hooked) p.Problem("the after hook saw another return value than the caller");

                // Replace: it answers what the hook says, its own code doesn't run
                int replaceId = 0;
                OnGameThread([&]
                {
                    replaceId = mh::Add(kCheck, mh::When::Replace, 30, [](void *, mh::Call &c)
                    {
                        mirage::reflect::SetInt(c.Param("ReturnValue"), 1);
                    }, nullptr, &error);
                });
                bool replaced = false;
                OnGameThread([&] { checkOnce(replaced, error); });
                if (!replaced) p.Problem("the replace hook's return value didn't reach the caller");

                // Called from script every tick
                WaitTicks(5);
                if (seen.momentumCalls == 0) p.Problem(
                    "UpdateMomentumStats (called from script) never reached its hook");
                else if (seen.momentumDelta <= 0.f || seen.momentumObject != game::Controller())
                    p.Problem(
                        "UpdateMomentumStats's hook saw DeltaTime " + std::to_string(seen.momentumDelta) +
                        " on the wrong object");

                // Removed: the function as it was
                OnGameThread([&]
                {
                    mh::Remove(replaceId);
                    for (int id: ids) mh::Remove(id);
                });
                seen.order.clear();
                OnGameThread([&] { checkOnce(plain, error); });
                if (!seen.order.empty()) p.Problem("hooks still ran after they were removed");
                if (!plain) p.Problem("unhooked, CheckMaxEffectDistance at the view target answered false");
                const auto st = mh::GetStats();
                if (st.functions != before.functions || st.hooks != before.hooks)
                    p.Problem(std::to_string(st.hooks - before.hooks) + " hooks left after removing them");
                s.notes.push_back(std::to_string(st.calls) + " hooked calls, " +
                                  std::to_string(st.calls ? st.microseconds / static_cast<double>(st.calls) : 0.0) +
                                  " us each around the original (native hooks); UpdateMomentumStats seen " +
                                  std::to_string(seen.momentumCalls) + " times");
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

        // A checkpoint restart, waited out: the restart runs on a later tick, so the pawn there now is the old one until a new
        // one (another ObjectId: a new pawn can take the old one's memory) is in and ready. False if none came.
        bool RestartAndWait(double timeout = 30.0)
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

        // Step 5 of the next ten steps (the plan's step 18), the read side and its investigation: the loaded level's Kismet as
        // the engine holds it (runtime/kismet/kismet.h). Every link leads to an op the read found; the read is timed (the target is
        // under 20 ms for a level's whole graph); what cooking kept (the editor's titles) and whether a checkpoint restart keeps
        // the same sequence objects (it decides whether a runtime edit survives one) are noted.
        void TestKismetRead()
        {
            Step &s = Begin("Mirage Kismet (read)");
            Probe p(s);
            namespace ki = mirage::kismet;
            std::vector<ki::Sequence> seqs;
            double ms = 0.0;
            OnGameThread([&]
            {
                const auto start = clk::Now();
                seqs = ki::Read();
                ms = clk::Seconds(clk::Now() - start) * 1000.0;
            }, 10.0);
            if (seqs.empty())
            {
                p.Problem("no sequence was read in the loaded level");
                End(s);
                return;
            }
            std::set<std::string> ops;
            int kinds[6] = {}, links = 0, titled = 0, touch = 0, roots = 0;
            for (const auto &q: seqs)
            {
                roots += q.parent.empty();
                for (const auto &op: q.ops)
                {
                    ops.insert(op.path);
                    ++kinds[static_cast<int>(op.kind)];
                    titled += !op.title.empty();
                    touch += op.cls == "SeqEvent_Touch";
                    for (const auto &o: op.outputs) links += static_cast<int>(o.links.size());
                }
            }
            int dangling = 0;
            std::string firstDangling;
            for (const auto &q: seqs)
                for (const auto &op: q.ops)
                    for (const auto &o: op.outputs)
                        for (const auto &l: o.links)
                            if (!ops.count(l.op))
                            {
                                if (!dangling++) firstDangling = op.path + " -> " + l.op;
                            }
            if (dangling) p.Problem(fmt::format("{} link(s) lead to ops the read didn't find (the first: {})", dangling,
                                                firstDangling));
            s.notes.push_back(fmt::format(
                "{} sequence(s) ({} root) in {:.2f} ms: {} events, {} actions, {} conditions, {} variables, "
                "{} nested sequences; {} output links; {} of {} objects keep the editor's title; {} touch events",
                seqs.size(), roots, ms, kinds[0], kinds[1], kinds[2], kinds[3], kinds[4], links, titled,
                ops.size(), touch));
#ifdef NDEBUG
            constexpr double kReadBudgetMs = 20.0; // The plan's target, for a release build
#else
            constexpr double kReadBudgetMs = 200.0; // Debug runs everything several times slower
#endif
            if (ms > kReadBudgetMs) p.Problem(fmt::format("reading the graph took {:.1f} ms (budget {:.0f})", ms,
                                                          kReadBudgetMs));
            for (const auto &q: seqs)
                for (const auto &op: q.ops)
                    if (op.cls == "SeqEvent_Touch" && !op.outputs.empty() && !op.outputs[0].links.empty())
                    {
                        s.notes.push_back(
                            "e.g. " + op.name + " (originator " + op.originator + ") -> " + op.outputs[0].links[0].op);
                        goto sampled;
                    }
        sampled:
            // The package file read offline (UnrealLib, on this thread): the same ops and the same links as the engine holds
            {
                const auto start = clk::Now();
                std::string why;
                const std::vector<ki::Op> file = ki::ReadPackage("Edge_p", &why);
                const double fileSeconds = clk::SecondsSince(start);
                const auto lower = [](std::string x)
                {
                    std::transform(x.begin(), x.end(), x.begin(), [](unsigned char c)
                    {
                        return static_cast<char>(std::tolower(c));
                    });
                    return x;
                };
                const auto linksOf = [&](const ki::Op &op)
                {
                    std::vector<std::string> v;
                    for (std::size_t o = 0; o < op.outputs.size(); ++o)
                        for (const auto &l: op.outputs[o].links) v.push_back(
                            fmt::format("{}>{}[{}]", o, lower(l.op), l.input));
                    std::sort(v.begin(), v.end());
                    return v;
                };
                // Edge_p's own objects in memory: its sequences (the root one is no other's op) and their ops, without the
                // streamed sublevels' root sequences, which the engine nests into the level's root at load
                std::map<std::string, const ki::Op *> inMemory;
                std::vector<ki::Op> rootOps;
                rootOps.reserve(seqs.size());
                int nestedAtLoad = 0;
                for (const auto &q: seqs)
                    if (q.level == "Edge_p")
                    {
                        if (q.parent.empty())
                        {
                            ki::Op root;
                            root.path = q.path;
                            root.cls = "Sequence";
                            rootOps.push_back(std::move(root));
                            inMemory[lower(q.path)] = &rootOps.back();
                        }
                        for (const auto &op: q.ops)
                        {
                            if (!lower(op.path).starts_with("edge_p."))
                            {
                                ++nestedAtLoad;
                                continue;
                            }
                            inMemory[lower(op.path)] = &op;
                        }
                    }
                int same = 0, onlyFile = 0, linksDiffer = 0, fileLinks = 0;
                std::string firstMissing, firstDiff;
                std::set<std::string> seen;
                for (const auto &op: file)
                {
                    const std::string key = lower(op.path);
                    seen.insert(key);
                    const auto l = linksOf(op);
                    fileLinks += static_cast<int>(l.size());
                    const auto it = inMemory.find(key);
                    if (it == inMemory.end())
                    {
                        if (!onlyFile++) firstMissing = op.path;
                        spdlog::info("Self-test: Kismet only in the package file: {} ({})", op.path, op.cls);
                        continue;
                    }
                    ++same;
                    if (linksOf(*it->second) != l && !linksDiffer++) firstDiff = op.path;
                }
                // Ops a mod's Kismet layer added at load (mission-test's) are the engine's graph but not the file's: by the object
                // names its applied "op <name> (<class>) = <object>" entries give
                std::set<std::string> layerOps;
                OnGameThread([&]
                {
                    for (const auto &e: mirage::kismet_layers::List())
                        if (const auto at = e.what.rfind(" = ");
                            e.problem.empty() && e.what.starts_with("op ") && at != std::string::npos)
                            layerOps.insert(lower(e.what.substr(at + 3)));
                });
                int onlyMemory = 0, fromLayers = 0;
                for (const auto &[key, op]: inMemory)
                    if (!seen.count(key) && layerOps.count(key.substr(key.rfind('.') + 1))) ++fromLayers;
                    else if (!seen.count(key))
                    {
                        ++onlyMemory;
                        spdlog::info("Self-test: Kismet only in memory: {} ({})", op->path, op->cls);
                    }
                s.notes.push_back(fmt::format(
                    "the package file (UnrealLib, {:.1f} s): {} objects, {} links; {} the same in memory, "
                    "{} only in the file{}, {} only in memory (and {} from mods' Kismet layers), {} with other "
                    "links{}", fileSeconds, file.size(), fileLinks, same, onlyFile,
                    onlyFile ? " (" + firstMissing + ")" : "", onlyMemory, fromLayers, linksDiffer,
                    linksDiffer ? " (" + firstDiff + ")" : ""));
                s.notes.push_back(fmt::format(
                    "{} streamed sublevels' root sequences are nested in the level's root at load", nestedAtLoad));
                if (file.empty()) p.Problem("UnrealLib read nothing from Edge_p: " + why);
                else if (onlyFile || onlyMemory || linksDiffer) p.Problem(
                    "the package file and the engine's graph differ");
            }
            // A checkpoint restart: the same sequence objects (an edit survives it) or new ones (an edit is applied again)?
            const auto rootOf = [](const std::vector<ki::Sequence> &v)
            {
                for (const auto &q: v)
                    if (q.parent.empty()) return q.path + " " + std::to_string(q.ops.size());
                return std::string();
            };
            const std::string before = rootOf(seqs);
            void *rootBefore = nullptr;
            OnGameThread([&]
            {
                rootBefore = game::FindObject<Classes::UObject>(("Sequence " + seqs.front().path).c_str());
            });
            if (!RestartAndWait()) p.Problem("no new player came after the checkpoint restart");
            std::vector<ki::Sequence> again;
            void *rootAfter = nullptr;
            OnGameThread([&]
            {
                again = ki::Read();
                rootAfter = game::FindObject<Classes::UObject>(("Sequence " + seqs.front().path).c_str());
            });
            if (!rootBefore) p.Problem("the root sequence wasn't found by its name (object_find) before the restart");
            s.notes.push_back(fmt::format(
                "after a checkpoint restart: {} sequence(s), root \"{}\" -> \"{}\", the same object: {}",
                again.size(), before, rootOf(again), rootBefore && rootBefore == rootAfter ? "yes" : "no"));
            p.Check(1, true);
            End(s);
        }

        // Step 5 of the next ten steps, the plan's Scenario C: tests/mods/kismet-edit takes over a Prologue touch event (its
        // links out removed, one added to a new op of the mod's own SequenceAction class, its Activated in Lua). The player
        // walks into the event's trigger and the Lua runs; a checkpoint restart keeps the edit (the same sequence objects); a
        // hot reload puts the graph back and the reloaded mod edits it again (a new op, the old one gone); the module off
        // (mirage.revert) leaves the graph exactly as it was read before.
        std::string KismetEditShared(const char *key)
        {
            char v[512]{};
            mirage::mods::game_api::ShareGet("kismet-edit", key, v, sizeof v);
            return v;
        }

        // The graph's structure as text (each sequence's ops and every link, sorted): what an edit changes and a revert puts back
        std::string KismetGraph(const std::vector<mirage::kismet::Sequence> &seqs)
        {
            std::vector<std::string> lines;
            for (const auto &q: seqs)
                for (const auto &op: q.ops)
                {
                    lines.push_back(q.path + " has " + op.path + " (" + op.cls + ")");
                    for (std::size_t o = 0; o < op.outputs.size(); ++o)
                        for (const auto &l: op.outputs[o].links)
                            lines.push_back(fmt::format("{}[{}] -> {}[{}]", op.path, o, l.op, l.input));
                }
            std::sort(lines.begin(), lines.end());
            std::string out;
            for (const auto &l: lines) out += l + "\n";
            return out;
        }

        // Where `event`'s Touched output leads now ("" if nowhere; "+" between several)
        std::string KismetTouchedTargets(const std::vector<mirage::kismet::Sequence> &seqs, const std::string &event,
                                         std::string *cls)
        {
            std::map<std::string, std::string> classes;
            for (const auto &q: seqs)
                for (const auto &op: q.ops) classes[op.path] = op.cls;
            for (const auto &q: seqs)
                for (const auto &op: q.ops)
                    if (op.path == event && !op.outputs.empty())
                    {
                        std::string out;
                        for (const auto &l: op.outputs[0].links)
                        {
                            out += (out.empty() ? "" : "+") + l.op;
                            if (cls) *cls = classes[l.op];
                        }
                        return out;
                    }
            return {};
        }

        int KismetCount(const std::vector<mirage::kismet::Sequence> &seqs, const std::string &cls)
        {
            int n = 0;
            for (const auto &q: seqs)
                for (const auto &op: q.ops) n += op.cls == cls;
            return n;
        }

        void TestKismetEdit()
        {
            Step &s = Begin("Mirage Kismet (edit)");
            Probe p(s);
            namespace ki = mirage::kismet;
            Module *m = modules::Find("Kismet edit (Lua)");
            if (!m)
            {
                p.Problem("the Kismet edit (Lua) module is missing (tests/mods/kismet-edit)");
                End(s);
                return;
            }
            const auto read = []
            {
                std::vector<ki::Sequence> v;
                OnGameThread([&] { v = ki::Read(); }, 10.0);
                return v;
            };
            // A player to walk in (frozen is fine: after the read step's checkpoint restart the Prologue holds it a while)
            WaitFor(15.0, []
            {
                bool there = false;
                OnGameThread([&] { there = game::Pawn() && !game::IsLoading(); }, 1.0);
                return there;
            });
            const std::string original = KismetGraph(read());
            const auto firstDifference = [&](const std::string &now)
            {
                std::istringstream a(original), b(now);
                std::string x, y;
                while (true)
                {
                    const bool ha = static_cast<bool>(std::getline(a, x)), hb = static_cast<bool>(std::getline(b, y));
                    if (!ha && !hb) return std::string();
                    if (x != y || ha != hb) return "was \"" + (ha ? x : "") + "\", now \"" + (hb ? y : "") + "\"";
                }
            };
            const auto finish = [&]
            {
                OnRenderThread([m] { m->SetEnabled(false); });
                WaitTicks(5);
                End(s);
            };

            OnRenderThread([m] { m->SetEnabled(true); });
            WaitFor(20.0, [] { return !KismetEditShared("applied").empty() || !KismetEditShared("problem").empty(); });
            if (const std::string why = KismetEditShared("problem");
                !why.empty() || KismetEditShared("applied").empty())
            {
                p.Problem("the mod didn't edit the graph: " + (why.empty() ? std::string("it never said so") : why));
                finish();
                return;
            }
            const std::string event = KismetEditShared("event");
            std::string cls;
            const std::string ping = KismetTouchedTargets(read(), event, &cls);
            s.notes.push_back(fmt::format("{}: {} link(s) out removed, Touched -> {} ({})", event,
                                          KismetEditShared("unlinked"), ping, cls));
            if (ping.empty() || ping.find('+') != std::string::npos || cls != "MirageSeqAct_Ping")
            {
                p.Problem("the event's Touched doesn't lead to one MirageSeqAct_Ping op");
                finish();
                return;
            }

            // Walking in: the player put at the event's trigger, nudged until it touches
            // (Out of it first: a player already inside the trigger, at a checkpoint in it, gets no new touch moving into it)
            int triggerCount = 0;
            Classes::FVector home{}, target{};
            std::string state = "no event, trigger or player";
            OnGameThread([&]
            {
                auto *ev = game::FindObject<Classes::USequenceEvent>(("SeqEvent_Touch " + event).c_str());
                auto *pawn = game::Pawn();
                if (!ev || !ev->Originator || !pawn)
                {
                    state = fmt::format("event {}, its trigger {}, the player {}", ev ? "found" : "not found",
                                        ev && ev->Originator ? "found" : "not found", pawn ? "found" : "not found");
                    return;
                }
                triggerCount = ev->TriggerCount;
                home = pawn->Location;
                target = ev->Originator->Location;
                Classes::FVector above = target;
                above.Z += 600.f;
                const bool out = pawn->SetLocation(above);
                state = fmt::format("{} ({}), enabled {}, fired {}/{}, retrigger delay {:.1f}, lifted out: {}",
                                    ev->Originator->GetName(),
                                    ev->Originator->Class->GetName(), ev->bEnabled ? 1 : 0, ev->TriggerCount,
                                    ev->MaxTriggerCount,
                                    ev->ReTriggerDelay, out ? "yes" : "no");
            });
            WaitTicks(2);
            OnGameThread([&]
            {
                auto *pawn = game::Pawn();
                if (!pawn) return;
                const bool in = pawn->SetLocation(target);
                const float dx = pawn->Location.X - target.X, dy = pawn->Location.Y - target.Y, dz =
                        pawn->Location.Z - target.Z;
                state += fmt::format(", put in: {} ({:.0f} units from its center)", in ? "yes" : "no",
                                     std::sqrt(dx * dx + dy * dy + dz * dz));
            });
            s.notes.push_back("the trigger: " + state);
            int pings = 0;
            const clk::Ticks walkStart = clk::Now();
            for (int i = 0; pings == 0 && clk::SecondsSince(walkStart) < 6.0; ++i)
            {
                WaitTicks(1);
                pings = static_cast<int>(util::ParseFloatOr(KismetEditShared("pings").c_str(), 0.f));
                if (pings == 0 && i % 4 == 3)
                    OnGameThread([&]
                    {
                        if (auto *pawn = game::Pawn())
                        {
                            Classes::FVector at = pawn->Location;
                            at.Z += (i % 8 == 3) ? -1.f : 1.f;
                            pawn->SetLocation(at);
                        }
                    });
            }
            int opPings = -1, activations = -1, fired = -1;
            OnGameThread([&]
            {
                if (auto *op = game::FindObject<Classes::UObject>(("MirageSeqAct_Ping " + ping).c_str()))
                {
                    opPings = mirage::reflect::GetInt(mirage::reflect::Resolve(op->Class, op, "Pings"));
                    activations = static_cast<Classes::USequenceOp *>(op)->ActivateCount;
                }
                if (auto *ev = game::FindObject<Classes::USequenceEvent>(("SeqEvent_Touch " + event).c_str()))
                    fired = ev->TriggerCount - triggerCount;
                // The event as it was: walking in again must fire it (the reloaded mod picks the same one)
                if (auto *ev = game::FindObject<Classes::USequenceEvent>(("SeqEvent_Touch " + event).c_str()))
                    ev->TriggerCount = triggerCount;
                if (auto *pawn = game::Pawn()) pawn->SetLocation(home);
            });
            s.notes.push_back(fmt::format(
                "walking in: the event fired {} time(s), the op activated {} time(s), the Lua Activated ran {} "
                "time(s), the op's Pings is {}", fired, activations, pings, opPings));
            if (pings == 0) p.Problem("walking into the trigger didn't run the mod's Activated");
            else if (opPings != pings) p.Problem(
                fmt::format("the op's Pings is {}, the mod counted {}", opPings, pings));

            // A checkpoint restart: the same sequence objects, so the edit stays
            if (!RestartAndWait()) p.Problem("no new player came after the checkpoint restart");
            const std::string afterRestart = KismetTouchedTargets(read(), event, nullptr);
            s.notes.push_back("after a checkpoint restart, Touched -> " + afterRestart);
            if (afterRestart != ping) p.Problem("a checkpoint restart lost the edit (Touched -> " + afterRestart + ")");

            // A hot reload: the unload puts the graph back, the reloaded mod edits it again with a new op
            std::string reload = "not run";
            OnGameThread([&] { reload = mirage::mods::Reload("kismet-edit"); }, 10.0);
            if (!reload.empty()) p.Problem("the hot reload failed: " + reload);
            std::string again, againCls;
            int pingOps = 0;
            WaitFor(20.0, [&]
            {
                const auto now = read();
                again = KismetTouchedTargets(now, event, &againCls);
                pingOps = KismetCount(now, "MirageSeqAct_Ping");
                return !again.empty() && again != ping && againCls == "MirageSeqAct_Ping";
            });
            s.notes.push_back(fmt::format("after a hot reload, Touched -> {} ({} Ping op(s) in the level)", again,
                                          pingOps));
            if (again == ping || againCls != "MirageSeqAct_Ping") p.Problem(
                "the reloaded mod's edit isn't there (Touched -> " + again + ")");
            if (pingOps != 1) p.Problem(fmt::format(
                "{} Ping ops in the level after the reload: the unload didn't take the old one out", pingOps));

            // Off: mirage.revert() puts everything back
            OnRenderThread([m] { m->SetEnabled(false); });
            std::string diff;
            WaitFor(10.0, [&]
            {
                diff = firstDifference(KismetGraph(read()));
                return diff.empty();
            });
            s.notes.push_back(
                "module off: reverted " + KismetEditShared("reverted") + (
                    diff.empty() ? ", the graph is as it was" : ""));
            if (!diff.empty()) p.Problem("the graph isn't as it was after the revert: " + diff);
            p.Check(1, true);
            End(s);
        }

        // Step 5's data side, firing and the trace: tests/mods/kismet-layer (a content mod) gets a Kismet layer written while
        // the game runs, from names read in the Prologue: a new SeqAct_Log op, a touch event's link moved to it, the event's
        // properties set, and one entry naming nothing (skipped and listed). Applied within a couple of seconds (the file
        // changed); kismet_fire fires the event twice (the op activates twice) and the trace sees both; the file removed, the
        // layer is undone and the graph is as it was.
        void TestKismetLayer()
        {
            Step &s = Begin("Mirage Kismet (layer)");
            Probe p(s);
            namespace ki = mirage::kismet;
            namespace kl = mirage::kismet_layers;
            std::filesystem::path dir;
            for (const auto &m: mirage::mods::List())
                if (m.id == "kismet-layer" && m.loaded) dir = m.dir;
            if (dir.empty())
            {
                p.Problem("the kismet-layer mod isn't loaded (tests/mods/kismet-layer)");
                End(s);
                return;
            }
            const std::filesystem::path file = dir / "kismet" / "edge_p.toml";
            std::error_code ec;
            std::filesystem::remove(file, ec); // One left by a run that stopped halfway
            const auto entries = []
            {
                std::vector<kl::Entry> v;
                OnGameThread([&]
                {
                    for (auto &e: kl::List())
                        if (e.mod == "kismet-layer") v.push_back(e);
                });
                return v;
            };
            WaitFor(5.0, [&] { return entries().empty(); });
            std::vector<ki::Sequence> seqs;
            OnGameThread([&] { seqs = ki::Read(); }, 10.0);
            const std::string original = KismetGraph(seqs);

            // A touch event with a link out and a name only it has, and where that link goes
            std::map<std::string, int> names; // In Edge_p itself: a layer's name means the map's own level's op first
            for (const auto &q: seqs)
                if (q.level == "Edge_p")
                    for (const auto &op: q.ops) ++names[op.name];
            const ki::Op *event = nullptr;
            const ki::Sequence *home = nullptr;
            for (const auto &q: seqs)
                for (const auto &op: q.ops)
                    if (!event && q.level == "Edge_p" && op.cls == "SeqEvent_Touch" && names[op.name] == 1 && !op.
                        outputs.empty() && !op.outputs[0].links.empty())
                    {
                        event = &op;
                        home = &q;
                    }
            if (!event)
            {
                p.Problem("no touch event with a link and a unique name in the Prologue");
                End(s);
                return;
            }
            const ki::Link moved = event->outputs[0].links[0];
            const std::string target = moved.op.substr(moved.op.rfind('.') + 1);
            // The target by the end of its path when its name repeats (the layer's way to say which)
            std::string targetRef = target;
            if (names[target] > 1)
            {
                const std::string parent = moved.op.substr(0, moved.op.rfind('.'));
                targetRef = parent.substr(parent.rfind('.') + 1) + "." + target;
            }
            {
                std::filesystem::create_directories(file.parent_path(), ec);
                std::ofstream out(file, std::ios::binary);
                out << "# Written by the self-test (Mirage Kismet (layer)); removed when it ends\n"
                        << "[[op]]\nname = \"Log\"\nclass = \"Engine.SeqAct_Log\"\nsequence = \"" << home->name <<
                        "\"\n"
                        << "[op.properties]\nbOutputToScreen = false\n\n"
                        << "[[unlink]]\nfrom = \"" << event->name << "\"\noutput = 0\nto = \"" << targetRef <<
                        "\"\ninput = " << moved.input << "\n\n"
                        << "[[link]]\nfrom = \"" << event->name << "\"\noutput = \"" << event->outputs[0].desc <<
                        "\"\nto = \"Log\"\n\n"
                        << "[[link]]\nfrom = \"NoSuchOpAnywhere\"\nto = \"Log\"\n\n"
                        << "[[set]]\nop = \"" << event->name <<
                        "\"\n[set.properties]\nMaxTriggerCount = 0\nReTriggerDelay = 0.0\n";
            }
            std::vector<kl::Entry> applied;
            WaitFor(10.0, [&]
            {
                applied = entries();
                return !applied.empty();
            });
            int ok = 0, skipped = 0;
            std::string skip;
            for (const auto &e: applied)
            {
                if (e.problem.empty()) ++ok;
                else
                {
                    ++skipped;
                    skip = e.what + ": " + e.problem;
                }
            }
            s.notes.push_back(fmt::format("{} (in {}): {} entries applied, {} skipped ({})", event->name, home->name,
                                          ok, skipped, skip));
            if (ok != 4 || skipped != 1 || skip.find("NoSuchOpAnywhere") == std::string::npos)
                p.Problem(fmt::format("{} entries applied and {} skipped, not 4 and 1 (the missing op)", ok, skipped));
            std::string cls;
            std::vector<ki::Sequence> now;
            OnGameThread([&] { now = ki::Read(); }, 10.0);
            const std::string to = KismetTouchedTargets(now, event->path, &cls);
            s.notes.push_back("Touched -> " + to + " (" + cls + ")");
            if (cls != "SeqAct_Log" || to.find('+') != std::string::npos) p.Problem(
                "the event's first output doesn't lead to the layer's op alone");

            // Fired twice from code; the trace sees the event and the op each time
            int fired = 0, activations = -1, triggerCount = 0;
            double traceUs = 0.0;
            int traced = 0, tracedLog = 0;
            std::string diag;
            OnGameThread([&] { mirage::kismet_trace::Enable("selftest", true); });
            WaitTicks(2);
            for (int i = 0; i < 2; ++i)
            {
                OnGameThread([&]
                {
                    auto *ev = game::FindObject<Classes::UObject>(("SeqEvent_Touch " + event->path).c_str());
                    if (!i && ev) triggerCount = static_cast<Classes::USequenceEvent *>(ev)->TriggerCount;
                    const int before = ev ? static_cast<Classes::USequenceEvent *>(ev)->TriggerCount : 0;
                    fired += mirage::mods::game_api::KismetFire(nullptr, reinterpret_cast<MirageObject *>(ev), nullptr,
                                                                nullptr);
                    if (auto *e = static_cast<Classes::USequenceEvent *>(ev))
                    {
                        int queued = 0;
                        if (auto *seq = e->ParentSequence)
                            for (std::size_t k = 0; k < seq->ActiveSequenceOps.Num(); ++k)
                                queued += seq->ActiveSequenceOps[k] == e;
                        auto *log = game::FindObject<Classes::USequenceOp>(("SeqAct_Log " + to).c_str());
                        diag += fmt::format(
                            "(fire {}: TriggerCount +{}, queued {}, output impulse {}, event active {}, Log impulse {}, "
                            "sequence enabled {}, its active ops {}) ", i, e->TriggerCount - before, queued,
                            e->OutputLinks.Num() ? e->OutputLinks[0].bHasImpulse : 9, e->bActive ? 1 : 0,
                            log && log->InputLinks.Num() ? log->InputLinks[0].bHasImpulse : 9,
                            e->ParentSequence ? e->ParentSequence->bEnabled : 9,
                            e->ParentSequence ? e->ParentSequence->ActiveSequenceOps.Num() : 0);
                    }
                });
                WaitTicks(3);
            }
            OnGameThread([&]
            {
                if (auto *op = game::FindObject<Classes::USequenceOp>(("SeqAct_Log " + to).c_str()))
                    activations = op->ActivateCount;
                if (auto *ev = game::FindObject<Classes::USequenceEvent>(("SeqEvent_Touch " + event->path).c_str()))
                    ev->TriggerCount = triggerCount;
                traceUs = mirage::kismet_trace::Get().lastTickUs;
                std::string text(mirage::kismet_trace::Read("selftest", nullptr, 0) + 1, '\0');
                text.resize(
                    mirage::kismet_trace::Read("selftest", text.data(), static_cast<std::uint32_t>(text.size())));
                const json hits = jc::parse(text);
                for (const auto &h: jc::items(hits))
                {
                    if (!h.is_object()) continue;
                    if (jc::value(h, "op", "") == event->path) traced += jc::value(h, "times", 0);
                    if (jc::value(h, "op", "") == to) tracedLog += jc::value(h, "times", 0);
                }
                mirage::kismet_trace::Enable("selftest", false);
            });
            const auto stats = mirage::kismet_trace::Get();
            s.notes.push_back(fmt::format(
                "fired {} of 2; the op activated {} time(s); the trace saw the event {} and the op {} time(s) "
                "({} ops watched, {:.1f} us a tick)", fired, activations, traced, tracedLog, stats.ops, traceUs));
            if (activations != 2) s.notes.push_back(diag);
            if (fired != 2) p.Problem(fmt::format("kismet_fire activated the event {} of 2 times", fired));
            if (activations != 2) p.Problem(fmt::format("the layer's op activated {} times, not 2", activations));
            if (traced != 2 || tracedLog != 2) p.Problem(
                fmt::format("the trace saw the event {} and the op {} times, not 2 each", traced, tracedLog));
#ifdef NDEBUG
            if (traceUs > 200.0) p.Problem(fmt::format("the trace took {:.0f} us of a tick", traceUs));
#endif

            // The file gone: the layer undone
            std::filesystem::remove(file, ec);
            std::string diff = "not compared";
            WaitFor(10.0, [&]
            {
                std::vector<ki::Sequence> v;
                OnGameThread([&] { v = ki::Read(); }, 10.0);
                const std::string g = KismetGraph(v);
                diff = g == original ? "" : "differs";
                return diff.empty() && entries().empty();
            });
            if (!diff.empty()) p.Problem("the graph isn't as it was after the layer's file was removed");
            else s.notes.push_back("the file removed: undone, the graph is as it was");
            p.Check(1, true);
            End(s);
        }

        // Step 6 of the next ten steps, the plan's Scenario E: tests/mods/physics-lua spawns a prop with a mesh this step picks
        // (a KActor's, else a small one with collision from the level), lets it fall, pushes it at 1x and 4x mass, turns its
        // gravity off, changes its collision, and finds it with an overlap and a trace. This step checks what the mod shares,
        // times 500 traces in one tick (the plan's target: under 1 ms), and checks the revert takes the prop away.
        // A static mesh for a physics prop, shared as "selftest" "mesh" for the test mods (physics-lua, triggers-lua): a
        // KActor's (made to be a prop), else the smallest-but-not-tiny one with collision in the level. "" if none.
        std::string PropMesh()
        {
            std::string mesh;
            OnGameThread([&]
            {
                float best = 1e9f;
                auto &objects = Classes::UObject::GetGlobalObjects();
                for (std::size_t i = 0; i < objects.Num(); ++i)
                {
                    auto *o = objects.GetByIndex(i);
                    if (!o || !o->IsA(Classes::UStaticMeshComponent::StaticClass())) continue;
                    auto *c = static_cast<Classes::UStaticMeshComponent *>(o);
                    if (!c->StaticMesh || !c->StaticMesh->BodySetup || !c->Owner || !game::IsA(
                            c->Owner, Classes::AActor::StaticClass())) continue;
                    const bool kactor = c->Owner->IsA(Classes::AKActor::StaticClass());
                    const float r = c->Bounds.SphereRadius;
                    const float score = kactor ? 0.f : (r >= 20.f && r <= 80.f ? r : 1e8f);
                    if (score < best)
                    {
                        best = score;
                        mesh = c->StaticMesh->GetPathName();
                    }
                }
                if (best >= 1e8f) mesh.clear();
            });
            static MirageMod self; // The self-test's shares
            self.id = "selftest";
            mirage::mods::game_api::ShareSet(&self, "mesh", mesh.c_str());
            return mesh;
        }

        std::string PhysicsShared(const char *key)
        {
            char v[512]{};
            mirage::mods::game_api::ShareGet("physics-lua", key, v, sizeof v);
            return v;
        }

        void TestPhysics()
        {
            Step &s = Begin("Mirage physics");
            Probe p(s);
            Module *m = modules::Find("Physics (Lua)");
            if (!m)
            {
                p.Problem("the Physics (Lua) module is missing (tests/mods/physics-lua)");
                End(s);
                return;
            }
            if (!mirage::physics::TraceAvailable()) p.Problem(
                "UWorld::SingleLineCheck wasn't found (runtime/engine/symbols.toml)");
            // From where the level started (a checkpoint restart, then back to that spot: earlier steps may have reached a
            // later checkpoint): the mod finds room for its props around the player there
            if (!RestartAndWait()) p.Problem("no new player came after the checkpoint restart");
            if (g_haveLevelStart)
            {
                OnGameThread([]
                {
                    if (auto *pawn = game::Pawn())
                    {
                        pawn->SetLocation(g_levelStart);
                        pawn->Velocity = Classes::FVector{};
                    }
                });
                WaitGrounded();
            }

            const std::string mesh = PropMesh();
            if (mesh.empty())
            {
                p.Problem("no static mesh with collision for a prop in the level");
                End(s);
                return;
            }
            p.Expect("a live body's mass can't be changed"); // The mod checks that the refusal is clean
            p.Expect("over the engine's cap"); // ... and asks for more than the cap

            int before = -1;
            OnGameThread([&]
            {
                before = static_cast<int>(game::ActorsOf(Classes::AKActorSpawnable::StaticClass()).size());
            });
            OnRenderThread([m] { m->SetEnabled(true); });
            WaitFor(25.0, [] { return !PhysicsShared("done").empty() || !PhysicsShared("problem").empty(); });
            const auto num = [](const char *key) { return util::ParseFloatOr(PhysicsShared(key).c_str(), -1.f); };
            const auto yes = [](const char *key) { return PhysicsShared(key) == "true"; };
            if (const std::string why = PhysicsShared("problem"); !why.empty())
                p.Problem("the mod: " + why + (PhysicsShared("spot_why").empty()
                                                   ? ""
                                                   : " (" + PhysicsShared("spot_why") + ")"));
            else if (PhysicsShared("done").empty()) p.Problem(
                "the mod didn't finish (it shared: spawned '" + PhysicsShared("spawned") + "')");
            s.notes.push_back(fmt::format("prop of {}: simulated {}, dropped {:.0f} in {:.2f} s", mesh,
                                          PhysicsShared("simulated"),
                                          num("dropped"), num("fall_time")));
            s.notes.push_back("where: " + PhysicsShared("where"));
            if (!yes("simulated")) p.Problem("the prop isn't simulated (PHYS_RigidBody with a body)");
            if (num("dropped") < 50.f) p.Problem(fmt::format("the prop dropped {:.0f} units: it didn't fall",
                                                             num("dropped")));

            // Mass: the same impulse in the air, props spawned at other masses at the same spot: speed goes as 1 / mass
            const float v1 = num("speed_1x"), vLight = num("speed_0.25"), v2 = num("speed_2"), v4 = num("speed_4");
            s.notes.push_back(fmt::format(
                "on the floor an impulse gives {:.0f} u/s; in the air with gravity off (drift {:.1f} in 0.5 s) the "
                "same impulse: {:.0f} u/s at 1x mass, {:.0f} at 0.25x, {:.0f} at 2x, {:.0f} at 4x (effective mass "
                "x{:.2f}, x{:.2f}, x{:.2f}; 4x reads back {}); a live body's mass change refused, the body kept: {}",
                num("speed_floor"), num("drift"), v1, vLight, v2, v4, vLight > 0 ? v1 / vLight : 0.f,
                v2 > 0 ? v1 / v2 : 0.f, v4 > 0 ? v1 / v4 : 0.f, PhysicsShared("mass_4"),
                PhysicsShared("live_mass_refused")));
            if (std::fabs(num("drift")) > 30.f) p.Problem(
                fmt::format("with gravity_scale 0 the prop drifted {:.0f} units in 0.5 s", num("drift")));
            if (PhysicsShared("live_mass_refused") != "true") p.Problem(
                "set_body with a mass scale wasn't refused cleanly");
            if (v1 <= 10.f) p.Problem("the impulse didn't move the prop");
            else
            {
                if (vLight / v1 < 3.f || vLight / v1 > 5.f) p.Problem(
                    fmt::format("at 0.25x the mass the speed is {:.0f}, not about 4x {:.0f}", vLight, v1));
                if (v2 <= 0.f || v1 / v2 < 1.6f || v1 / v2 > 2.5f) p.Problem(
                    fmt::format("at 2x the mass the speed is {:.0f}, not about half of {:.0f}", v2, v1));
                // 4x: capped by the engine (MassScale 100); it reads back as the capped scale and moves as that mass
                const float capped = num("mass_4");
                if (capped <= 0.f || capped > 4.f) p.Problem(
                    "the 4x prop's mass_scale reads " + PhysicsShared("mass_4"));
                else if (v4 <= 0.f || v1 / v4 < capped * 0.8f || v1 / v4 > capped * 1.25f)
                    p.Problem(fmt::format("at 4x asked ({:.2f}x given) the speed is {:.0f}, not {:.0f}", capped, v4,
                                          v1 / capped));
            }

            // Collision, overlap, trace
            s.notes.push_back(fmt::format(
                "block_actors {} -> {}; overlap finds it: {}; a trace with actors hits it: {} ({}); without: hits the world: {}",
                PhysicsShared("block_before"), PhysicsShared("block_after"), PhysicsShared("overlap"),
                PhysicsShared("trace_hit_prop"), PhysicsShared("trace_hit_what"), PhysicsShared("trace_world")));
            if (PhysicsShared("block_after") != "false") p.Problem("set_collision didn't take block_actors away");
            if (!yes("overlap")) p.Problem("the overlap around the prop didn't find it");
            if (!yes("trace_hit_prop")) p.Problem("a downward trace with actors didn't hit the prop");

            // Joints: each prop hangs about 100 below its anchor (without the joint it drops ~250 to the floor)
            s.notes.push_back(fmt::format(
                "joints: ball {} holds its prop {:.0f} from the anchor (dropped {:.0f}), hinge {} {:.0f} (dropped {:.0f}); "
                "the floor under the player: material {}, physical material {}", PhysicsShared("joint_ball"),
                num("hang_ball"), num("drop_ball"), PhysicsShared("joint_hinge"), num("hang_hinge"), num("drop_hinge"),
                PhysicsShared("floor_material"), PhysicsShared("floor_physmat")));
            for (const char *kind: {"ball", "hinge"})
            {
                const float hang = num((std::string("hang_") + kind).c_str());
                if (hang < 50.f || hang > 150.f) p.Problem(
                    fmt::format("the {} joint's prop is {:.0f} from its anchor, not about 100", kind, hang));
            }
            if (PhysicsShared("floor_physmat") == "none") p.Problem(
                "a material trace onto the floor reported no physical material");

            // 500 traces in one tick: lines down from a ring around the player
            double ms = -1.0;
            int hits = 0;
            OnGameThread([&]
            {
                auto *pawn = game::Pawn();
                if (!pawn) return;
                const Classes::FVector at = pawn->Location;
                const auto start = clk::Now();
                for (int i = 0; i < 500; ++i)
                {
                    const float a = static_cast<float>(i) * 0.0125664f, r = 100.f + static_cast<float>(i % 50) * 10.f;
                    MirageHit h{};
                    h.size = sizeof h;
                    const float from[3] = {at.X + std::cos(a) * r, at.Y + std::sin(a) * r, at.Z + 200.f};
                    const float to[3] = {from[0], from[1], at.Z - 1000.f};
                    hits += mirage::mods::game_api::WorldTrace(nullptr, from, to, nullptr, MIRAGE_TRACE_ACTORS, nullptr,
                                                               &h) == 1;
                }
                ms = clk::Seconds(clk::Now() - start) * 1000.0;
            }, 10.0);
            s.notes.push_back(fmt::format("500 line traces in {:.2f} ms ({} hit)", ms, hits));
            if (ms < 0) p.Problem("the traces didn't run");
            else if (hits == 0) p.Problem("none of 500 traces down from around the player hit anything");
#ifdef NDEBUG
            if (ms > 1.0) p.Problem(fmt::format("500 traces took {:.2f} ms (target under 1 ms)", ms));
#endif

            // Off: the revert takes the prop away
            OnRenderThread([m] { m->SetEnabled(false); });
            WaitFor(10.0, [] { return !PhysicsShared("reverted").empty(); });
            WaitTicks(5);
            int left = -1;
            OnGameThread([&]
            {
                left = static_cast<int>(game::ActorsOf(Classes::AKActorSpawnable::StaticClass()).size());
            });
            s.notes.push_back(fmt::format("module off: reverted {}, KActorSpawnables in play {} (before the mod: {})",
                                          PhysicsShared("reverted"), left, before));
            if (left != before) p.Problem("the prop is still in play after the revert");
            p.Check(1, true);
            End(s);
        }

        // Step 7 of the next ten steps, the plan's Scenario F (its trigger half): tests/mods/triggers-lua puts a pawn trigger (with
        // stay) and a KActor-only trigger at one spot in front of the player. The player is put inside: enter (the player), stay
        // every tick, the mod's logic pushing its prop; the KActor trigger stays quiet; out again: leave. A box shape is refused.
        // The module off: the revert takes the triggers away.
        double GameSeconds(); // Below

        std::string TriggersShared(const char *key)
        {
            char v[256]{};
            mirage::mods::game_api::ShareGet("triggers-lua", key, v, sizeof v);
            return v;
        }

        void TestTriggers()
        {
            Step &s = Begin("Mirage triggers");
            Probe p(s);
            p.Expect("only cylinders"); // The mod asks for a box on purpose
            Module *m = modules::Find("Triggers (Lua)");
            if (!m)
            {
                p.Problem("the Triggers (Lua) module is missing (tests/mods/triggers-lua)");
                End(s);
                return;
            }
            if (g_haveLevelStart)
            {
                // Room in front of the player: where the level started
                OnGameThread([]
                {
                    if (auto *pawn = game::Pawn())
                    {
                        pawn->SetLocation(g_levelStart);
                        pawn->Velocity = Classes::FVector{};
                    }
                });
                WaitGrounded();
            }
            const auto num = [](const char *key)
            {
                return static_cast<int>(util::ParseFloatOr(TriggersShared(key).c_str(), 0.f));
            };
            PropMesh(); // The prop the mod pushes on entering
            static MirageMod self; // The self-test's shares: the mod asks for its box trigger only here
            self.id = "selftest";
            mirage::mods::game_api::ShareSet(&self, "triggers_box", "1");
            int before = -1;
            OnGameThread([&] { before = static_cast<int>(game::ActorsOf(Classes::ATrigger::StaticClass()).size()); });
            OnRenderThread([m] { m->SetEnabled(true); });
            WaitFor(10.0, [] { return !TriggersShared("made").empty(); });
            if (TriggersShared("made") != "2")
            {
                p.Problem("the mod made " + TriggersShared("made") + " of its 2 triggers (the log says why)");
                OnRenderThread([m] { m->SetEnabled(false); });
                End(s);
                return;
            }
            if (TriggersShared("box_refused") != "true") p.Problem("a box trigger wasn't refused");
            mirage::mods::game_api::ShareSet(&self, "triggers_box", "0");
            float sx = 0, sy = 0, sz = 0;
            sscanf_s(TriggersShared("spot").c_str(), "%f %f %f", &sx, &sy, &sz);

            // In: the player stands in the trigger
            Classes::FVector home{};
            OnGameThread([&]
            {
                if (auto *pawn = game::Pawn())
                {
                    home = pawn->Location;
                    pawn->SetLocation(Classes::FVector{sx, sy, sz});
                }
            });
            // A teleport isn't always a touch: small moves until the engine sees it (as the Kismet edit step does)
            for (int i = 0; i < 120 && num("enter") < 1; ++i)
            {
                WaitTicks(1);
                if (i % 4 == 3)
                    OnGameThread([&]
                    {
                        if (auto *pawn = game::Pawn())
                        {
                            Classes::FVector at = pawn->Location;
                            at.Z += (i % 8 == 3) ? -1.f : 1.f;
                            pawn->SetLocation(at);
                        }
                    });
            }
            const int stayStart = num("stay");
            WaitTicks(20);
            const int enter = num("enter"), stayIn = num("stay") - stayStart, inside = num("inside"), launched = num(
                "launched");
            // Out again
            OnGameThread([&]
            {
                if (auto *pawn = game::Pawn()) pawn->SetLocation(home);
            });
            WaitFor(5.0, [&] { return num("leave") >= 1; });
            WaitTicks(10);
            const int leave = num("leave"), stayAfter = num("stay") - stayStart, filtered = num("filtered");
            s.notes.push_back(fmt::format(
                "trigger {} at {:.0f} {:.0f} {:.0f}: entered {} ({}), {} stay calls in 20 ticks, {} inside, left {}; "
                "the prop launched {} time(s); the KActor-only trigger fired {} time(s); stay after leaving: {} more",
                TriggersShared("trigger"), sx, sy, sz, enter, TriggersShared("who"), stayIn, inside, leave, launched,
                filtered, stayAfter - stayIn));
            if (enter != 1) p.Problem(fmt::format("entering the trigger was reported {} times, not once", enter));
            if (stayIn < 10) p.Problem(fmt::format("{} stay calls in 20 ticks inside", stayIn));
            if (inside != 1) p.Problem(fmt::format("trigger_count said {} inside, not 1", inside));
            if (leave != 1) p.Problem(fmt::format("leaving was reported {} times, not once", leave));
            if (stayAfter - stayIn > 2) p.Problem(fmt::format("{} stay calls after leaving", stayAfter - stayIn));
            if (filtered != 0) p.
                    Problem(fmt::format("the KActor-only trigger fired {} times for the player", filtered));
            if (!TriggersShared("who").starts_with("TdPlayerPawn")) p.Problem(
                "the trigger's other actor wasn't the player: " + TriggersShared("who"));
            if (launched != 1) p.Problem(fmt::format("the mod's logic ran {} times on entering, not once", launched));

            // Scenario F's interactive object: the player put on the mod's platform; its trigger sends it up 300 units in 1.5 s,
            // and the player rides it up, standing on it (its Base)
            const std::string platformName = TriggersShared("platform");
            Classes::AActor *platform = nullptr;
            OnGameThread([&]
            {
                for (auto *a: game::ActorsOf(Classes::ADynamicSMActor_Spawnable::StaticClass()))
                    if (a && a->GetName() == platformName) platform = static_cast<Classes::AActor *>(a);
            });
            if (!platform) p.Problem("the mod's platform isn't in play ('" + platformName + "'; the log says why)");
            else
            {
                Classes::FVector platStart{}, pawnStart{};
                OnGameThread([&]
                {
                    platStart = platform->Location;
                    if (auto *pawn = game::Pawn())
                    {
                        pawn->SetLocation(Classes::FVector{platStart.X, platStart.Y, platStart.Z + 150.f});
                        pawn->Velocity = Classes::FVector{};
                    }
                });
                WaitGrounded();
                bool based = false;
                OnGameThread([&]
                {
                    if (auto *pawn = game::Pawn())
                    {
                        pawnStart = pawn->Location;
                        based = pawn->Base == platform;
                    }
                });
                WaitFor(5.0, [&] { return num("rides") >= 1; });
                // Until it has stopped (1.5 s of game time, and a little more)
                const double sent = GameSeconds();
                while (!g_aborted && GameSeconds() - sent < 2.0) WaitTicks(1);
                Classes::FVector platEnd{}, pawnEnd{};
                bool basedEnd = false;
                OnGameThread([&]
                {
                    platEnd = platform->Location;
                    if (auto *pawn = game::Pawn())
                    {
                        pawnEnd = pawn->Location;
                        basedEnd = pawn->Base == platform;
                    }
                });
                const float rose = platEnd.Z - platStart.Z, carried = pawnEnd.Z - pawnStart.Z;
                s.notes.push_back(fmt::format(
                    "platform {}: the player stood on it (based {}), its trigger fired {} time(s) (sent {}); it rose "
                    "{:.0f}, the player {:.0f} (still on it: {})", platformName, based, num("rides"),
                    TriggersShared("sent"), rose, carried, basedEnd));
                if (num("rides") != 1) p.Problem(fmt::format("the platform's trigger fired {} times, not once",
                                                             num("rides")));
                if (rose < 290.f || rose > 310.f) p.Problem(fmt::format("the platform rose {:.0f}, not 300", rose));
                if (carried < 250.f) p.Problem(
                    fmt::format("the player rose {:.0f} with the platform: it didn't carry them", carried));
                OnGameThread([&]
                {
                    if (auto *pawn = game::Pawn()) pawn->SetLocation(home);
                });
                WaitGrounded();
            }

            // Off: taken away
            OnRenderThread([m] { m->SetEnabled(false); });
            WaitFor(10.0, [] { return !TriggersShared("reverted").empty(); });
            WaitTicks(3);
            int left = -1;
            bool platformLeft = false;
            OnGameThread([&]
            {
                left = static_cast<int>(game::ActorsOf(Classes::ATrigger::StaticClass()).size());
                for (auto *a: game::ActorsOf(Classes::ADynamicSMActor_Spawnable::StaticClass()))
                    if (a && !platformName.empty() && a->GetName() == platformName && !static_cast<Classes::AActor *>(a)
                        ->bDeleteMe) platformLeft = true;
            });
            s.notes.push_back(fmt::format(
                "module off: reverted {}, Trigger actors in play {} (before the mod: {}); the platform still in play: {}",
                TriggersShared("reverted"), left, before, platformLeft));
            if (left != before) p.Problem("the mod's triggers are still in play after the revert");
            if (platformLeft) p.Problem("the mod's platform is still in play after the revert");
            p.Check(1, true);
            End(s);
        }

        // Step 7, the pieces half: tests/mods/pieces-layer (a content mod) gets a level layer written while the game runs, with
        // a swing pole and a zipline near where the level started (and a ladder, refused with its reason). The player is put
        // into a jump at each (as a macro's jump would leave it: in the air, facing the piece, moving toward it) and the game's
        // own move has to start: MOVE_Swing for the pole, MOVE_IntoZipLine then MOVE_ZipLine for the cable, the player carried
        // down the cable. The file removed, the pieces go and the player holds no volume of theirs.
        struct PieceRun
        {
            std::vector<int> states; // Each new MovementState seen, in order
            Classes::FVector from{}, to{}; // Where the player was put, where it was at the end
        };

        PieceRun RunIntoPiece(const Classes::FVector &at, int yaw, const Classes::FVector &velocity, double seconds,
                              const std::function<bool(int)> &done)
        {
            PieceRun r;
            r.from = at;
            OnGameThread([&]
            {
                auto *pawn = game::Pawn();
                if (!pawn) return;
                if (auto *pc = game::Controller()) pc->Rotation = Classes::FRotator{0, yaw, 0};
                pawn->Rotation = Classes::FRotator{0, yaw, 0};
                pawn->SetLocation(at);
                pawn->Velocity = velocity;
                pawn->Physics = Classes::EPhysics::PHYS_Falling;
                mirage::engine::SetMove(pawn, Classes::EMovement::MOVE_Falling);
            });
            const double start = GameSeconds();
            while (!g_aborted && GameSeconds() - start < seconds)
            {
                int state = -1;
                OnGameThread([&]
                {
                    if (auto *pawn = game::Pawn())
                    {
                        state = static_cast<int>(pawn->MovementState.GetValue());
                        r.to = pawn->Location;
                    }
                });
                if (state >= 0 && (r.states.empty() || r.states.back() != state)) r.states.push_back(state);
                if (state >= 0 && done(state)) break;
                WaitTicks(1);
            }
            return r;
        }

        void TestPieces()
        {
            Step &s = Begin("Mirage pieces");
            Probe p(s);
            p.Expect("isn't supported yet"); // The layer's ladder, refused on purpose
            std::filesystem::path dir;
            for (const auto &m: mirage::mods::List())
                if (m.id == "pieces-layer" && m.loaded) dir = m.dir;
            if (dir.empty())
            {
                p.Problem("the pieces-layer mod isn't loaded (tests/mods/pieces-layer)");
                End(s);
                return;
            }
            std::string map;
            OnGameThread([&] { map = mirage::layers::CurrentMap(); });
            const std::filesystem::path file = dir / "levels" / (map + ".toml");
            std::error_code ec;
            std::filesystem::remove(file, ec); // One left by a run that stopped halfway
            const auto entries = []
            {
                std::vector<mirage::layers::ActorInfo> v;
                OnGameThread([&]
                {
                    for (auto &e: mirage::layers::List())
                        if (e.mod == "pieces-layer") v.push_back(e);
                });
                return v;
            };
            const auto volumes = []
            {
                int n = 0;
                OnGameThread([&]
                {
                    n = static_cast<int>(game::ActorsOf(Classes::ATdSwingVolume::StaticClass()).size() +
                                         game::ActorsOf(Classes::ATdZiplineVolume::StaticClass()).size());
                });
                return n;
            };
            const int before = volumes();

            // Where the level started, facing as the level faces the player
            if (g_haveLevelStart)
            {
                OnGameThread([]
                {
                    if (auto *pawn = game::Pawn())
                    {
                        pawn->SetLocation(g_levelStart);
                        pawn->Velocity = Classes::FVector{};
                    }
                });
                WaitGrounded();
            }
            Classes::FVector at{};
            int yaw = 0;
            OnGameThread([&]
            {
                if (auto *pawn = game::Pawn())
                {
                    at = pawn->Location;
                    yaw = pawn->Rotation.Yaw;
                }
            });
            const float a = static_cast<float>(yaw) * 3.14159265f / 32768.f;
            const Classes::FVector f{std::cos(a), std::sin(a), 0.f}, right{-f.Y, f.X, 0.f};
            const auto plus = [](Classes::FVector v, const Classes::FVector &d, float k)
            {
                v.X += d.X * k;
                v.Y += d.Y * k;
                v.Z += d.Z * k;
                return v;
            };
            const Classes::FVector up{0.f, 0.f, 1.f};
            const Classes::FVector bar = plus(plus(at, f, 300.f), up, 100.f);
            const Classes::FVector zipStart = plus(plus(at, right, 600.f), up, 250.f);
            const Classes::FVector zipEnd = plus(plus(zipStart, f, 1500.f), up, -300.f);
            {
                std::filesystem::create_directories(file.parent_path(), ec);
                std::ofstream out(file, std::ios::binary);
                const auto v = [](const Classes::FVector &x)
                {
                    return fmt::format("[{:.1f}, {:.1f}, {:.1f}]", x.X, x.Y, x.Z);
                };
                out << "# Written by the self-test (Mirage pieces); removed when it ends\n"
                        << "[[piece]]\nname = \"Pole\"\nkind = \"swing\"\nlocation = " << v(bar) << "\nyaw = " << yaw <<
                        "\nlength = 200.0\n\n"
                        << "[[piece]]\nname = \"Cable\"\nkind = \"zipline\"\nstart = " << v(zipStart) << "\nend = " <<
                        v(zipEnd) << "\n\n"
                        << "[[piece]]\nname = \"Ladder\"\nkind = \"ladder\"\nlocation = " << v(at) << "\n";
            }
            std::vector<mirage::layers::ActorInfo> placed;
            WaitFor(10.0, [&]
            {
                placed = entries();
                return placed.size() >= 3;
            });
            int made = 0;
            std::string refused;
            for (const auto &e: placed)
            {
                if (e.actor) ++made;
                else refused += e.name + ": " + e.problem + "; ";
            }
            s.notes.push_back(fmt::format("layer: {} of {} pieces placed ({} volumes in play, {} before); refused: {}",
                                          made, placed.size(),
                                          volumes(), before, refused));
            if (made != 2) p.Problem(fmt::format("{} pieces placed, not 2 (the swing and the zipline)", made));
            // How a level's own actor and one spawned at runtime differ (the Collision View remembers only the level's):
            // NetIndex and Linker of a placed Trigger and of the pieces
            OnGameThread([&]
            {
                std::string t = "placed vs spawned:";
                int shown = 0;
                for (auto *a: game::ActorsOf(Classes::ATrigger::StaticClass()))
                    if (a && shown++ < 2) t += fmt::format(" {} NetIndex {} Linker {}", a->GetName(), a->NetIndex,
                                                           static_cast<const void *>(a->Linker));
                for (const auto &e: placed)
                    if (e.actor) t += fmt::format("; {} NetIndex {} Linker {}", e.actor->GetName(), e.actor->NetIndex,
                                                  static_cast<const void *>(e.actor->Linker));
                s.notes.push_back(t);
            });
            if (refused.find("Ladder") == std::string::npos) p.Problem("the ladder wasn't refused with its reason");

            // The Collision View draws a mod's pieces live (never remembered in the level's cache): both listed in its live actors
            if (!ModLoaded("mirage-collision")) s.notes.push_back(
                "Collision View: left out (mirage-collision isn't loaded)");
            else if (Module *view = modules::Find("Collision View"); view && made == 2)
            {
                auto *inspect = dynamic_cast<ctl::Checkbox *>(view->FindSetting("Inspect"));
                const bool enabledWas = view->Enabled(), inspectWas = inspect && inspect->Get();
                OnRenderThread([&]
                {
                    if (inspect) inspect->Set(true);
                    if (!view->Enabled()) view->SetEnabled(true);
                });
                std::string live;
                int listed = 0;
                WaitFor(5.0, [&]
                {
                    live.clear();
                    listed = 0;
                    const json inspect = CollisionShared("inspect");
                    for (const auto &n: jc::items(inspect, "live"))
                    {
                        const std::string name = jc::as<std::string>(n);
                        live += " " + name;
                        for (const auto &e: placed) listed += e.actor && e.actor->GetName() == name ? 1 : 0;
                    }
                    return listed == 2;
                });
                OnRenderThread([&]
                {
                    if (inspect) inspect->Set(inspectWas);
                    if (view->Enabled() != enabledWas) view->SetEnabled(enabledWas);
                });
                s.notes.push_back(fmt::format("Collision View: {} of the 2 pieces drawn live (live:{})", listed, live));
                if (listed != 2) p.Problem("the Collision View doesn't draw the pieces live");
            }

            const auto states = [](const PieceRun &r)
            {
                std::string t;
                for (int x: r.states) t += (t.empty() ? "" : " > ") + std::to_string(x);
                return t;
            };
            const auto has = [](const PieceRun &r, Classes::EMovement m)
            {
                return std::find(r.states.begin(), r.states.end(), static_cast<int>(m)) != r.states.end();
            };
            if (made == 2)
            {
                // The pole: a jump at it from 110 units back and 60 below the bar
                const PieceRun swing = RunIntoPiece(plus(plus(bar, f, -110.f), up, -60.f), yaw,
                                                    plus(plus(Classes::FVector{}, f, 400.f), up, 100.f),
                                                    1.5, [](int m)
                                                    {
                                                        return m == static_cast<int>(Classes::EMovement::MOVE_Swing);
                                                    });
                WaitTicks(30); // Swinging a moment
                int swingState = -1;
                OnGameThread([&]
                {
                    if (auto *pawn = game::Pawn()) swingState = static_cast<int>(pawn->MovementState.GetValue());
                });
                s.notes.push_back(fmt::format("swing pole: moves {} (60 is MOVE_Swing); 30 ticks later {}",
                                              states(swing), swingState));
                if (!has(swing, Classes::EMovement::MOVE_Swing)) p.Problem(
                    "the jump at the swing pole didn't start the game's swing move");

                // The cable: a jump at it 200 units down from its start, 80 below it, facing down the line
                const PieceRun zip = RunIntoPiece(plus(plus(zipStart, f, 200.f), up, -120.f), yaw,
                                                  plus(Classes::FVector{}, f, 400.f), 2.0,
                                                  [](int) { return false; });
                const float along = (zip.to.X - zip.from.X) * f.X + (zip.to.Y - zip.from.Y) * f.Y;
                s.notes.push_back(fmt::format(
                    "zipline: moves {} (27 MOVE_IntoZipLine, 28 MOVE_ZipLine); carried {:.0f} units down the line in 2 s",
                    states(zip), along));
                if (!has(zip, Classes::EMovement::MOVE_IntoZipLine) || !has(zip, Classes::EMovement::MOVE_ZipLine))
                    p.Problem("the jump at the zipline didn't start the game's zipline moves");
                else if (along < 300.f) p.Problem(
                    fmt::format("the zipline carried the player {:.0f} units, not down the line", along));
            }

            // Back where the level started; the layer file removed: the pieces go
            OnGameThread([&]
            {
                if (auto *pawn = game::Pawn())
                {
                    mirage::engine::SetMove(pawn, Classes::EMovement::MOVE_Falling);
                    pawn->Physics = Classes::EPhysics::PHYS_Falling;
                    pawn->SetLocation(g_haveLevelStart ? g_levelStart : at);
                    pawn->Velocity = Classes::FVector{};
                }
            });
            WaitGrounded();
            std::filesystem::remove(file, ec);
            WaitFor(10.0, [&] { return entries().empty(); });
            WaitTicks(3);
            bool held = true;
            OnGameThread([&]
            {
                auto *pawn = game::Pawn();
                held = pawn && pawn->ActiveMovementVolume != nullptr;
            });
            const int after = volumes();
            s.notes.push_back(fmt::format(
                "layer removed: {} volumes in play (before: {}); the player holds a volume: {}", after, before, held));
            if (after != before) p.Problem("the pieces are still in play after their layer went");
            if (held) p.Problem("the player still holds a movement volume after the pieces went");
            p.Check(1, true);
            End(s);
        }

        // Step 4 of the next ten steps, the plan's Scenario A: movement tuned from data (tests/mods/movement-tuning: five
        // constants in content/defaults.toml, on the classes' defaults and the live objects). On: the player's move objects and
        // pawn hold the mod's values and a standing jump goes as high as the faster jump makes it; off: every value is the
        // game's again, exactly, and so is the jump. movement_get reports what the player is doing.
        float StandingJump(); // Below

        // Step 8's experiment (the plan's step 22: which way a mod's move can live). The player's move table has slots no
        // player move uses (MoveClasses None: the obsolete backflips 58 and 59, bot and RB moves); a game move object put into
        // one is reached by SetMove like any other. Here a TdMove_Falling in slot 58 (MOVE_Backflip_OBSOLETE) is started at
        // the top of a real jump with fresh upward speed (a double jump): does the engine run it (physics, landing, the
        // transitions out), how high does it get against the single jump, and does the slot put back leave the jump as it was.
        bool HoldKey(const std::string &key, double seconds, const std::function<void()> &each);

        void TestCustomMoveProbe()
        {
            Step &s = Begin("Mirage custom move (probe)");
            Probe p(s);
            constexpr int kSlot = 58;
            WaitPlayerReady(10.0);
            WaitGrounded();
            const float single = StandingJump();
            std::string jumpKey;
            Classes::UObject *original = nullptr;
            Classes::UObject *made = nullptr;
            std::string setup;
            OnGameThread([&]
            {
                jumpKey = KeyFor(game::Controller(), "GBA_Jump", "SpaceBar");
                auto *pawn = game::Pawn();
                if (!pawn) return;
                setup = fmt::format("{} moves, {} move classes; slot {}: class {}, object {}", pawn->Moves.Num(),
                                    pawn->MoveClasses.Num(), kSlot,
                                    kSlot < static_cast<int>(pawn->MoveClasses.Num()) && pawn->MoveClasses[kSlot]
                                        ? pawn->MoveClasses[kSlot]->GetName()
                                        : "None",
                                    kSlot < static_cast<int>(pawn->Moves.Num()) && pawn->Moves[kSlot]
                                        ? pawn->Moves[kSlot]->GetName()
                                        : "None");
                if (kSlot >= static_cast<int>(pawn->Moves.Num())) return;
                using Fn = Classes::UObject*(__cdecl*)(Classes::UClass *, Classes::UObject *, int, int, std::uint32_t,
                                                       std::uint32_t,
                                                       Classes::UObject *, void *, Classes::UObject *, void *);
                auto construct = reinterpret_cast<Fn>(mirage::symbols::Find("StaticConstructObject"));
                if (!construct) return;
                made = construct(Classes::UTdMove_Falling::StaticClass(), pawn, 0, 0, 0, 0, nullptr, nullptr, nullptr,
                                 nullptr);
                if (!made) return;
                static_cast<Classes::UTdMove *>(made)->PawnOwner = pawn;
                original = pawn->Moves[kSlot];
                pawn->Moves[kSlot] = static_cast<Classes::UTdMove *>(made);
            });
            s.notes.push_back(setup);
            if (!made)
            {
                p.Problem("the move object couldn't be made or the slot isn't there: " + setup);
                End(s);
                return;
            }

            // The jump; at its top (rising no more) the slot's move with 600 u/s up
            float startZ = 0.f, topZ = 0.f;
            OnGameThread([&]
            {
                if (auto *pawn = game::Pawn()) startZ = topZ = pawn->Location.Z;
            });
            std::vector<int> states;
            bool switched = false, setOk = false;
            const auto sample = [&]
            {
                auto *pawn = game::Pawn();
                if (!pawn) return;
                topZ = std::max(topZ, pawn->Location.Z);
                const int st = static_cast<int>(pawn->MovementState.GetValue());
                if (states.empty() || states.back() != st) states.push_back(st);
                if (!switched && pawn->Location.Z > startZ + 20.f && pawn->Velocity.Z <= 0.f)
                {
                    switched = true;
                    pawn->Velocity.Z = 600.f;
                    setOk = mirage::engine::SetMove(pawn, static_cast<Classes::EMovement>(kSlot));
                    const int now = static_cast<int>(pawn->MovementState.GetValue());
                    if (states.back() != now) states.push_back(now);
                    if (pawn->Velocity.Z < 600.f) pawn->Velocity.Z = 600.f; // StartMove may have set its own
                }
            };
            HoldKey(jumpKey, 0.05, sample);
            const double t0 = GameSeconds();
            while (!g_aborted && GameSeconds() - t0 < 3.0)
            {
                OnGameThread(sample, 1.0);
                bool down = false;
                OnGameThread([&]
                {
                    if (auto *pawn = game::Pawn()) down = pawn->Physics == Classes::EPhysics::PHYS_Walking && switched;
                });
                if (down) break;
                WaitTicks(1);
            }
            WaitGrounded();
            WaitTicks(10);
            int endState = -1, physics = -1;
            OnGameThread([&]
            {
                if (auto *pawn = game::Pawn())
                {
                    endState = static_cast<int>(pawn->MovementState.GetValue());
                    physics = static_cast<int>(pawn->Physics.GetValue());
                }
            });
            std::string path;
            for (int x: states) path += (path.empty() ? "" : " > ") + std::to_string(x);
            s.notes.push_back(fmt::format(
                "single jump {:.0f}; with the slot's move at the top: SetMove {} , moves {}, height {:.0f}; landed in move {} "
                "(physics {})", single, setOk, path, topZ - startZ, endState, physics));
            if (!setOk) p.Problem("SetMove to the slot was refused");
            else if (std::find(states.begin(), states.end(), kSlot) == states.end()) p.Problem(
                "the player never was in the slot's move");
            if (topZ - startZ < single + 100.f) p.Problem(
                fmt::format("the double jump got {:.0f} high, not well over the single {:.0f}", topZ - startZ, single));
            if (endState == kSlot || physics != static_cast<int>(Classes::EPhysics::PHYS_Walking))
                p.Problem("the move didn't hand over to the game's moves on landing");

            // The slot put back: the jump as before
            OnGameThread([&]
            {
                if (auto *pawn = game::Pawn()) pawn->Moves[kSlot] = static_cast<Classes::UTdMove *>(original);
            });
            const float again = StandingJump();
            s.notes.push_back(fmt::format("slot {} put back: a jump {:.0f} (before {:.0f})", kSlot, again, single));
            if (std::fabs(again - single) > 5.f) p.Problem("the jump isn't the same after the slot was put back");
            p.Check(1, true);
            End(s);
        }

        // Step 8, the plan's Scenario B: tests/mods/double-jump (Lua). A macro jumps and, at the top, presses the mod's input
        // action (SpaceBar, through the engine's input like any key a TAS replays); the mod starts its own move, which goes
        // higher than a single jump (measured in the same run with the module off), runs its start, tick and stop callbacks,
        // and hands over to the game's moves on landing. Off: the same macro gives the single jump exactly, and the move's slot
        // is empty again.
        std::string DoubleJumpShared(const char *key)
        {
            char v[64]{};
            mirage::mods::game_api::ShareGet("double-jump", key, v, sizeof v);
            return v;
        }

        struct JumpRun
        {
            float height = 0.f;
            std::vector<int> states;
            bool walking = false; // Back on the ground in the game's walking move
        };

        // A jump (the player's own jump key, a tap), then `actionKey` tapped at its top (rising no more)
        JumpRun JumpThenPress(const std::string &jumpKey, const std::string &actionKey)
        {
            JumpRun r;
            WaitGrounded();
            float startZ = 0.f, topZ = 0.f;
            OnGameThread([&]
            {
                if (auto *pawn = game::Pawn()) startZ = topZ = pawn->Location.Z;
            });
            bool pressed = false;
            const auto sample = [&]
            {
                auto *pawn = game::Pawn();
                if (!pawn) return;
                topZ = std::max(topZ, pawn->Location.Z);
                const int st = static_cast<int>(pawn->MovementState.GetValue());
                if (r.states.empty() || r.states.back() != st) r.states.push_back(st);
            };
            HoldKey(jumpKey, 0.05, sample);
            const double t0 = GameSeconds();
            while (!g_aborted && GameSeconds() - t0 < 3.0)
            {
                bool apex = false, down = false;
                OnGameThread([&]
                {
                    sample();
                    if (auto *pawn = game::Pawn())
                    {
                        apex = !pressed && pawn->Location.Z > startZ + 20.f && pawn->Velocity.Z <= 0.f;
                        down = pressed && pawn->Physics == Classes::EPhysics::PHYS_Walking;
                    }
                }, 1.0);
                if (apex)
                {
                    pressed = true;
                    HoldKey(actionKey, 0.05, sample);
                }
                if (down) break;
                WaitTicks(1);
            }
            WaitGrounded();
            WaitTicks(5);
            OnGameThread([&]
            {
                sample();
                if (auto *pawn = game::Pawn())
                    r.walking = pawn->Physics == Classes::EPhysics::PHYS_Walking && pawn->MovementState ==
                                Classes::EMovement::MOVE_Walking;
            });
            r.height = topZ - startZ;
            return r;
        }

        void TestCustomMove()
        {
            Step &s = Begin("Mirage custom move");
            Probe p(s);
            Module *m = modules::Find("Double Jump (test)");
            if (!m)
            {
                p.Problem("the Double Jump (test) module is missing (tests/mods/double-jump)");
                End(s);
                return;
            }
            WaitPlayerReady(10.0);
            std::string jumpKey;
            OnGameThread([&] { jumpKey = KeyFor(game::Controller(), "GBA_Jump", "SpaceBar"); });
            const std::string actionKey = "SpaceBar"; // The mod's [actions.double_jump] key
            const auto num = [](const char *k)
            {
                return static_cast<int>(util::ParseFloatOr(DoubleJumpShared(k).c_str(), 0.f));
            };
            const auto path = [](const JumpRun &r)
            {
                std::string t;
                for (int x: r.states) t += (t.empty() ? "" : " > ") + std::to_string(x);
                return t;
            };

            // The game's own: the macro with the module off
            const JumpRun before = JumpThenPress(jumpKey, actionKey);
            const unsigned actionsBefore = mirage::actions::Delivered();

            OnRenderThread([m] { m->SetEnabled(true); });
            WaitFor(10.0, [&] { return num("move") > 0; });
            const int slot = num("move");
            if (slot <= 0)
            {
                p.Problem("the mod's move wasn't registered (the log says why)");
                OnRenderThread([m] { m->SetEnabled(false); });
                End(s);
                return;
            }
            mirage::moves::ResetStats();
            const JumpRun dj = JumpThenPress(jumpKey, actionKey);
            const auto cost = mirage::moves::Stats();
            const bool inMove = std::find(dj.states.begin(), dj.states.end(), slot) != dj.states.end();
            s.notes.push_back(fmt::format(
                "off: the macro jumps {:.0f} (moves {}); on: the mod's move in slot {}: {:.0f} high (moves {}), "
                "started {}, callbacks start {} tick {} stop {}, actions seen {} (refused on the ground {}), "
                "landed walking {}", before.height, path(before), slot, dj.height, path(dj),
                DoubleJumpShared("started"),
                num("starts"), num("ticks"), num("stops"), num("actions"), num("refused"), dj.walking));
            if (mirage::actions::Delivered() == actionsBefore) p.Problem(
                "no input action reached the mod (runtime/actions)");
            if (!inMove) p.Problem("the player never was in the mod's move");
            if (dj.height < before.height + 100.f)
                p.Problem(fmt::format("the double jump got {:.0f} high, not well over the single {:.0f}", dj.height,
                                      before.height));
            if (num("starts") != 1 || num("stops") != 1 || num("ticks") < 1)
                p.Problem(fmt::format("the move's callbacks: start {}, tick {}, stop {} (one start, ticks, one stop)",
                                      num("starts"), num("ticks"), num("stops")));
            if (!dj.walking) p.Problem("the move didn't hand over to the game's walking move on landing");
            s.notes.push_back("the move's animation as it started: '" + DoubleJumpShared("anim") + "'");
            s.notes.push_back(fmt::format(
                "the move's tick (the Lua callback): {} calls, {:.1f} us on average, {:.1f} us at most", cost.calls,
                cost.calls ? cost.totalUs / cost.calls : 0.0, cost.maxUs));
#ifdef NDEBUG
            if (cost.calls && cost.totalUs / cost.calls > 30.0) p.Problem(
                fmt::format("a Lua move's tick takes {:.1f} us (target 30)", cost.totalUs / cost.calls));
#endif
            if (DoubleJumpShared("anim") != "SpringBoardLeftLeg") p.Problem(
                "the move's animation wasn't playing as it started");

            // The action on another key (the mod manager's rebinding, saved in the mod's config.toml): SpaceBar no longer reaches
            // it, F does the double jump; put back on mod.toml's key
            const auto onKey = [](const char *key, int modifiers = 0)
            {
                for (const auto &[mod, action]: mirage::mods::ActionsForKey(key, modifiers))
                    if (mod == "double-jump" && action == "double_jump") return true;
                return false;
            };
            const bool rebound = mirage::mods::SetActionKey("double-jump", "double_jump", "F");
            const bool spaceOff = !onKey("spacebar"), fOn = onKey("f");
            const JumpRun onF = JumpThenPress(jumpKey, "F");
            const bool fJumped = std::find(onF.states.begin(), onF.states.end(), slot) != onF.states.end();
            const bool chord = mirage::mods::SetActionKey("double-jump", "double_jump", "Ctrl+F") &&
                               !onKey("f") && onKey("f", keys::kCtrl);
            if (!chord) p.Problem("the action did not require its Ctrl modifier");
            mirage::mods::SetActionKey("double-jump", "double_jump", "");
            const bool back = onKey("spacebar") && !onKey("f");
            s.notes.push_back(fmt::format(
                "rebound to F: saved {}, SpaceBar off it {}, F on it {}; F at the top: {:.0f} high (moves {}); put back on "
                "SpaceBar {}", rebound, spaceOff, fOn, onF.height, path(onF), back));
            if (!rebound || !spaceOff || !fOn) p.Problem("the action couldn't be put on another key");
            else if (!fJumped) p.Problem("the action on F didn't start the move");
            if (!back) p.Problem("the action didn't go back to mod.toml's key");

            // Off: the same macro is the game's jump again, and the slot is empty
            OnRenderThread([m] { m->SetEnabled(false); });
            WaitFor(10.0, [] { return !DoubleJumpShared("reverted").empty(); });
            WaitTicks(3);
            bool slotEmpty = false;
            OnGameThread([&]
            {
                if (auto *pawn = game::Pawn())
                    slotEmpty = slot < static_cast<int>(pawn->Moves.Num()) && !pawn->Moves[slot];
            });
            const JumpRun after = JumpThenPress(jumpKey, actionKey);
            s.notes.push_back(fmt::format(
                "off again (reverted {}): the macro jumps {:.0f} (moves {}); slot {} empty: {}",
                DoubleJumpShared("reverted"),
                after.height, path(after), slot, slotEmpty));
            if (std::fabs(after.height - before.height) > 5.f)
                p.Problem(fmt::format("off, the jump is {:.0f}, not the game's {:.0f}", after.height, before.height));
            if (std::find(after.states.begin(), after.states.end(), slot) != after.states.end()) p.Problem(
                "off, the player still got into the mod's move");
            if (!slotEmpty) p.Problem("the move's slot isn't empty after the revert");
            p.Check(1, true);
            End(s);
        }

        // Step 9 (the plan's step 23): the player's AnimSets listed (both meshes), a known sequence played on the full-body
        // slot through anim_play (the game's PlayCustomAnim): the slot reports it playing, its time runs, and it ends after its
        // length; a sequence the meshes don't have is refused; anim_stop stops a looping one.
        void TestAnimation()
        {
            Step &s = Begin("Mirage animation");
            Probe p(s);
            p.Expect("have no sequence"); // The missing sequence, asked for on purpose
            namespace ga = mirage::mods::game_api;
            WaitPlayerReady(10.0);
            WaitGrounded();
            MirageObject *pawn = nullptr;
            json sets;
            OnGameThread([&]
            {
                pawn = reinterpret_cast<MirageObject *>(game::Pawn());
                if (!pawn) return;
                std::string text(ga::AnimSets(pawn, nullptr, 0) + 1, '\0');
                text.resize(ga::AnimSets(pawn, text.data(), static_cast<uint32_t>(text.size())));
                sets = jc::parse(text);
            });
            if (!pawn || !sets.is_array())
            {
                p.Problem("no player, or anim_sets gave no JSON");
                End(s);
                return;
            }
            // What the meshes have; the sequence to play: the springboard's take-off when the player has it
            std::string summary, pick;
            float pickLength = 0.f;
            int total = 0;
            for (const auto &m: jc::items(sets))
            {
                int seqs = 0;
                std::string names;
                for (const auto &set: jc::items(m, "sets"))
                {
                    seqs += static_cast<int>(jc::items(set, "sequences").size());
                    names += (names.empty() ? "" : ", ") + jc::value(set, "name", std::string()) + " (" +
                            std::to_string(jc::items(set, "sequences").size()) + ")";
                    for (const auto &q: jc::items(set, "sequences"))
                    {
                        const std::string n = jc::value(q, "name", std::string());
                        if (n == "SpringBoardLeftLeg" || (pick.empty() && jc::value(q, "length", 0.f) > 0.3f))
                        {
                            if (pick != "SpringBoardLeftLeg")
                            {
                                pick = n;
                                pickLength = jc::value(q, "length", 0.f);
                            }
                        }
                    }
                }
                total += seqs;
                summary += fmt::format("{}{}: {} sets, {} sequences [{}]", summary.empty() ? "" : "; ",
                                       jc::value(m, "mesh", std::string()),
                                       jc::items(m, "sets").size(), seqs, names);
            }
            s.notes.push_back(summary);
            // Each set's sequences against its package file, read with UnrealLib (here, off the game thread)
            std::string offline;
            for (const auto &m: jc::items(sets))
                for (const auto &set: jc::items(m, "sets"))
                {
                    const std::string setPath = jc::value(set, "path", std::string());
                    std::string why;
                    const int fromFile = mirage::anim::ReadSetSequences(setPath, &why);
                    // Mods' animations (runtime/anim/anim.h Install) are in the game's set but not in its file
                    const int live = static_cast<int>(std::count_if(jc::items(set, "sequences").begin(),
                                                                    jc::items(set, "sequences").end(),
                                                                    [](const auto &q)
                                                                    {
                                                                        return !jc::value(q, "custom", false);
                                                                    }));
                    offline += fmt::format("{}{}: {} in the game, {}", offline.empty() ? "" : "; ", setPath, live,
                                           fromFile >= 0 ? std::to_string(fromFile) + " in the file" : "file: " + why);
                    if (fromFile >= 0 && fromFile != live) p.Problem(
                        fmt::format("{} has {} sequences in the game but {} in its file", setPath, live, fromFile));
                }
            s.notes.push_back("offline: " + offline);
            if (total == 0 || pick.empty())
            {
                p.Problem("the player's meshes list no sequences");
                End(s);
                return;
            }

            // Played: the slot reports it, its time runs, it ends after its length
            int played = 0;
            MirageAnimState st{};
            st.size = sizeof st;
            OnGameThread([&] { played = ga::AnimPlay(pawn, MIRAGE_ANIM_FULL_BODY, pick.c_str(), 1.f, 0.1f, 0.2f, 0); });
            WaitTicks(5);
            OnGameThread([&] { ga::AnimState(pawn, MIRAGE_ANIM_FULL_BODY, &st); });
            const bool startedOk = played == 1 && st.playing && pick == st.sequence;
            const float early = st.position;
            const double t0 = GameSeconds();
            bool ended = false;
            float latest = early;
            while (!g_aborted && GameSeconds() - t0 < pickLength + 1.5)
            {
                MirageAnimState now{};
                now.size = sizeof now;
                OnGameThread([&] { ga::AnimState(pawn, MIRAGE_ANIM_FULL_BODY, &now); });
                if (!now.playing || pick != now.sequence)
                {
                    ended = true;
                    break;
                }
                latest = now.position;
                WaitTicks(1);
            }
            const double took = GameSeconds() - t0;
            s.notes.push_back(fmt::format(
                "played {} ({:.2f} s long): anim_play {}, the slot plays '{}' at {:.2f} s, then at {:.2f} s; ended {} "
                "after {:.2f} s", pick, pickLength, played, st.sequence, early, latest, ended, took));
            if (!startedOk) p.Problem("the slot doesn't report the sequence playing after anim_play");
            if (latest <= early) p.Problem("the sequence's time didn't advance");
            if (!ended) p.Problem("the sequence didn't end after its length");

            // Refused: a sequence the meshes don't have
            int missing = -1;
            OnGameThread([&]
            {
                missing = ga::AnimPlay(pawn, MIRAGE_ANIM_FULL_BODY, "NoSuchSequenceAnywhere", 1.f, 0.1f, 0.1f, 0);
            });
            if (missing != 0) p.Problem("a sequence the meshes don't have wasn't refused");

            // A looping one, stopped
            int looped = 0, stopped = 0;
            MirageAnimState after{};
            after.size = sizeof after;
            OnGameThread([&]
            {
                looped = ga::AnimPlay(pawn, MIRAGE_ANIM_FULL_BODY, pick.c_str(), 1.f, 0.f, 0.f, MIRAGE_ANIM_LOOP);
            });
            const double t1 = GameSeconds();
            while (!g_aborted && GameSeconds() - t1 < pickLength + 0.3) WaitTicks(1);
            MirageAnimState looping{};
            looping.size = sizeof looping;
            OnGameThread([&]
            {
                ga::AnimState(pawn, MIRAGE_ANIM_FULL_BODY, &looping);
                stopped = ga::AnimStop(pawn, MIRAGE_ANIM_FULL_BODY, 0.1f);
            });
            const double t2 = GameSeconds();
            while (!g_aborted && GameSeconds() - t2 < 0.3) WaitTicks(1); // Past its blend out
            OnGameThread([&] { ga::AnimState(pawn, MIRAGE_ANIM_FULL_BODY, &after); });
            s.notes.push_back(fmt::format(
                "looping: still playing after its length {} (looping {}); anim_stop {}: playing after {}",
                looping.playing != 0,
                looping.looping != 0, stopped, after.playing != 0 && pick == after.sequence));
            if (looped != 1 || !looping.playing || !looping.looping) p.Problem(
                "a looping sequence didn't keep playing past its length");
            if (stopped != 1 || (after.playing && pick == after.sequence)) p.Problem("anim_stop didn't stop it");
            p.Check(1, true);
            End(s);
        }

        // Custom animations (runtime/anim/anim.h): tests/mods/anim-test's content animation MirageHandUp is registered and plays by
        // name, moving the first-person left hand from where the idle pose has it; a game sequence baked (posed frame by frame,
        // the bones read back) and installed under a new name plays back the same: baked again, its keys match the original's.
        void TestCustomAnimation()
        {
            Step &s = Begin("Mirage custom animation");
            Probe p(s);
            WaitPlayerReady(10.0);
            WaitGrounded();
            WaitTicks(3); // anim::Tick puts the registered clips on the player
            const auto registered = mirage::anim::Registered();
            if (std::find(registered.begin(), registered.end(),
                          std::pair<std::string, std::string>{"anim-test", "MirageHandUp"}) == registered.end())
                p.Problem("anim-test's MirageHandUp isn't registered (content/animations)");

            // The hand, relative to the pawn, on the first-person mesh
            const auto hand = [&]
            {
                Classes::FVector v{};
                OnGameThread([&]
                {
                    auto *pawn = game::Pawn();
                    if (!pawn || !pawn->Mesh1p) return;
                    mirage::call::Params c(pawn->Mesh1p, "GetBoneLocation");
                    c.SetName("BoneName", "LeftHand");
                    c.Set("Space", std::int32_t{0});
                    if (mirage::call::Call(pawn->Mesh1p, c)) c.GetRaw("ReturnValue", &v, sizeof v);
                    v.X -= pawn->Location.X;
                    v.Y -= pawn->Location.Y;
                    v.Z -= pawn->Location.Z;
                });
                return v;
            };
            const auto distance = [](const Classes::FVector &a, const Classes::FVector &b)
            {
                return std::sqrt((a.X - b.X) * (a.X - b.X) + (a.Y - b.Y) * (a.Y - b.Y) + (a.Z - b.Z) * (a.Z - b.Z));
            };
            const int fullBody = mirage::anim::SlotFromName("FullBody");
            const Classes::FVector idle = hand();
            std::string error;
            bool played = false;
            OnGameThread([&]
            {
                played = mirage::anim::Play(game::Pawn(), fullBody, "MirageHandUp", 1.f, 0.f, 0.f, true, false,
                                            &error);
            });
            const double t = GameSeconds();
            while (!g_aborted && GameSeconds() - t < 0.3) WaitTicks(1);
            const Classes::FVector up = hand();
            OnGameThread([&] { mirage::anim::Stop(game::Pawn(), fullBody, 0.f); });
            s.notes.push_back(fmt::format("MirageHandUp: played {} {}; the hand moved {:.1f} from idle", played, error,
                                          distance(idle, up)));
            if (!played) p.Problem("MirageHandUp didn't play: " + error);
            else if (distance(idle, up) < 10.f) p.Problem("MirageHandUp didn't move the hand");

            // A game sequence baked, installed under a new name and baked again: the same keys
            mirage::anim::Clip original, copy;
            bool baked = false, installed = false, again = false;
            OnGameThread([&]
            {
                baked = mirage::anim::Bake(game::Pawn(), "SpringBoardLeftLeg", 20, &original, &error);
                if (!baked) return;
                mirage::anim::Clip c = original;
                c.name = "MirageBakedCopy";
                installed = mirage::anim::Install(game::Pawn(), c, &error);
                if (installed) again = mirage::anim::Bake(game::Pawn(), "MirageBakedCopy", 20, &copy, &error);
            });
            if (!baked || !installed || !again)
            {
                p.Problem(fmt::format("bake / install / bake again: {} {} {}: {}", baked, installed, again, error));
                End(s);
                return;
            }
            float worstPos = 0.f, worstDot = 1.f;
            int bones = 0, moving = 0;
            for (const auto &[mesh, keys]: original.meshes)
            {
                const auto other = copy.meshes.find(mesh);
                if (other == copy.meshes.end())
                {
                    p.Problem("the copy has no " + mesh);
                    continue;
                }
                for (const auto &[bone, k]: keys)
                {
                    const auto o = other->second.find(bone);
                    if (o == other->second.end()) continue;
                    ++bones;
                    if (k.pos.size() > 1 || k.rot.size() > 1) ++moving;
                    for (int f = 0; f < original.frames; ++f)
                    {
                        const auto &a = k.pos[std::min<std::size_t>(f, k.pos.size() - 1)];
                        const auto &b = o->second.pos[std::min<std::size_t>(f, o->second.pos.size() - 1)];
                        worstPos = std::max(worstPos, std::sqrt(
                                                (a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (
                                                    a[2] - b[2]) * (a[2] - b[2])));
                        const auto &q = k.rot[std::min<std::size_t>(f, k.rot.size() - 1)];
                        const auto &r = o->second.rot[std::min<std::size_t>(f, o->second.rot.size() - 1)];
                        worstDot = std::min(worstDot, std::abs(q[0] * r[0] + q[1] * r[1] + q[2] * r[2] + q[3] * r[3]));
                    }
                }
            }
            s.notes.push_back(fmt::format(
                "SpringBoardLeftLeg baked ({:.2f} s, {} meshes): {} bones, {} moving; copy baked again: worst position {:.2f}, "
                "worst rotation dot {:.5f}", original.length, original.meshes.size(), bones, moving, worstPos,
                worstDot));
            if (moving == 0) p.Problem("the bake held every bone still: the slot didn't pose the mesh");
            if (worstPos > 1.f || worstDot < 0.999f) p.Problem("the installed copy doesn't play back what was baked");

            // A clip named like a game sequence stands in for it while its mod is registered (mods/beta-faith's
            // animations): SpringBoardLeftLeg twice as long with the left hand held turned, then the game's own again
            const auto springBoard = [&]() -> Classes::UAnimSequence *
            {
                Classes::UAnimSequence *found = nullptr;
                auto *pawn = game::Pawn();
                if (pawn && pawn->Mesh1p)
                    for (std::size_t a = 0; a < pawn->Mesh1p->AnimSets.Num(); ++a)
                        if (auto *set = pawn->Mesh1p->AnimSets[a])
                            for (std::size_t i = 0; i < set->Sequences.Num(); ++i)
                                if (auto *q = set->Sequences[i]; q && q->SequenceName.GetName() == "SpringBoardLeftLeg")
                                    found = q;
                return found;
            };
            const std::array<float, 4> turned{0.f, 0.f, 0.70711f, 0.70711f};
            mirage::anim::Clip stand = original;
            stand.length = original.length * 2.f;
            stand.meshes["Mesh1p"]["LeftHand"].rot = {turned};
            struct Seen
            {
                float length = 0.f;
                int raw = -1;
            };
            const auto look = [&]
            {
                Seen v;
                OnGameThread([&]
                {
                    if (auto *q = springBoard())
                    {
                        v.length = q->SequenceLength;
                        v.raw = static_cast<int>(q->RawAnimData.Num());
                        spdlog::info("[anim-debug] look {} raw {} len {}", (const void*)q, v.raw, v.length);
                    }
                });
                return v;
            };
            const Seen before = look();
            OnGameThread([&] { mirage::anim::Register("selftest-override", {stand}); });
            WaitTicks(3); // anim::Tick installs it
            const Seen during = look();
            mirage::anim::Clip over;
            bool bakedOver = false;
            OnGameThread([&]
            {
                bakedOver = mirage::anim::Bake(game::Pawn(), "SpringBoardLeftLeg", 5, &over, &error);
            });
            OnGameThread([&] { mirage::anim::Unregister("selftest-override"); });
            const Seen after = look();
            float handDot = 0.f;
            if (bakedOver)
                if (const auto m = over.meshes.find("Mesh1p"); m != over.meshes.end())
                    if (const auto h = m->second.find("LeftHand"); h != m->second.end() && !h->second.rot.empty())
                    {
                        const auto &q = h->second.rot.front();
                        handDot = std::abs(q[0] * turned[0] + q[1] * turned[1] + q[2] * turned[2] + q[3] * turned[3]);
                    }
            s.notes.push_back(fmt::format(
                "override SpringBoardLeftLeg: length {:.2f} s, {} raw tracks; registered {:.2f} s, {} raw tracks, left "
                "hand dot {:.4f} (baked {} {}); unregistered {:.2f} s, {} raw tracks", before.length, before.raw,
                during.length, during.raw, handDot, bakedOver, error, after.length, after.raw));
            if (std::abs(during.length - stand.length) > 0.01f || during.raw <= 0)
                p.Problem("a clip named like a game sequence didn't stand in for it");
            else if (handDot < 0.999f) p.Problem("the overridden sequence doesn't play the clip's keys");
            if (after.length != before.length || after.raw != before.raw)
                p.Problem("unregistering didn't give the game's sequence back its own keys");
            End(s);
        }

        // The Animation Browser (features/misc/animation_browser.h): it lists the player's sequences, and one it plays is the
        // sequence on the full-body slot (the window's default) until Stop takes it off.
        void TestAnimationBrowser()
        {
            Step &s = Begin("Mirage animation browser");
            Probe p(s);
#if !MIRAGE_FEATURE_ANIMATION_BROWSER
            p.Problem("built without the Animation Browser feature");
#else
            WaitPlayerReady(10.0);
            WaitGrounded();
            std::vector<std::string> names;
            OnGameThread([&] { names = animation_browser::Refresh(); });
            s.notes.push_back(fmt::format("{} animations listed", names.size()));
            if (names.size() < 50)
            {
                p.Problem(fmt::format("only {} animations listed for the player", names.size()));
                End(s);
                return;
            }
            const std::string pick = std::find(names.begin(), names.end(), "SpringBoardLeftLeg") != names.end()
                                         ? "SpringBoardLeftLeg"
                                         : names.front();
            std::string error;
            bool played = false;
            OnGameThread([&] { played = animation_browser::Play(pick, &error); });
            if (!played) p.Problem("playing " + pick + " failed: " + error);
            mirage::anim::State st;
            OnGameThread([&] { st = mirage::anim::Get(game::Pawn(), mirage::anim::SlotFromName("FullBody")); });
            if (st.sequence != pick) p.Problem(fmt::format("the full-body slot plays '{}', not {}", st.sequence, pick));
            OnGameThread([&]
            {
                animation_browser::Stop();
                st = mirage::anim::Get(game::Pawn(), mirage::anim::SlotFromName("FullBody"));
            });
            if (st.playing && st.sequence == pick) p.Problem("Stop didn't stop it");
#endif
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

        void TestMovementTuning()
        {
            Step &s = Begin("Mirage movement tuning");
            Probe p(s);
            Module *m = modules::Find("Movement Tuning (test)");
            if (!m)
            {
                p.Problem("the Movement Tuning (test) module is missing (tests/mods/movement-tuning)");
                End(s);
                return;
            }
            struct Value
            {
                const char *move; // A TdMove class in the pawn's Moves, or nullptr: the pawn itself
                const char *property;
                float tuned;
            };
            const Value values[] = {
                {"TdMove_Jump", "BaseJumpZ", 945.f}, {"TdMove_Jump", "JumpAddXY", 300.f},
                {nullptr, "SprintVelocity", 900.f}, {nullptr, "RunVelocity", 700.f},
                {"TdMove_WallRun", "WallRunningMinSpeed", 150.f}
            };
            // The live values: the player's move objects (TdPawn.Moves) and pawn
            const auto read = [&]
            {
                std::vector<float> out(std::size(values), -1.f);
                OnGameThread([&]
                {
                    auto *pawn = static_cast<Classes::ATdPawn *>(game::Pawn());
                    if (!pawn) return;
                    for (std::size_t i = 0; i < std::size(values); ++i)
                    {
                        Classes::UObject *o = pawn;
                        if (values[i].move)
                        {
                            o = nullptr;
                            for (std::size_t k = 0; k < pawn->Moves.Num(); ++k)
                                if (auto *mv = pawn->Moves[k];
                                    mv && mv->Class && mv->Class->GetName() == values[i].move) o = mv;
                        }
                        if (o) out[i] = mirage::reflect::GetFloat(
                                   mirage::reflect::Resolve(o->Class, o, values[i].property));
                    }
                });
                return out;
            };
            const auto set = [&](bool on)
            {
                OnRenderThread([m, on] { m->SetEnabled(on); });
                return WaitFor(5.0, [&]
                {
                    const auto now = read();
                    return on ? now[0] == values[0].tuned : now[0] != values[0].tuned;
                });
            };
            // Every jump from the same place: only the player's location put back (a save state would put the move objects'
            // properties back too, the tuning with them)
            Classes::FVector start{};
            const auto jump = [&]
            {
                OnGameThread([&]
                {
                    if (auto *pawn = game::Pawn())
                    {
                        pawn->Location = start;
                        pawn->Velocity = Classes::FVector{};
                    }
                });
                WaitGrounded();
                return StandingJump();
            };
            set(false);
            WaitGrounded();
            OnGameThread([&] { if (auto *pawn = game::Pawn()) start = pawn->Location; });
            const std::vector<float> game = read();
            const float normal = jump();

            if (!set(true)) p.Problem("the mod's values didn't reach the player's move objects");
            const std::vector<float> tuned = read();
            for (std::size_t i = 0; i < std::size(values); ++i)
                if (tuned[i] != values[i].tuned)
                    p.Problem(fmt::format("on: {}.{} is {}, not the mod's {}",
                                          values[i].move ? values[i].move : "TdPlayerPawn",
                                          values[i].property, tuned[i], values[i].tuned));
            MirageMovement mv{};
            mv.size = sizeof mv;
            int got = 0;
            OnGameThread([&] { got = mirage::mods::game_api::MovementGet(&mv); });
            if (!got || !mv.move_object) p.Problem("movement_get didn't report the player's move");
            const float high = jump();

            set(false);
            const std::vector<float> back = read();
            for (std::size_t i = 0; i < std::size(values); ++i)
                if (back[i] != game[i])
                    p.Problem(fmt::format("off: {}.{} is {}, not the game's {}",
                                          values[i].move ? values[i].move : "TdPlayerPawn",
                                          values[i].property, back[i], game[i]));
            const float after = jump();

            // A jump's height goes with its upward speed squared: the mod's 945 against the game's BaseJumpZ
            const float expected = game[0] > 0.f
                                       ? normal * (values[0].tuned / game[0]) * (values[0].tuned / game[0])
                                       : 0.f;
            s.notes.push_back(fmt::format(
                "standing jump: {:.0f} (BaseJumpZ {:.0f}), tuned {:.0f} (expected about {:.0f}), off again "
                "{:.0f}; movement_get: move {}, previous {}, physics {}", normal, game[0], high, expected,
                after, mv.move, mv.previous_move, mv.physics));
            if (normal <= 10.f) p.Problem("the player didn't jump");
            else
            {
                if (high < expected * 0.75f || high > expected * 1.25f)
                    p.Problem(fmt::format("tuned, the jump reached {:.0f}, not about {:.0f}", high, expected));
                if (std::fabs(after - normal) > normal * 0.1f) p.Problem(
                    fmt::format("off again, the jump is {:.0f}, not {:.0f}", after, normal));
            }
            WaitGrounded();
            // The transition record (movement_transitions): the jumps above are in it, named from the engine's EMovement
            {
                std::string text(mirage::mods::game_api::MovementTransitions(nullptr, 0) + 1, '\0');
                text.resize(std::min<std::size_t>(
                    mirage::mods::game_api::MovementTransitions(text.data(), static_cast<std::uint32_t>(text.size())),
                    text.size() - 1));
                const json list = jc::parse(text);
                int jumps = 0, named = 0;
                std::string sample;
                for (const auto &t: jc::items(list))
                {
                    const std::string to = jc::value(t, "to_name", "");
                    named += !to.empty();
                    if (to == "MOVE_Jump")
                    {
                        ++jumps;
                        if (sample.empty()) sample = jc::value(t, "from_name", "") + " -> " + to + fmt::format(
                                                         " (tick {})", jc::value(t, "tick", 0ull));
                    }
                }
                const std::size_t total = list.is_array() ? list.size() : 0;
                s.notes.push_back(fmt::format("transition record: {} entries, {} named, {} into MOVE_Jump (e.g. {})",
                                              total, named, jumps, sample));
                if (jumps < 3) p.Problem(
                    fmt::format("the transition record has {} jumps, not the 3 jumped here", jumps));
                if (named != static_cast<int>(total)) p.Problem("some transitions have no move name");
            }
            p.Check(1, true);
            End(s);
        }

        // The engine's symbols and hooks by symbol (step 2 of the next ten steps): every pattern of runtime/engine/symbols.toml is
        // found, exactly once; the names the runtime's code works out are there too. tests/mods/hook-symbol detours
        // StaticLoadObject by name and counts the calls; with its Crash setting on, the next call faults in its detour: the load
        // still works (the guard goes on in the real function), the mod is stopped and named, and the game goes on.
        void TestEngineSymbols()
        {
            Step &s = Begin("Mirage engine symbols");
            Probe p(s);
            namespace mm = mirage::mods;
            int fromToml = 0, provided = 0;
            for (const auto &sym: mirage::symbols::List())
            {
                if (sym.provided)
                {
                    ++provided;
                    continue;
                }
                ++fromToml;
                if (!sym.address) p.Problem(sym.name + " wasn't found: " + sym.problem);
                else if (sym.matches != sym.expected)
                    p.Problem(fmt::format("{} matches in {} places, not the {} symbols.toml says", sym.name,
                                          sym.matches, sym.expected));
            }
            for (const char *name: {"FrameTiming", "PreDeath", "PostDeath", "GConfig", "GMalloc"})
                if (!mirage::symbols::Find(name)) p.Problem(std::string("the runtime's code didn't provide ") + name);
            s.notes.push_back(fmt::format("{} symbols from symbols.toml, {} provided by the runtime's code", fromToml,
                                          provided));
            if (const std::uintptr_t n = mirage::symbols::Find("UObject::execNew"))
                s.notes.push_back(fmt::format("UObject::execNew at MirrorsEdge.exe+{:#x}",
                                              n - reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr))));

            Module *m = modules::Find("Hook (symbol)");
            if (!m)
            {
                p.Problem("the Hook (symbol) module is missing (tests/mods/hook-symbol)");
                End(s);
                return;
            }
            const auto calls = [m]
            {
                auto *v = dynamic_cast<ctl::Value<int> *>(m->FindSetting("Calls"));
                return v ? v->Get() : -1;
            };
            const auto load = []
            {
                Classes::UObject *o = nullptr;
                OnGameThread([&] { o = mirage::classes::LoadByName("Engine.Actor", Classes::UClass::StaticClass()); });
                return o;
            };
            OnRenderThread([m] { m->SetEnabled(true); });
            WaitTicks(2);
            void *target = mirage::symbols::Find<void>("StaticLoadObject");
            if (mirage::detours::Chain(target).empty()) p.Problem(
                "hook-symbol's detour of StaticLoadObject isn't on it");
            const int before = calls();
            if (!load()) p.Problem("StaticLoadObject didn't load Engine.Actor through the detour");
            if (calls() <= before) p.Problem("hook-symbol's detour didn't see the call");
            // Its mid-function hook inside StaticLoadObject, where the function reads its Name: it saw "Engine.Actor"
            if (auto *mid = dynamic_cast<ctl::Value<int> *>(m->FindSetting("Mid calls")); !mid || mid->Get() < 1)
                p.Problem("hook-symbol's mid-function hook didn't see the load of Engine.Actor (its registers)");

            // The fault: the load goes on in the real function, the mod is named, its detour is gone
            p.Expect("[mod hook-symbol] CRASHED");
            if (auto *crash = dynamic_cast<ctl::Value<bool> *>(m->FindSetting("Crash"))) OnRenderThread([crash]
            {
                crash->Set(true);
            });
            if (!load()) p.Problem(
                "with the detour faulting, StaticLoadObject didn't load Engine.Actor (the guard didn't go on)");
            const auto named = []
            {
                for (const auto &i: mm::List())
                    if (i.id == "hook-symbol") return i.problem;
                return std::string("hook-symbol not found");
            };
            if (!WaitFor(5.0, [&] { return named().find("its detour of StaticLoadObject") != std::string::npos; }))
                p.Problem("the mod wasn't stopped and named for its detour: " + named());
            else s.notes.push_back("hook-symbol: " + named());
            // Named first, then its hooks removed (both on the game thread): the chain empties right after
            if (!WaitFor(5.0, [&] { return mirage::detours::Chain(target).empty(); }))
                p.Problem("the faulted detour is still on StaticLoadObject");
            if (!load()) p.Problem("after the fault, StaticLoadObject doesn't load any more");
            const auto ticks = Ticks();
            WaitTicks(3);
            if (Ticks() == ticks) p.Problem("the game stopped after the detour's fault");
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

        // The cache system (core/cache/cache_evict.h, core/cache/cache_sched.h, game/object_query.h): the object index is built in slices by
        // the cache scheduler; its answers are the same as a scan of the whole object list, and faster (timed here against the
        // scans it replaced); the actor cache reads the levels' own actor lists; everything is under the eviction manager.
        // The memory manager (runtime/mem): it measures the process and its address space, finds a leak made on purpose, answers
        // simulated pressure (caches to their floor, handlers called, recovery after) and costs little per step.
        void TestMemoryManager()
        {
            Step &s = Begin("Memory manager");
            Probe p(s);
            namespace mm = mirage::mem;
            char line[240];

            // 1. Measurements: an address space walk finished, the process read
            if (!WaitFor(15.0, [] { return mm::GetStatus().address.complete; })) p.Problem(
                "no address space walk finished in 15 s");
            mm::Status st = mm::GetStatus();
            if (st.process.privateBytes == 0) p.Problem("the process's memory was not read");
            std::snprintf(line, sizeof line,
                          "address space: %.0f MB free, largest block %.0f MB, fragmentation %.2f, %zu regions walked in %.2f ms",
                          st.address.free.totalFree / 1048576.0, st.address.free.largestFree / 1048576.0,
                          st.address.free.Index(), st.address.regions,
                          st.address.walkMs);
            s.notes.push_back(line);
            std::snprintf(line, sizeof line, "pressure %s; menu heap %.1f MB; %zu Lua mods measured",
                          mm::LevelName(st.level),
                          st.heap.live / 1048576.0, st.modLua.size());
            s.notes.push_back(line);

            // 2. A leak made on purpose, found by its stack; what was freed is not reported
            std::vector<char *> leaked;
            mm::sampler::Report leak;
            {
                mm::LeakCheck check;
                for (int i = 0; i < 3; ++i) leaked.push_back(new char[1000]);
                for (int i = 0; i < 50; ++i) delete[] new char[500];
                leak = check.Finish();
            }
            if (leak.liveBytes < 3000) p.Problem(
                "the leak check found " + std::to_string(leak.liveBytes) + " bytes, not the 3,000 left on purpose");
            if (leak.liveBytes > 3000 + 2048) p.Problem(
                "the leak check found " + std::to_string(leak.liveBytes) + " bytes: freed blocks counted too");
            if (leak.sites.empty() || leak.sites[0].frames.empty()) p.Problem("the leak has no call stack");
            else s.notes.push_back("leak found at " + mm::sampler::Describe(leak.sites[0].frames[0]));
            for (char *c: leaked) delete[] c;
            if (mm::sampler::CurrentMode() != mm::Configured().tracking) p.Problem(
                "the leak check didn't put the tracking mode back");

            // 3. Simulated pressure: handlers run, caches go to their floor, then come back
            // ("Ended": any level under High after it; this machine may sit at Elevated on its own, e.g. little commit left)
            struct Seen
            {
                std::atomic<int> high{0}, normal{0};
            } seen;
            const int handler = mm::AddPressureHandler("self-test", 0, [&seen](mm::Level level, bool)
            {
                if (level >= mm::Level::High) ++seen.high;
                else if (seen.high.load() > 0) ++seen.normal;
                return std::size_t{0};
            });
            const mm::Config cfg = mm::Configured();
            const std::size_t budgetBefore = cache::Evictions().Budget();
            if (!cfg.act) s.notes.push_back("the Memory module isn't acting (switched off): pressure checks skipped");
            else
            {
                mm::SimulatePressure(mm::Level::High, 3.0);
                if (!WaitFor(5.0, [&] { return seen.high.load() > 0; })) p.Problem(
                    "simulated High pressure never reached the handlers");
                // High halves the budget each second (gradual: no single long frame); 3 s of it takes 16 MB to 2 MB or the floor
                if (!WaitFor(3.5, [&]
                {
                    return cache::Evictions().Budget() <= std::max(cfg.cacheMin, budgetBefore / 4);
                }))
                    p.Problem("under High pressure the cache budget is still " + std::to_string(
                                  cache::Evictions().Budget() >> 20) + " MB");
                if (!WaitFor(10.0, [&] { return seen.normal.load() > 0; }))
                    p.Problem(
                        std::string("the handlers were not told the pressure ended (level now ") + mm::LevelName(
                            mm::GetStatus().level) + ": " +
                        mm::GetStatus().reason + ")");
                if (!WaitFor(30.0, [&] { return cache::Evictions().Budget() >= std::min(budgetBefore, cfg.cacheMax); }))
                    p.Problem("the cache budget didn't come back after the pressure (" + std::to_string(
                                  cache::Evictions().Budget() >> 20) + " MB)");
                st = mm::GetStatus();
                if (st.actions == 0) p.Problem("no pressure action was counted");
            }
            mm::RemovePressureHandler(handler);

            // 4. A trim on request, pools and arenas in the report, the mods' API
            {
                mm::SyncObjectPool<std::array<int, 16> > pool("self-test pool");
                std::vector<std::array<int, 16> *> made;
                for (int i = 0; i < 500; ++i) made.push_back(pool.Create());
                for (auto *m: made) pool.Destroy(m);
                mm::Scratch scratch;
                (void) scratch.Array<int>(4096);
                const std::string report = mm::Report(false);
                for (const char *part: {
                         "Pressure:", "Address space:", "Menu heap:", "Profiler:", "self-test pool", "Caches:"
                     })
                    if (report.find(part) == std::string::npos) p.Problem(
                        std::string("the report has no \"") + part + "\"");
                mm::RequestTrim();
                if (!WaitFor(5.0, [&] { return pool.Stats().slabs <= 1; })) p.Problem(
                    "a requested trim didn't free the pool's empty slabs");
            }
            MirageMemoryStats ms{};
            ms.size = sizeof ms;
            if (mirage::mods::Api()->memory_stats(nullptr, &ms) != 1 || ms.process_private == 0) p.Problem(
                "memory_stats gave nothing");

            // 5. Its own cost
            st = mm::GetStatus();
            // Steady state first: a few steps with nothing to do after the trim above
            WaitFor(4.0, [] { return false; });
            st = mm::GetStatus();
            std::snprintf(line, sizeof line,
                          "game thread step %.3f ms now, %.3f average, %.3f max (an action: caches enforced, mods told); monitor pass %.2f ms (max %.2f, own thread); malloc %.0f ns average (timed 1 in %u)",
                          st.stepMs, st.avgStepMs, st.maxStepMs, st.monitorMs, st.maxMonitorMs,
                          mm::ReadTiming(true).averageNs, mm::kTimingEvery);
            s.notes.push_back(line);
            s.notes.push_back(
                std::string("pressure ") + mm::LevelName(st.level) + (st.reason.empty() ? "" : ": " + st.reason));
            if (st.stepMs > 1.0) p.Problem(
                "a manager step with nothing to do took " + std::to_string(st.stepMs) +
                " ms on the game thread (budget 1 in debug)");
            if (st.maxStepMs > 10.0) p.Problem(
                "a manager action took " + std::to_string(st.maxStepMs) +
                " ms on the game thread (budget 10 in debug)");
            End(s);
        }

        // The crash reporter, the event bus and background tasks as wired in the game, and the reflection
        // path cache measured against parsing every path.
        namespace crash_test
        {
            // A real access violation, caught: its exception pointers are copied for the report (the copies outlive the handler)
            EXCEPTION_RECORD g_record;
            CONTEXT g_context;

            int Filter(EXCEPTION_POINTERS *ep)
            {
                g_record = *ep->ExceptionRecord;
                g_context = *ep->ContextRecord;
                return EXCEPTION_EXECUTE_HANDLER;
            }

            // A thread that crashes for real (nothing catches it): the crash window's end-to-end check
            DWORD WINAPI CrashingThread(LPVOID)
            {
                SetThreadDescription(GetCurrentThread(), L"mirage self-test crash");
                volatile int *p = reinterpret_cast<volatile int *>(0x24);
                *p = 1;
                return 0;
            }

            bool Fault()
            {
                __try
                {
                    volatile int *p = reinterpret_cast<volatile int *>(0x10);
                    *p = 1;
                } __except (Filter(GetExceptionInformation()))
                {
                    return true;
                }
                return false;
            }
        }

        void TestCrashReporter()
        {
            Step &s = Begin("Crash reporter");
            Probe p(s);
            namespace fs = std::filesystem;

            // 1. A report from a real (caught) exception: written, with what and where, without ending the game
            {
                diag::ExpectedFault expected; // Not a crash for the crash logger (it would flag the run)
                if (!crash_test::Fault()) p.Problem("the test fault didn't fault");
            }
            EXCEPTION_POINTERS ep{&crash_test::g_record, &crash_test::g_context};
            // With a minidump: written by the helper process (loader/crashdump/), from outside the running game. From inside,
            // dbghelp deadlocked here (the report written, the .dmp left at 0 bytes, the game frozen).
            const std::wstring report = mirage::crash::WriteReport(&ep, "self-test (not a real crash)");
            if (report.empty()) p.Problem("no report was written");
            else
            {
                const std::string text = mirage::crash::ReadReport(fs::path(report));
                for (const char *part: {
                         "What: access violation", "Where: Mirage.dll+", "Access: writing 0x00000010", "Call stack",
                         "Modules ("
                     })
                    if (text.find(part) == std::string::npos) p.Problem(
                        std::string("the report has no \"") + part + "\"");
                std::error_code ec;
                const auto dumpSize = fs::file_size(fs::path(report).replace_extension(".dmp"), ec);
                if (ec || dumpSize < 64 * 1024) p.Problem(
                    "no minidump next to the report (the helper mirage_crashdump.exe)");
                s.notes.push_back(
                    "report: " + fs::path(report).filename().string() + ", " + std::to_string(text.size()) +
                    " bytes; minidump " + std::to_string(ec ? 0 : dumpSize / 1024) + " KB");
            }

            // 1b. The crash handler's analysis in the report: named frames (Mirage.dll has its PDB next to it), the
            // UnrealScript stack's section, the code at the crash; and the same analysis in the crash window's preview
            if (!report.empty())
            {
                const std::string text = mirage::crash::ReadReport(fs::path(report), 256 * 1024);
                for (const char *part: {
                         "Thread: ", "UnrealScript call stack:", "Code at the crash:", "=> ", "Registers:"
                     })
                    if (text.find(part) == std::string::npos) p.Problem(
                        std::string("the report has no \"") + part + "\" (the analysis)");
                crashhandler::Analysis a;
                if (!mirage::crash::LastAnalysis(a)) p.Problem("the reporter kept no analysis");
                else
                {
                    const bool pdb = fs::exists(paths::Dir() / "Mirage.pdb");
                    // Named from the PDB: crash_test::Fault in a debug build. An optimized one folds identical functions together
                    // (/OPT:ICF), so the address may carry another function's name there: a name is what is checked.
#ifdef NDEBUG
                    const bool named = !a.frames.empty() && !a.frames.front().symbol.empty();
#else
                    const bool named = !a.frames.empty() && a.frames.front().symbol.find("Fault") != std::string::npos;
#endif
                    if (pdb && !named)
                        p.Problem("the faulting frame isn't named from the PDB: " + (a.frames.empty()
                                      ? std::string("no frames")
                                      : a.frames.front().Full()));
                    if (a.disasm.empty() || std::none_of(a.disasm.begin(), a.disasm.end(),
                                                         [](const crashhandler::DisasmLine &l) { return l.current; }))
                        p.Problem("no disassembly at the fault");
                    if (a.findings.empty()) p.Problem(
                        "no possible cause for a write to 0x10 (the null pointer analyzer)");
                    s.notes.push_back(
                        "analysis: " + a.where.Full() + ", " + std::to_string(a.frames.size()) + " frames, " +
                        std::to_string(a.findings.size()) + " finding(s)");
                    crashhandler::window::Preview(a, report);
                    if (!WaitFor(5.0, [] { return crashhandler::window::PreviewFrames() >= 3; }))
                        p.Problem("the crash window's preview didn't draw");
                    crashhandler::window::ClosePreview();
                }
                std::error_code ec;
                fs::remove(fs::path(report), ec);
                fs::remove(fs::path(report).replace_extension(".dmp"), ec);
            }

            // 1b'. Names for the game's code: an address a little into a native function is named after it (the table the
            // crash handler builds from the native UFunctions on the game thread)
            {
                std::string expected, got;
                OnGameThread([&]
                {
                    crashhandler::symbols::Refresh();
                    const int funcOffset = mirage::hooks::FuncOffset();
                    auto *fn = game::FindObject<Classes::UFunction>("Function Engine.Actor.Trace");
                    if (!fn || funcOffset <= 0) return;
                    const std::uint32_t func = *reinterpret_cast<const std::uint32_t *>(
                        reinterpret_cast<const char *>(fn) + funcOffset);
                    expected = "Actor.execTrace";
                    got = crashhandler::symbols::Describe(func + 0x10).Full();
                });
                if (expected.empty()) p.Problem(
                    "Engine.Actor.Trace or UFunction::Func wasn't found (the engine names can't be checked)");
                else if (got.find(expected) == std::string::npos) p.Problem(
                    "the game's code isn't named after its native function: " + got);
                else s.notes.push_back("engine names: " + got);
            }

            // 1c. A real crash on a thread of its own: the crash window comes up over the running game, "End this thread" ends
            // that thread, and the game goes on. No minidump for it (it would only slow the run).
            {
                p.Expect("Crash in the menu"); // The crash logger sees the fault first (it is in this DLL)
                p.Expect("the crashed thread"); // The reporter's warning that the thread ended
                mirage::crash::SetFatalDump(false);
                mirage::crash::SetUnattended(false); // This check answers the window itself
                HANDLE t = CreateThread(nullptr, 0, &crash_test::CrashingThread, nullptr, 0, nullptr);
                if (!t) p.Problem("the crashing thread didn't start");
                else
                {
                    if (!WaitFor(20.0, []
                    {
                        return crashhandler::window::Showing() && crashhandler::window::FramesDrawn() >= 3;
                    }))
                        p.Problem("the crash window didn't come up for a crashed thread");
                    crashhandler::window::Choose(crashhandler::window::Action::EndThread);
                    if (WaitForSingleObject(t, 10000) != WAIT_OBJECT_0) p.Problem("the crashed thread didn't end");
                    else
                    {
                        DWORD code = 0;
                        GetExitCodeThread(t, &code);
                        if (code != EXCEPTION_ACCESS_VIOLATION) p.Problem(
                            fmt::format("the crashed thread ended with 0x{:X}", code));
                    }
                    CloseHandle(t);
                    if (crashhandler::window::Showing()) p.Problem("the crash window is still up");
                    crashhandler::Analysis a;
                    if (mirage::crash::LastAnalysis(a))
                    {
                        if (a.threadName.find("mirage self-test crash") == std::string::npos)
                            p.Problem("the crashed thread isn't named: " + a.threadName);
                        s.notes.push_back(
                            "crash window: " + std::to_string(crashhandler::window::FramesDrawn()) + " frames, " + a.
                            threadName);
                    }
                    const auto before = Ticks();
                    WaitTicks(5);
                    if (Ticks() == before) p.Problem("the game stopped after the crashed thread ended");
                }
                mirage::crash::SetFatalDump(true);
                mirage::crash::SetUnattended(true);
            }

            // 2. The event bus and the background tasks, through the game's dispatchers
            std::atomic<bool> onGame{false};
            const DWORD gameThread = []
            {
                DWORD id = 0;
                OnGameThread([&] { id = GetCurrentThreadId(); });
                return id;
            }();
            struct SelfTestPing
            {
                int n;
            };
            auto sub = events::Bus().Subscribe<SelfTestPing>(
                [&](const SelfTestPing &) { onGame = GetCurrentThreadId() == gameThread; },
                {.where = events::Where::GameThread, .owner = "self-test"});
            events::Bus().Publish(SelfTestPing{1});
            if (!WaitFor(3.0, [&] { return onGame.load(); })) p.Problem(
                "a game-thread event handler didn't run on the game thread");
            auto task = tasks::Run([] { return GetCurrentThreadId(); }, {.name = "self-test"});
            std::atomic<bool> continued{false};
            task.Then([&](const DWORD &) { continued = GetCurrentThreadId() == gameThread; }, tasks::On::GameThread);
            if (!task.Wait(5.0) || !task.Ok()) p.Problem("a background task didn't finish: " + task.Error());
            else if (*task.Result() == gameThread) p.Problem("the background task ran on the game thread");
            if (!WaitFor(3.0, [&] { return continued.load(); })) p.Problem(
                "the task's continuation didn't run on the game thread");
            const auto ts = tasks::Snapshot();
            s.notes.push_back(
                std::to_string(ts.workers) + " task workers, " + std::to_string(ts.completed) + " tasks done");

            // 3. The reflection path cache: the same reads, parsed every time against cached (measured on the game thread)
            double uncachedUs = 0.0, cachedUs = 0.0;
            bool same = true;
            OnGameThread([&]
            {
                auto *pawn = game::Pawn();
                if (!pawn) return;
                const char *paths[] = {"Location.Z", "Velocity.X", "Rotation.Yaw", "Health", "Controller.Location.X"};
                constexpr int kRounds = 2000;
                for (int pass = 0; pass < 2; ++pass)
                {
                    mirage::reflect::SetPathCache(pass == 1);
                    const auto t0 = clk::Now();
                    for (int r = 0; r < kRounds; ++r)
                        for (const char *path: paths)
                        {
                            const auto v = mirage::reflect::Resolve(pawn->Class, pawn, path);
                            if (!v && r == 0) same = false;
                        }
                    (pass ? cachedUs : uncachedUs) = clk::Micros(clk::Now() - t0) / (kRounds * 5.0);
                }
                // The same answers both ways
                for (const char *path: paths)
                {
                    mirage::reflect::SetPathCache(false);
                    const auto a = mirage::reflect::Resolve(pawn->Class, pawn, path);
                    mirage::reflect::SetPathCache(true);
                    const auto b = mirage::reflect::Resolve(pawn->Class, pawn, path);
                    if (a.address != b.address || a.member != b.member) same = false;
                }
                mirage::reflect::SetPathCache(true);
            });
            if (!same) p.Problem("the path cache resolved a path differently from parsing it");
            char line[160];
            std::snprintf(line, sizeof line, "path resolve: %.3f us parsed, %.3f us cached (%.1fx)", uncachedUs,
                          cachedUs,
                          cachedUs > 0 ? uncachedUs / cachedUs : 0.0);
            s.notes.push_back(line);
            if (cachedUs > uncachedUs) p.Problem("the path cache is slower than parsing");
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

#if MIRAGE_FEATURE_SCRIPT_EDITOR
#endif

        void TestCacheSystem()
        {
            Step &s = Begin("Cache system");
            Probe p(s);
            // A pass made in slices by the cache scheduler (not one a query made at once)
            if (!WaitFor(20.0, []
            {
                const auto st = game::GetQueryStats();
                return st.passes > st.exactPasses;
            }))
                p.Problem("the cache scheduler didn't complete an object index pass in 20 s");
            const auto ms = [](clk::Ticks t) { return clk::Seconds(t) * 1000.0; };
            char line[240];
            OnGameThread([&]
            {
                const auto &objects = Classes::UObject::GetGlobalObjects();
                // ---- By class: every UFunction
                Classes::UClass *fnClass = Classes::UFunction::StaticClass();
                clk::Ticks t0 = clk::Now();
                std::size_t scanned = 0;
                for (std::size_t i = 0; i < objects.Num(); ++i)
                    if (auto *o = objects.GetByIndex(i); o && o->Class == fnClass) ++scanned;
                const double scanMs = ms(clk::Now() - t0);
                t0 = clk::Now();
                std::size_t indexed = 0;
                for (auto *o: game::ObjectsOf(fnClass)) indexed += o->Class == fnClass;
                const double indexMs = ms(clk::Now() - t0);
                if (indexed != scanned) p.Problem(
                    "ObjectsOf(Function) found " + std::to_string(indexed) + ", a scan " + std::to_string(scanned));
                std::snprintf(line, sizeof line, "by class: %zu functions in %.3f ms (a scan: %.3f ms)", indexed,
                              indexMs, scanMs);
                s.notes.push_back(line);

                // ---- By path: the old fallback built every object's name
                const std::string path = "TdGame.Default__TdPawn";
                t0 = clk::Now();
                Classes::UObject *slow = nullptr;
                for (std::size_t i = 0; i < objects.Num() && !slow; ++i)
                    if (auto *o = objects.GetByIndex(i);
                        o && o->GetName() == "Default__TdPawn" && o->GetPathName() == path) slow = o;
                const double slowMs = ms(clk::Now() - t0);
                t0 = clk::Now();
                Classes::UObject *fast = game::FindByPath(path);
                const double fastMs = ms(clk::Now() - t0);
                if (!slow || fast != slow) p.Problem("FindByPath(" + path + ") isn't what a scan finds");
                std::snprintf(line, sizeof line, "by path: %s in %.3f ms (a name scan: %.3f ms, x%.0f)", path.c_str(),
                              fastMs, slowMs,
                              fastMs > 0 ? slowMs / fastMs : 0.0);
                s.notes.push_back(line);

                // ---- Actors: the pawns in play
                Classes::UClass *pawnClass = Classes::APawn::StaticClass();
                t0 = clk::Now();
                std::vector<Classes::UObject *> all;
                for (std::size_t i = 0; i < objects.Num(); ++i)
                    if (auto *o = objects.GetByIndex(i);
                        o && game::IsA(o, pawnClass) && o->GetName().rfind("Default__", 0) != 0) all.push_back(o);
                const double pawnScanMs = ms(clk::Now() - t0);
                t0 = clk::Now();
                const auto pawns = game::ActorsOf(pawnClass);
                const double actorsMs = ms(clk::Now() - t0);
                t0 = clk::Now();
                game::ActorsOf(pawnClass);
                const double againMs = ms(clk::Now() - t0);
                const auto st = game::GetQueryStats();
                if (!st.levelListsOk) p.Problem(
                    "the levels' actor lists weren't usable (ULevel::Actors at 0x3C, WorldInfo first)");
                if (std::find(pawns.begin(), pawns.end(), static_cast<Classes::AActor *>(game::Pawn())) == pawns.end())
                    p.Problem("ActorsOf(Pawn) hasn't the player's pawn");
                for (auto *a: pawns)
                {
                    if (!game::IsA(a, pawnClass))
                    {
                        p.Problem("ActorsOf(Pawn) returned a " + a->Class->GetName());
                        break;
                    }
                    if (std::find(all.begin(), all.end(), a) == all.end())
                    {
                        p.Problem("ActorsOf(Pawn) returned an object a scan doesn't find");
                        break;
                    }
                }
                std::snprintf(line, sizeof line,
                              "actors: %zu pawns of %zu actors in %zu levels in %.3f ms, %.4f ms again this tick (a scan: "
                              "%.3f ms, %zu pawn objects)", pawns.size(), st.actors, st.levels, actorsMs, againMs,
                              pawnScanMs, all.size());
                s.notes.push_back(line);
                std::snprintf(line, sizeof line,
                              "index: %zu slots, %zu classes, %zu names; %llu passes (%llu at once for a query, "
                              "%llu sliced ones restarted), the last %.2f ms of scanning", st.slots, st.classes,
                              st.names,
                              static_cast<unsigned long long>(st.passes),
                              static_cast<unsigned long long>(st.exactPasses),
                              static_cast<unsigned long long>(st.restarts), st.lastPassMs);
                s.notes.push_back(line);

                // ---- The managers
                const auto pass = cache::Evictions().Enforce();
                const auto caches = cache::Evictions().Snapshot();
                if (std::none_of(caches.begin(), caches.end(), [](const auto &v) { return v.name == "Object index"; }))
                    p.Problem("the object index isn't under the eviction manager");
                if (pass.after > cache::Evictions().Budget()) p.Problem("over the cache budget after an eviction pass");
                std::snprintf(line, sizeof line, "eviction: %zu caches, %.1f KB of %.0f KB budget", caches.size(),
                              pass.after / 1024.0,
                              cache::Evictions().Budget() / 1024.0);
                s.notes.push_back(line);
            });
            const auto jobs = cache::Maintenance().Snapshot(clk::Seconds(clk::Now()));
            for (const char *name: {"Object index", "Eviction"})
            {
                const auto it = std::find_if(jobs.begin(), jobs.end(), [&](const auto &j) { return j.name == name; });
                if (it == jobs.end() || it->runs == 0) p.Problem(std::string("the cache scheduler never ran ") + name);
                else
                {
                    std::snprintf(line, sizeof line, "job %s: %llu runs, %llu done, %.2f ms in total", name,
                                  static_cast<unsigned long long>(it->runs),
                                  static_cast<unsigned long long>(it->completions), it->totalMs);
                    s.notes.push_back(line);
                }
            }
            WaitTicks(5); // The measurements ran in one game-thread call: frames go on meanwhile
            p.Check(1, true);
            End(s);
        }

        // Mirage step 7: a content mod (examples/mods/high-steps, data only) overrides a default property. Its module turns it
        // on and off: on, the class's default object and the player's pawn have the mod's value, and a respawned pawn gets it;
        // off, the exact original is back, on the pawn now and on the next one. No game file is written.
        void TestMirageContent()
        {
            Step &s = Begin("Mirage content");
            Probe p(s);
            Module *m = modules::Find("High Steps");
            if (!m)
            {
                p.Problem("the High Steps module (examples/mods/high-steps) is missing");
                p.Check(1, true);
                End(s);
                return;
            }
            // MaxStepHeight of the default object and of the pawn the player has now
            const auto readSteps = [&](float &cdo, float &pawn, void **which)
            {
                OnGameThread([&]
                {
                    auto *d = game::FindObject<Classes::UObject>("TdPlayerPawn TdGame.Default__TdPlayerPawn");
                    auto *pw = game::Pawn();
                    cdo = d ? mirage::reflect::GetFloat(mirage::reflect::Resolve(d->Class, d, "MaxStepHeight")) : -1.f;
                    pawn = pw ? pw->MaxStepHeight : -1.f;
                    if (which) *which = pw;
                });
            };
            const auto set = [&](bool on)
            {
                OnRenderThread([m, on] { m->SetEnabled(on); });
                WaitTicks(3); // Applied / put back on the game thread
            };
            // A new pawn by its ObjectId, not its address: the restarted pawn can get the old one's memory
            const auto respawn = [&]
            {
                const bool came = RestartAndWait();
                WaitTicks(10); // RestartAndWait doesn't need the player unfrozen (the controller's bFrozen stays set)
                return came;
            };

            set(false);
            float cdo = 0, pawn = 0;
            readSteps(cdo, pawn, nullptr);
            const float original = cdo;
            if (pawn != original) p.Problem(
                "off: the pawn's MaxStepHeight " + std::to_string(pawn) + " isn't the default " + std::to_string(
                    original));

            set(true);
            readSteps(cdo, pawn, nullptr);
            if (cdo != 105.f || pawn != 105.f)
                p.Problem(
                    "on: MaxStepHeight is " + std::to_string(cdo) + " (default object) and " + std::to_string(pawn) +
                    " (pawn), not 105");
            if (!respawn()) p.Problem("the player wasn't respawned");
            readSteps(cdo, pawn, nullptr);
            if (pawn != 105.f) p.
                    Problem("on: a respawned pawn has MaxStepHeight " + std::to_string(pawn) + ", not 105");

            set(false);
            readSteps(cdo, pawn, nullptr);
            if (cdo != original || pawn != original)
                p.Problem(
                    "off: MaxStepHeight is " + std::to_string(cdo) + " / " + std::to_string(pawn) +
                    ", not the original " + std::to_string(original));
            respawn();
            readSteps(cdo, pawn, nullptr);
            if (pawn != original) p.Problem(
                "off: a respawned pawn has " + std::to_string(pawn) + ", not the original " + std::to_string(original));
            s.notes.push_back(
                "MaxStepHeight " + std::to_string(original) + " -> 105 with the mod on, back to " + std::to_string(pawn)
                + " off");

            set(true); // As the player would have it
            p.Check(1, true);
            End(s);
        }

        // Mirage step 7: a texture replaced by a content mod (examples/mods/retexture: one PNG, on from the start). The level
        // loaded before this step opened the packages holding the texture as rewritten copies, made on demand: the texture
        // object has the image's size. Turned off, a package the game already opened keeps its copy for the session (the
        // engine keeps its files open: switching one under it hung the loader), so reloading the level works and still shows
        // the mod; a package not opened yet is the original again, and turned back on, it would be a copy.
        void TestMirageTextures()
        {
            Step &s = Begin("Mirage textures");
            Probe p(s);
            Module *m = modules::Find("Retexture");
            if (!m)
            {
                p.Problem("the Retexture module (examples/mods/retexture) is missing");
                p.Check(1, true);
                End(s);
                return;
            }
            constexpr const char *kTexture = "Texture2D M_Rooftops.Textures.T_Roof_02_D";
            const auto size = [&]
            {
                int w = -1, h = -1;
                OnGameThread([&]
                {
                    auto *t = game::FindObject<Classes::UObject>(kTexture);
                    if (!t) return;
                    w = mirage::reflect::GetInt(mirage::reflect::Resolve(t->Class, t, "SizeX"));
                    h = mirage::reflect::GetInt(mirage::reflect::Resolve(t->Class, t, "SizeY"));
                });
                return std::pair{w, h};
            };
            const auto describe = [](std::pair<int, int> wh)
            {
                return std::to_string(wh.first) + "x" + std::to_string(wh.second);
            };
            const auto set = [&](bool on)
            {
                OnRenderThread([m, on] { m->SetEnabled(on); });
                WaitTicks(3);
                return mirage::textures::WaitIdle(120.0);
            };
            const auto reload = [&]
            {
                const int loads = g_loadsFinished.load();
                const auto maps = levels::Maps();
                for (int i = 0; i < static_cast<int>(maps.size()); ++i)
                    if (Lower(maps[i].label).find(Lower(g_options.map)) != std::string::npos)
                    {
                        OnGameThread([i] { levels::Load(i, g_options.checkpoint, levels::Method::Game, false); });
                        break;
                    }
                if (!WaitFor(120.0, [&] { return g_loadsFinished.load() > loads && !game::IsLoading(); })) return false;
                WaitPlayerReady(30.0);
                return true;
            };
            const std::filesystem::path unopened = mirage::packages::CookedDir() / "Maps" / "SP09" / "Scraper_Roof.me1";

            if (!set(true)) p.Problem("the texture index took more than 2 minutes");
            const auto st = mirage::textures::GetStatus("retexture");
            for (const auto &problem: st.problems) p.Problem(problem);
            char line[200];
            std::snprintf(line, sizeof line,
                          "index: %zu packages (%.1f s); the texture is in %d of them; %llu copies made "
                          "(%.1f s), %llu package opens from copies", st.indexedPackages, st.indexSeconds, st.packages,
                          static_cast<unsigned long long>(mirage::files::Built()), st.buildSeconds,
                          static_cast<unsigned long long>(mirage::files::Redirected()));
            s.notes.push_back(line);
            if (st.textures < 1 || st.packages < 1) p.Problem("the texture should be found in at least one package");
            // Counts every mod's

            const auto on = size();
            if (on != std::pair{256, 256}) p.Problem("on: the texture is " + describe(on) + ", not the mod's 256x256");
            if (mirage::files::Redirected() == 0) p.Problem("the game opened no package from a mod copy");

            set(false);
            if (mirage::files::Redirects(unopened)) p.Problem(
                "off: a package not opened yet (Scraper_Roof) is still redirected");
            if (mirage::files::Held() == 0) p.Problem(
                "off: no opened package is held (the level's packages should keep their copies)");
            if (!reload()) p.Problem("off: the level didn't reload (the loader must not see a package change files)");
            const auto held = size();
            if (held != std::pair{256, 256}) p.Problem(
                "off, reloaded: the texture is " + describe(held) + ", not the held copy's 256x256");
            s.notes.push_back(
                "off: " + std::to_string(mirage::files::Held()) + " opened packages keep their copies until a restart; "
                "reloaded fine, texture " + describe(held));

            set(true); // As the player would have it
            if (!mirage::files::Redirects(unopened)) p.Problem(
                "on again: Scraper_Roof (not opened yet) would not be redirected");
            p.Check(1, true);
            End(s);
        }

        // Resource packs: a streamed .mrp holding a 512x512 DXT1 T_Roof_02_N (the original is 2048x2048) is registered as
        // a mod's pack and taken away again. This proves the loader side without a level reload: the pack is indexed and
        // found in packages, its shard's virtual .tfc is redirected while it is on and not after, and the user's own
        // resource-packs.json is never written (the self-test turns auto-save off). That the engine then streams the
        // large mips from the shard takes a package opened after the pack went on (a restart): not covered here.
        void TestMirageResourcePacks()
        {
            Step &s = Begin("Mirage resource packs");
            Probe p(s);
            namespace fs = std::filesystem;
            constexpr const char *kPath = "m_rooftops.textures.t_roof_02_n";
            constexpr const char *kMod = "selftest-respack";
            const fs::path dir = paths::Dir() / "cache" / kMod;
            std::error_code ec;
            fs::remove_all(dir, ec);
            fs::create_directories(dir, ec);
            const fs::path mrp = dir / "selftest.mrp";
            const auto cleanup = [&] { fs::remove_all(dir, ec); };

            fs::path tfc;
            try
            {
                std::vector<std::uint8_t> rgba(512 * 512 * 4);
                for (int y = 0; y < 512; ++y)
                    for (int x = 0; x < 512; ++x)
                    {
                        std::uint8_t *px = &rgba[(static_cast<std::size_t>(y) * 512 + x) * 4];
                        px[0] = static_cast<std::uint8_t>(x / 2);
                        px[1] = static_cast<std::uint8_t>(y / 2);
                        px[2] = 128;
                        px[3] = 255;
                    }
                const auto encoded = mirage::textures::EncodeChain(rgba.data(), 512, 512,
                                                                   UnrealLib::Assets::PixelFormat::DXT1);
                mirage::packs::PackMetadata meta;
                meta.id = kMod;
                meta.name = "Self-test pack";
                mirage::packs::PackWriter writer(mrp, meta);
                writer.AddTexture(kPath, encoded);
                writer.Finish();
                tfc = mirage::packages::CookedDir() /
                      (mirage::packs::PackReader::Open(mrp).VirtualTfcName(0) + ".tfc");
            } catch (const std::exception &ex)
            {
                p.Problem(std::string("the test pack couldn't be built: ") + ex.what());
                cleanup();
                p.Check(1, true);
                End(s);
                return;
            }

            mirage::textures::WaitIdle(120.0);
            const int before = mirage::textures::GetStatus().textures;
            if (mirage::files::Redirects(tfc)) p.Problem("before: the pack's shard is already redirected");

            mirage::resource_packs::RegisterModPacks(kMod, {mrp});
            if (!mirage::textures::WaitIdle(120.0)) p.Problem("on: the replacement index took more than 2 minutes");
            const auto st = mirage::textures::GetStatus();
            for (const auto &problem: st.problems) p.Problem(problem);
            if (st.textures != before + 1) p.Problem(
                "on: the pack's texture isn't found in a package (" + std::to_string(before) + " -> " +
                std::to_string(st.textures) + " replacements)");
            const auto packs = mirage::resource_packs::List();
            const auto found = std::find_if(packs.begin(), packs.end(), [&](const auto &pk) { return pk.modId == kMod; });
            if (found == packs.end()) p.Problem("on: the pack isn't listed");
            else
            {
                if (found->textureCount != 1) p.Problem("on: listed with " + std::to_string(found->textureCount) + " textures");
                if (!found->error.empty()) p.Problem("on: listed with an error: " + found->error);
                if (!found->enabled) p.Problem("on: listed as not enabled");
            }
            if (!mirage::files::Redirects(tfc)) p.Problem("on: the pack's shard (" + tfc.filename().string() +
                                                          ") isn't redirected");
            s.notes.push_back("on: " + std::to_string(st.textures) + " replacements, shard " + tfc.filename().string() +
                              " redirected");

            mirage::resource_packs::UnregisterModPacks(kMod);
            if (!mirage::textures::WaitIdle(120.0)) p.Problem("off: the replacement index took more than 2 minutes");
            if (mirage::files::Redirects(tfc)) p.Problem("off: the pack's shard is still redirected");
            const auto after = mirage::resource_packs::List();
            if (std::any_of(after.begin(), after.end(), [&](const auto &pk) { return pk.modId == kMod; }))
                p.Problem("off: the pack is still listed");
            if (mirage::textures::GetStatus().textures != before) p.Problem(
                "off: " + std::to_string(mirage::textures::GetStatus().textures) + " replacements, not " +
                std::to_string(before));

            cleanup();
            p.Check(1, true);
            End(s);
        }

        // Mirage step 8: a script patch from a Lua mod (examples/mods/higher-jumps). On, TdMove_Jump.StartMove's bytecode
        // multiplies the jump's upward speed by 1.5: a standing jump goes about 2.25 times as high, with no native detour.
        // Off, the function's own bytecode is back and the jump is as before.
        // Classes from a package file anywhere (step 12): a copy of a script package the game ships, renamed and put outside
        // the game's folders, loads through StaticLoadObject with its path, and its class is the class the engine made from it
        void TestClassesProbe()
        {
            Step &s = Begin("Mirage classes (probe)");
            Probe p(s);
            namespace fs = std::filesystem;
            const fs::path source = paths::Dir().parent_path().parent_path() / "TdGame" / "CookedPC" /
                                    "MirrorsEdgeConsole.u";
            std::error_code ec;
            if (!fs::exists(source, ec))
            {
                s.notes.push_back("skipped: no MirrorsEdgeConsole.u to copy");
                End(s);
                return;
            }
            const fs::path copy = paths::Dir() / "selftest-mods" / "MirageProbe.u";
            fs::create_directories(copy.parent_path(), ec);
            fs::copy_file(source, copy, fs::copy_options::overwrite_existing, ec);
            std::string why;
            Classes::UClass *cls = nullptr;
            OnGameThread([&]
            {
                if (!mirage::classes::Ready(&why)) return;
                cls = mirage::classes::LoadClassFrom(copy, "MirrorsEdgeConsole", &why);
            }, 20.0);
            if (!cls) p.Problem("the class didn't load from " + copy.string() + ": " + why);
            else
            {
                std::string path, super;
                OnGameThread([&]
                {
                    path = cls->GetPathName();
                    if (cls->SuperField) super = cls->SuperField->GetName();
                });
                s.notes.push_back("loaded " + path + " (extends " + super + ") from " + copy.filename().string());
                if (path != "MirageProbe.MirrorsEdgeConsole") p.Problem("the class's path is " + path);
                if (super != "TdConsole") p.Problem("its super is " + super + ", not TdConsole");
            }
            End(s);
        }

        // A class written in UnrealScript (step 12's milestone): MirageBouncePad.uc, a Trigger with a property and a Touch
        // event, compiled by the runtime and loaded by the engine. Spawned on the player, its Touch counts and launches them.
        // bNoDelete=False: a Trigger is a level's own actor (bNoDelete), and the engine spawns none of those.
        const char *kBouncePadSource = R"(class MirageBouncePad extends Trigger
    placeable;

var() float Strength;
var int Bounces;

event Touch(Actor Other, PrimitiveComponent OtherComp, Vector HitLocation, Vector HitNormal)
{
    local Pawn P;

    P = Pawn(Other);
    if (P == None)
    {
        return;
    }
    Bounces++;
    P.Velocity.Z = Strength;
    P.SetPhysics(PHYS_Falling);
}

function int TimesBounced()
{
    return Bounces;
}

defaultproperties
{
    Strength=1500.0
    bNoDelete=False
}
)";

        // A bounce pad spawned on the player: its Strength default, its Touch counted (Bounces) and the player launched
        struct Bounce
        {
            int bounces = 0;
            float velocityZ = 0.f;
        };

        Bounce BounceOn(Classes::UClass *cls, Probe &p, Step &s, bool destroy = true)
        {
            Bounce out;
            WaitGrounded();
            Classes::AActor *pad = nullptr;
            float strength = 0.f;
            OnGameThread([&]
            {
                auto *pawn = game::Pawn();
                if (!pawn) return;
                pad = pawn->Spawn(cls, nullptr, Classes::FName{}, pawn->Location, pawn->Rotation, nullptr, true);
                if (!pad) return;
                strength = mirage::reflect::GetFloat(mirage::reflect::Resolve(cls, pad, "Strength"));
                // A nudge: a move finds what the pawn now overlaps
                Classes::FVector at = pawn->Location;
                at.Z += 1.f;
                pawn->SetLocation(at);
            });
            if (!pad)
            {
                p.Problem("it didn't spawn");
                return out;
            }
            if (strength != 1500.f) p.Problem(fmt::format("its Strength is {} (the default is 1500)", strength));
            for (int i = 0, after = 0; i < 60 && after < 10; ++i, after += out.bounces > 0 ? 1 : 0)
            // Ten ticks past the touch
            {
                WaitTicks(1);
                OnGameThread([&]
                {
                    out.bounces = mirage::reflect::GetInt(mirage::reflect::Resolve(cls, pad, "Bounces"));
                    auto *pawn = game::Pawn();
                    if (!pawn) return;
                    out.velocityZ = (std::max)(out.velocityZ, pawn->Velocity.Z);
                    // Not touched yet (right after another pad's bounce a single move may not register): another small move
                    if (out.bounces == 0 && i % 4 == 3)
                    {
                        Classes::FVector at = pawn->Location;
                        at.Z += (i % 8 == 3) ? -1.f : 1.f;
                        pawn->SetLocation(at);
                    }
                });
            }
            s.notes.push_back(fmt::format("touched {} time(s), the player's vertical speed reached {:.0f}", out.bounces,
                                          out.velocityZ));
            if (out.bounces == 0) p.Problem("its Touch event never ran");
            else if (out.velocityZ < 1000.f) p.Problem(
                fmt::format("the player wasn't launched (vertical speed {:.0f})", out.velocityZ));
            if (destroy) OnGameThread([&] { pad->Destroy(); });
            WaitGrounded();
            return out;
        }

        void TestClassesSource()
        {
            Step &s = Begin("Mirage classes (.uc)");
            Probe p(s);
            namespace fs = std::filesystem;
            std::error_code ec;
            const fs::path dir = paths::Dir() / "selftest-classes";
            fs::create_directories(dir, ec);
            const fs::path uc = dir / "MirageBouncePad.uc";
            {
                std::ofstream f(uc, std::ios::binary | std::ios::trunc);
                f << kBouncePadSource;
            }
            // Built from scratch every run (a package built by an older builder is not reused)
            for (const auto &e: fs::directory_iterator(paths::Dir() / "classes", ec))
                if (e.path().filename().string().rfind("MirageBouncePad_", 0) == 0) fs::remove(e.path(), ec);

            mirage::classes::BuiltClass built;
            std::string why;
            const clk::Ticks start = clk::Now();
            if (!mirage::classes::BuildSource(uc, built, &why))
            {
                p.Problem("it didn't compile: " + why);
                End(s);
                return;
            }
            s.notes.push_back(fmt::format("compiled {} in {:.2f} s (the game's script packages read with it)",
                                          built.package.filename().string(),
                                          clk::SecondsSince(start)));
            // The same source again: the package is reused
            mirage::classes::BuiltClass again;
            if (!mirage::classes::BuildSource(uc, again, &why) || !again.cached || again.package != built.package)
                p.Problem("the same source was built again");

            Classes::UClass *cls = nullptr;
            OnGameThread([&] { cls = mirage::classes::LoadClassFrom(built.package, built.className, &why); }, 20.0);
            if (!cls)
            {
                p.Problem("the engine didn't load it: " + why);
                End(s);
                return;
            }
            std::string path, super;
            OnGameThread([&]
            {
                path = cls->GetPathName();
                if (cls->SuperField) super = cls->SuperField->GetName();
            });
            s.notes.push_back("loaded " + path + " (extends " + super + ")");
            if (super != "Trigger") p.Problem("its super is " + super + ", not Trigger");

            // Spawned on the player: the engine's Touch runs the compiled bytecode
            BounceOn(cls, p, s);
            // UClass::ClassFlags where runtime/classes reads it: Trigger is native and placeable; the built class placeable
            std::uint32_t trigger = 0, own = 0;
            OnGameThread([&]
            {
                trigger = mirage::classes::ClassFlags(Classes::UClass::FindClass("Class Engine.Trigger"));
                own = mirage::classes::ClassFlags(cls);
            });
            if ((trigger & 0x280u) != 0x280u || !(own & 0x200u))
                p.Problem(fmt::format("class flags read wrong (Trigger 0x{:08X}, MirageBouncePad 0x{:08X})", trigger,
                                      own));
            End(s);
        }

        // Step 12's milestone, the other half: tests/mods/class-lua and class-cs describe the bounce pad from Lua
        // (mirage.define_class) and C# (Mod.DefineClass), its Touch and a new function written in the mod's language; it
        // behaves as the .uc pad (the player is launched), TimesBounced returns the mod's value. A hot reload of the mod retires the class (its actors destroyed, abstract: no new spawns);
        // the reloaded mod defines it again from the same source: the same class, spawnable again.
        void TestDescribedClass(const char *step, const char *moduleName, const char *className, const char *modId)
        {
            Step &s = Begin(step);
            Probe p(s);
            namespace mm = mirage::mods;
            Module *m = modules::Find(moduleName);
            if (!m)
            {
                p.Problem(std::string("the ") + moduleName + " module is missing (tests/mods/" + modId + ")");
                End(s);
                return;
            }
            const auto findClass = [className]
            {
                Classes::UClass *found = nullptr;
                OnGameThread([&]
                {
                    auto &objects = Classes::UObject::GetGlobalObjects();
                    for (int i = 0; i < static_cast<int>(objects.Num()); ++i)
                    {
                        Classes::UObject *o = objects.GetByIndex(i);
                        if (o && o->Class == Classes::UClass::StaticClass() && o->GetName() == className)
                            found = static_cast<Classes::UClass *>(o);
                    }
                });
                return found;
            };
            OnRenderThread([m] { m->SetEnabled(true); });
            Classes::UClass *cls = nullptr;
            const clk::Ticks start = clk::Now();
            for (int i = 0; i < 300 && !cls; ++i)
            {
                WaitTicks(5);
                cls = findClass();
            }
            if (!cls)
            {
                p.Problem("the mod's class never appeared (the mod's log says why)");
                End(s);
                return;
            }
            std::string path;
            OnGameThread([&] { path = cls->GetPathName(); });
            s.notes.push_back(fmt::format("{} defined by {} in {:.2f} s", path, modId, clk::SecondsSince(start)));

            const Bounce b = BounceOn(cls, p, s, false);
            // TimesBounced: a function declared by the mod, its value returned by the mod's code
            int times = -1, bouncesNow = -2;
            OnGameThread([&]
            {
                Classes::UObject *pad = nullptr;
                auto &objects = Classes::UObject::GetGlobalObjects();
                for (int i = 0; i < static_cast<int>(objects.Num()); ++i)
                    if (auto *o = objects.GetByIndex(i);
                        o && o->Class == cls && !(
                            *reinterpret_cast<std::uint64_t *>(reinterpret_cast<char *>(o) + 8) & 0x600) && !static_cast
                        <Classes::AActor *>(o)->bDeleteMe) pad = o;
                // A live pad, never the class's defaults (calling into them crashed the game)
                if (!pad) return;
                namespace ga = mirage::mods::game_api;
                if (MirageCall *call = ga::CallBegin(reinterpret_cast<MirageObject *>(pad), "TimesBounced"))
                {
                    MirageValue v{};
                    if (ga::CallInvoke(call) && ga::CallGet(call, "ReturnValue", &v)) times = v.i;
                    ga::CallEnd(call);
                }
                bouncesNow = mirage::reflect::GetInt(mirage::reflect::Resolve(cls, pad, "Bounces"));
            });
            (void) b;
            if (times != bouncesNow) p.Problem(
                fmt::format("TimesBounced returned {}, Bounces is {}", times, bouncesNow));
            // class-lua's Twice: declared `native("double")` in UnrealScript, the mod's Lua native behind it
            if (std::string(modId) == "class-lua")
            {
                float twice = -1.f;
                OnGameThread([&]
                {
                    Classes::UObject *pad = nullptr;
                    auto &objects = Classes::UObject::GetGlobalObjects();
                    for (int i = 0; i < static_cast<int>(objects.Num()); ++i)
                        if (auto *o = objects.GetByIndex(i);
                            o && o->Class == cls && !(
                                *reinterpret_cast<std::uint64_t *>(reinterpret_cast<char *>(o) + 8) & 0x600) && !
                            static_cast<Classes::AActor *>(o)->bDeleteMe) pad = o;
                    // A live pad, never the class's defaults (calling into them crashed the game)
                    namespace ga = mirage::mods::game_api;
                    if (MirageCall *call =
                            pad ? ga::CallBegin(reinterpret_cast<MirageObject *>(pad), "Twice") : nullptr)
                    {
                        MirageValue v{};
                        v.type = MIRAGE_VALUE_FLOAT;
                        v.f = 21.f;
                        ga::CallSet(call, "X", &v);
                        if (ga::CallInvoke(call) && ga::CallGet(call, "ReturnValue", &v)) twice = v.f;
                        ga::CallEnd(call);
                    }
                });
                s.notes.push_back(fmt::format("Twice(21) = {} (a native(\"double\") function, the mod's Lua native)",
                                              twice));
                if (twice != 42.f) p.Problem(fmt::format("Twice(21) returned {}, not 42", twice));
            }

            // Its lifetime: a hot reload retires it (the pad still there is destroyed, the class can't spawn), the reloaded
            // mod's definition brings it back
            int alive = 0;
            const auto countPads = [&]
            {
                alive = 0;
                OnGameThread([&]
                {
                    auto &objects = Classes::UObject::GetGlobalObjects();
                    for (int i = 0; i < static_cast<int>(objects.Num()); ++i)
                        if (auto *o = objects.GetByIndex(i);
                            o && o->Class == cls && !(
                                *reinterpret_cast<std::uint64_t *>(reinterpret_cast<char *>(o) + 8) & 0x200))
                            if (!static_cast<Classes::AActor *>(o)->bDeleteMe) ++alive;
                });
                return alive;
            };
            if (countPads() != 1) p.Problem(fmt::format("{} pads before the reload, not 1", alive));
            std::string reload;
            std::uint32_t retiredFlags = 0;
            OnGameThread([&]
            {
                reload = mm::Reload(modId);
                retiredFlags = mirage::classes::ClassFlags(cls);
            }, 20.0);
            if (!reload.empty()) p.Problem("hot reload: " + reload);
            if (!(retiredFlags & 1u)) p.Problem(
                "after the unload, the class isn't abstract (it could still be spawned)");
            if (countPads() != 0) p.Problem(fmt::format("{} pads still there after the mod's unload", alive));
            std::uint32_t flags = 1;
            for (int i = 0; i < 100 && (flags & 1u); ++i)
            {
                WaitTicks(2);
                OnGameThread([&] { flags = mirage::classes::ClassFlags(cls); });
            }
            if (flags & 1u) p.Problem("the reloaded mod's definition didn't bring the class back");
            else if (findClass() != cls) p.Problem("the reloaded mod got another class for the same source");
            else BounceOn(cls, p, s);

            // mirage.keep's flag: RF_RootSet on and off
            OnGameThread([&]
            {
                Classes::UObject *o = game::Pawn();
                if (!o) return;
                auto &f = *reinterpret_cast<std::uint64_t *>(reinterpret_cast<char *>(o) + 8);
                const std::uint64_t before = f & 0x4000;
                mirage::classes::Keep(o, true);
                const bool kept = (f & 0x4000) != 0;
                mirage::classes::Keep(o, before != 0);
                if (!kept) p.Problem("Keep didn't set RF_RootSet");
            });
            OnRenderThread([m] { m->SetEnabled(false); });
            End(s);
        }

        // The example mod (examples/mods/bounce-pad): its UnrealScript class compiled from the mod's folder, a pad spawned from
        // Lua (mirage.call(pawn, "Spawn", { SpawnClass = ... })) when its module is switched on, and the player launched by it
        void TestClassesExample()
        {
            Step &s = Begin("Mirage classes (example mod)");
            Probe p(s);
            Module *m = modules::Find("Bounce Pad");
            if (!m)
            {
                p.Problem("the Bounce Pad module is missing (examples/mods/bounce-pad)");
                End(s);
                return;
            }
            WaitGrounded();
            // The example's pads: the actors of a class named MirageBouncePad from a package the .uc test didn't build
            const auto pads = []
            {
                std::vector<Classes::AActor *> out;
                auto &objects = Classes::UObject::GetGlobalObjects();
                for (int i = 0; i < static_cast<int>(objects.Num()); ++i)
                {
                    Classes::UObject *o = objects.GetByIndex(i);
                    if (!o || !o->Class || o->Class->GetName() != "MirageBouncePad") continue;
                    if (*reinterpret_cast<std::uint64_t *>(reinterpret_cast<char *>(o) + 8) & 0x600) continue;
                    // Defaults, templates
                    if (o->Class->GetPathName() == "MirageBouncePad_59abd376.MirageBouncePad") continue;
                    // The .uc test's
                    if (!static_cast<Classes::AActor *>(o)->bDeleteMe) out.push_back(static_cast<Classes::AActor *>(o));
                }
                return out;
            };
            std::size_t before = 0;
            OnGameThread([&] { before = pads().size(); });
            OnRenderThread([m] { m->SetEnabled(true); });
            Classes::AActor *pad = nullptr;
            // The pad spawns where the player stands and may launch them in its first tick, before it is found here: the
            // player's vertical speed is followed from the switch-on, every tick, so the launch's peak can't be missed
            float velocityZ = 0.f;
            for (int i = 0; i < 600 && !pad; ++i) // About 10 s: the first compile takes 3-4 s
            {
                WaitTicks(1);
                OnGameThread([&]
                {
                    if (auto *pawn = game::Pawn()) velocityZ = (std::max)(velocityZ, pawn->Velocity.Z);
                    const auto now = pads();
                    if (now.size() > before) pad = now.back();
                });
            }
            if (!pad)
            {
                p.Problem("no pad was dropped (the mod's log says why)");
                End(s);
                return;
            }
            std::string cls;
            OnGameThread([&] { cls = pad->Class->GetPathName(); });
            s.notes.push_back("dropped a " + cls);
            int bounces = 0;
            for (int i = 0, after = 0; i < 80 && after < 10; ++i, after += bounces > 0 ? 1 : 0)
            // Ten ticks past the touch
            {
                WaitTicks(1);
                OnGameThread([&]
                {
                    bounces = mirage::reflect::GetInt(mirage::reflect::Resolve(pad->Class, pad, "Bounces"));
                    auto *pawn = game::Pawn();
                    if (!pawn) return;
                    velocityZ = (std::max)(velocityZ, pawn->Velocity.Z);
                    if (bounces == 0 && i % 4 == 3)
                    {
                        Classes::FVector at = pawn->Location;
                        at.Z += (i % 8 == 3) ? -1.f : 1.f;
                        pawn->SetLocation(at);
                    }
                });
            }
            s.notes.push_back(fmt::format("touched {} time(s), the player's vertical speed reached {:.0f}", bounces,
                                          velocityZ));
            if (bounces == 0) p.Problem("the pad's Touch never ran");
            else if (velocityZ < 1000.f) p.Problem(
                fmt::format("the player wasn't launched (vertical speed {:.0f})", velocityZ));
            OnGameThread([&] { pad->Destroy(); });
            WaitGrounded();
            End(s);
        }

        void TestClassesLua()
        {
            TestDescribedClass("Mirage classes (Lua)", "Class (Lua)", "MirageBouncePadLua", "class-lua");
        }

        void TestClassesCSharp()
        {
            TestDescribedClass("Mirage classes (C#)", "Class (C#)", "MirageBouncePadCs", "class-cs");
        }

        // Level additions (step 13): tests/mods/layer-test, a content mod, adds two pads of its own UnrealScript class to
        // Edge_p (levels/edge_p.toml), one with a property set, and one entry whose class doesn't exist (reported, not fatal).
        // A checkpoint restart spawns them again, fresh (a pad's changed state is gone); a hot reload of the mod replaces them.
        void TestLevelLayers()
        {
            Step &s = Begin("Mirage level additions");
            Probe p(s);
            namespace mm = mirage::mods;
            struct Seen
            {
                int spawned = 0, problems = 0;
                Classes::AActor *a = nullptr, *b = nullptr;
                game::ObjectId aId; // PadA by its identity: a new pad can get the old one's memory
                std::string missing;
            };
            const auto look = []
            {
                Seen out;
                OnGameThread([&]
                {
                    for (const auto &i: mirage::layers::List())
                    {
                        if (i.mod != "layer-test") continue;
                        if (i.actor) ++out.spawned;
                        if (!i.problem.empty()) ++out.problems;
                        if (i.name == "PadA")
                        {
                            out.a = i.actor;
                            if (i.actor) out.aId = game::IdOf(i.actor);
                        }
                        if (i.name == "PadB") out.b = i.actor;
                        if (i.name == "Missing") out.missing = i.problem;
                    }
                });
                return out;
            };
            Seen first;
            WaitFor(20.0, [&]
            {
                first = look();
                return first.spawned >= 2;
            });
            s.notes.push_back(fmt::format("{} actor(s) spawned, {} with a problem ({})", first.spawned, first.problems,
                                          first.missing));
            if (first.spawned != 2 || !first.a || !first.b)
            {
                p.Problem(fmt::format("{} of the layer's 2 pads spawned (the log says why)", first.spawned));
                End(s);
                return;
            }
            if (first.problems != 1 || first.missing.find("no class") == std::string::npos)
                p.Problem("the entry with a missing class isn't reported as such: " + first.missing);
            float strengthA = 0.f, strengthB = 0.f, z = 0.f;
            OnGameThread([&]
            {
                strengthA = mirage::reflect::GetFloat(mirage::reflect::Resolve(first.a->Class, first.a, "Strength"));
                strengthB = mirage::reflect::GetFloat(mirage::reflect::Resolve(first.b->Class, first.b, "Strength"));
                z = first.a->Location.Z;
                // A pad's state changed: the restart must give a fresh one
                mirage::reflect::SetInt(mirage::reflect::Resolve(first.a->Class, first.a, "Bounces"), 7);
            });
            if (strengthA != 1500.f || strengthB != 1800.f)
                p.Problem(fmt::format("Strength {} and {}: not the default 1500 and the layer's 1800", strengthA,
                                      strengthB));
            if (z != 9017.f) p.Problem(fmt::format("PadA is at Z {}, not the layer's 9017", z));
            // As a mod finds it (API layer_actor)
            MirageObject *byName = nullptr;
            OnGameThread([&] { byName = mirage::mods::game_api::LayerActor(nullptr, "layer-test", "PadB"); });
            if (byName != reinterpret_cast<MirageObject *>(first.b)) p.Problem(
                "layer_actor(\"layer-test\", \"PadB\") didn't find PadB");

            // The streamed sublevel (a copy of the game's Cranes_Bake as the package LayerTestArea): loaded and shown, with
            // its 16 static mesh actors (their outer chain: PersistentLevel, TheWorld, the package)
            struct Sub
            {
                Classes::ULevelStreaming *streaming = nullptr;
                bool loaded = false, visible = false;
                int meshes = 0;
                std::string problem;
            };
            const auto sublevel = []
            {
                Sub out;
                OnGameThread([&]
                {
                    for (const auto &i: mirage::layers::Sublevels())
                        if (i.mod == "layer-test" && i.package == "LayerTestArea")
                        {
                            out.streaming = i.streaming;
                            out.loaded = i.loaded;
                            out.visible = i.visible;
                            out.problem = i.problem;
                        }
                    auto &objects = Classes::UObject::GetGlobalObjects();
                    for (int i = 0; i < static_cast<int>(objects.Num()); ++i)
                    {
                        Classes::UObject *o = objects.GetByIndex(i);
                        if (!o || !o->Class || o->Class->GetName() != "StaticMeshActor" || static_cast<Classes::AActor
                                *>(o)->bDeleteMe) continue;
                        const Classes::UObject *package =
                                o->Outer && o->Outer->Outer ? o->Outer->Outer->Outer : nullptr;
                        if (package && !package->Outer && package->GetName() == "LayerTestArea") ++out.meshes;
                    }
                });
                return out;
            };
            Sub sub;
            WaitFor(20.0, [&]
            {
                sub = sublevel();
                return sub.loaded && sub.visible && sub.meshes > 0;
            });
            s.notes.push_back(fmt::format("sublevel LayerTestArea: loaded {}, visible {}, {} static mesh actor(s){}",
                                          sub.loaded, sub.visible,
                                          sub.meshes, sub.problem.empty() ? "" : " (" + sub.problem + ")"));
            if (!sub.streaming) p.Problem("the sublevel wasn't added: " + sub.problem);
            else if (!sub.loaded || !sub.visible) p.Problem("the sublevel didn't load and show");
            else if (sub.meshes != 16) p.Problem(
                fmt::format("the sublevel has {} static mesh actors, not the package's 16", sub.meshes));

            // Unloaded with the mod's layer (what a mod's unload does), then streamed in again: once, not twice
            if (sub.loaded)
            {
                OnGameThread([] { mirage::layers::Remove("layer-test"); });
                Sub gone;
                WaitFor(10.0, [&]
                {
                    gone = sublevel();
                    return gone.meshes == 0;
                });
                if (gone.meshes != 0) p.Problem(fmt::format("{} of the sublevel's actors still there after its unload",
                                                            gone.meshes));
                Sub back;
                WaitFor(20.0, [&]
                {
                    back = sublevel();
                    return back.loaded && back.visible && back.meshes > 0 && back.streaming != sub.streaming;
                });
                s.notes.push_back(fmt::format("after an unload and the layer again: {} static mesh actor(s)",
                                              back.meshes));
                if (back.meshes != 16) p.Problem(
                    fmt::format("the sublevel came back with {} static mesh actors, not 16", back.meshes));
                sub = back;
                // The pads were removed and spawned again with it; the new PadA gets the changed state the restart must undo
                WaitFor(10.0, [&]
                {
                    first = look();
                    return first.spawned >= 2;
                });
                if (first.a)
                    OnGameThread([&]
                    {
                        mirage::reflect::SetInt(mirage::reflect::Resolve(first.a->Class, first.a, "Bounces"), 7);
                    });
            }

            // A checkpoint restart: the pads spawned again, fresh
            const int generation = mirage::layers::Generation();
            OnRenderThread([] { levels::RestartFromLastCheckpoint(); });
            WaitFor(30.0, [&] { return mirage::layers::Generation() > generation; });
            Seen again;
            WaitFor(10.0, [&]
            {
                again = look();
                return again.spawned >= 2;
            });
            int bounces = -1;
            if (again.a) OnGameThread([&]
            {
                bounces = mirage::reflect::GetInt(mirage::reflect::Resolve(again.a->Class, again.a, "Bounces"));
            });
            s.notes.push_back(fmt::format("after a checkpoint restart: {} pad(s), PadA's Bounces {}", again.spawned,
                                          bounces));
            if (mirage::layers::Generation() <= generation) p.Problem("the restart wasn't seen");
            else if (again.spawned != 2) p.Problem(fmt::format("{} pad(s) after the restart", again.spawned));
            else if (bounces != 0) p.Problem(fmt::format("PadA kept its state through the restart (Bounces {})",
                                                         bounces));
            if (sub.loaded)
            {
                const Sub kept = sublevel();
                if (kept.streaming != sub.streaming || !kept.loaded || kept.meshes != 16)
                    p.Problem(fmt::format("the sublevel didn't stay through the restart (loaded {}, {} actors)",
                                          kept.loaded, kept.meshes));
            }
            // The old ones are gone
            int stale = 0;
            OnGameThread([&]
            {
                auto &objects = Classes::UObject::GetGlobalObjects();
                for (int i = 0; i < static_cast<int>(objects.Num()); ++i)
                    if (auto *o = objects.GetByIndex(i); o && o->Class && o->Class->GetName() == "LayerPad" &&
                                                         !(*reinterpret_cast<std::uint64_t *>(
                                                               reinterpret_cast<char *>(o) + 8) & 0x600) &&
                                                         !static_cast<Classes::AActor *>(o)->bDeleteMe)
                        ++stale;
            });
            if (stale != 2) p.Problem(fmt::format("{} live pads of the layer's class after the restart, not 2", stale));

            // A hot reload of the mod: replaced
            WaitGrounded();
            std::string reload;
            OnGameThread([&] { reload = mm::Reload("layer-test"); }, 20.0);
            if (!reload.empty()) p.Problem("hot reload: " + reload);
            Seen reloaded;
            WaitFor(10.0, [&]
            {
                reloaded = look();
                return reloaded.spawned >= 2 && !(reloaded.aId == again.aId);
            });
            if (reloaded.spawned != 2 || reloaded.aId == again.aId) p.Problem(
                "the hot reload didn't replace the layer's actors");
            End(s);
        }

        // Maps from mods (step 13): tests/mods/map-test's maps/MirageTestMap.me1 (the game-test copies the Prologue's persistent
        // level there) is in the game's level select data (the TdGameData store's TdMaps list, as the level select asks it) and
        // in the menu's Levels list with its two checkpoints; it loads at one of them, and the game's Restart Checkpoint puts the
        // player back at that checkpoint in the same map. Then the test level is loaded again.
        void TestModMaps()
        {
            Step &s = Begin("Mirage maps");
            Probe p(s);
            const auto mine = []
            {
                for (const auto &m: mirage::maps::List())
                    if (m.package == "MirageTestMap") return m;
                return mirage::maps::MapInfo{};
            };
            mirage::maps::MapInfo info;
            WaitFor(15.0, [&]
            {
                info = mine();
                return info.listed;
            });
            if (info.package.empty())
            {
                p.Problem("the map-test mod's map wasn't found (is the mod loaded? the log says)");
                End(s);
                return;
            }
            if (!info.listed) p.Problem("MirageTestMap isn't in the level select data: " + info.problem);

            // As the level select reads it: the store's list, by index
            std::vector<std::string> files;
            OnGameThread([&]
            {
                Classes::UObject *store = nullptr;
                auto &objects = Classes::UObject::GetGlobalObjects();
                for (int i = 0; i < static_cast<int>(objects.Num()) && !store; ++i)
                    if (auto *o = objects.GetByIndex(i); o && game::IsA(
                                                             o, Classes::UUIDataStore_TdGameData::StaticClass()) &&
                                                         o->GetName().rfind("Default__", 0) != 0)
                        store = o;
                if (!store) return;
                mirage::call::Params count(store, "GetProviderCount");
                count.SetName("FieldName", "TdMaps");
                count.Set("bDoNotFilter", true);
                if (!mirage::call::Call(store, count)) return;
                const int n = count.GetInt("ReturnValue");
                for (int i = 0; i < n; ++i)
                {
                    mirage::call::Params value(store, "GetStringValueFromProviderSet");
                    value.SetName("ProviderFieldName", "TdMaps");
                    value.SetName("SearchTag", "Filename");
                    value.Set("ListIndex", i);
                    if (!mirage::call::Call(store, value) || !value.GetBool("ReturnValue")) continue;
                    Classes::FString text;
                    value.GetRaw("OutString", &text, sizeof text);
                    files.push_back(text.IsValid() ? text.ToString() : std::string());
                }
            });
            const bool inStore = std::find(files.begin(), files.end(), "MirageTestMap") != files.end();
            s.notes.push_back(fmt::format("the level select's TdMaps list: {} map(s){}", files.size(),
                                          inStore ? ", MirageTestMap among them" : ""));
            if (!inStore) p.Problem(fmt::format("MirageTestMap isn't in the data store's TdMaps list ({} entries)",
                                                files.size()));

            // The menu's Levels list, with the checkpoints from maps/MirageTestMap.toml
            std::vector<levels::MapView> maps;
            int index = -1;
            WaitFor(10.0, [&]
            {
                maps = levels::Maps();
                for (int i = 0; i < static_cast<int>(maps.size()); ++i)
                    if (maps[i].file == "MirageTestMap") index = i;
                return index >= 0;
            });
            if (index < 0)
            {
                p.Problem("MirageTestMap isn't in the menu's Levels list");
                End(s);
                return;
            }
            s.notes.push_back(
                "Levels list: " + maps[index].label + fmt::format(", {} checkpoint(s)",
                                                                  maps[index].checkpoints.size()));
            if (maps[index].checkpointNames != std::vector<std::string>{"Edge_Start", "After_Intro"})
                p.Problem("its checkpoints aren't the two of MirageTestMap.toml");

            // Loaded like any level, at its second checkpoint
            const auto load = [&](int map, int checkpoint, const std::string &want) -> bool
            {
                const int before = g_loadsFinished.load();
                OnRenderThread([map, checkpoint] { levels::Load(map, checkpoint, levels::Method::Game, false); });
                if (!WaitFor(120.0, [&] { return g_loadsFinished.load() > before; }))
                {
                    p.Problem(want + " didn't load");
                    return false;
                }
                if (!WaitFor(60.0, [] { return game::GetStatus().hasPawn && !game::IsLoading(); }))
                {
                    p.Problem("no player in " + want);
                    return false;
                }
                if (const std::string why = WaitPlayerReady(30.0); !why.empty())
                {
                    p.Problem("in " + want + ": " + why);
                    return false;
                }
                return true;
            };
            if (load(index, 2, "MirageTestMap"))
            {
                std::string map;
                OnGameThread([&] { map = game::MapName(); });
                s.notes.push_back("loaded: " + map + ", " + levels::LastMessage());
                if (Lower(map) != "miragetestmap") p.Problem("the level loaded is " + map + ", not MirageTestMap");

                // Restarted from its checkpoint: moved away first, the game's own restart puts a new player back where the
                // checkpoint spawned the first one, in the same map
                if (Module *restart = modules::Find("Restart Checkpoint"))
                {
                    Classes::FVector spawn{};
                    game::ObjectId pawnBefore{}; // By identity: the new pawn can get the old one's memory
                    OnGameThread([&]
                    {
                        if (auto *pawn = game::Pawn())
                        {
                            spawn = pawn->Location;
                            pawnBefore = game::IdOf(pawn);
                            pawn->Location.X += 600.f;
                        }
                    });
                    const int loadsBefore = g_loadsFinished.load();
                    OnRenderThread([restart] { restart->Toggle(); });
                    game::ObjectId pawnAfter{};
                    WaitFor(60.0, [&]
                    {
                        OnGameThread([&] { pawnAfter = game::IdOf(game::Pawn()); }, 1.0);
                        return pawnAfter.address && !(pawnAfter == pawnBefore) && !game::IsLoading();
                    });
                    // Walking again, with no cutscene or input hold. Not WaitPlayerReady(): the engine leaves the controller's
                    // bFrozen set after its own checkpoint restart (see the death test)
                    const bool walking = WaitFor(30.0, [&]
                    {
                        bool ok = false;
                        OnGameThread([&]
                        {
                            auto *pc = game::Controller();
                            ok = pc && game::Pawn() && game::IsInState(pc, "PlayerWalking") && !pc->bCinematicMode && !
                                 pc->bIgnoreMoveInput;
                        }, 1.0);
                        return ok;
                    });
                    if (!walking) p.Problem("after the restart, the player isn't back in PlayerWalking");
                    Classes::FVector at{};
                    std::string after;
                    OnGameThread([&]
                    {
                        if (auto *pawn = game::Pawn()) at = pawn->Location;
                        after = game::MapName();
                    });
                    const float off = std::hypot(at.X - spawn.X, at.Y - spawn.Y);
                    s.notes.push_back(fmt::format("restarted from the checkpoint{}: {:.0f} units from the first spawn",
                                                  g_loadsFinished.load() > loadsBefore ? " (a level load)" : "", off));
                    if (!pawnAfter.address || pawnAfter == pawnBefore) p.Problem(
                        "Restart Checkpoint didn't respawn the player in MirageTestMap");
                    else if (Lower(after) != "miragetestmap") p.Problem(
                        "Restart Checkpoint left MirageTestMap for " + after);
                    else if (off > 150.f) p.Problem(
                        fmt::format("the restart put the player {:.0f} units from the checkpoint's spawn", off));
                } else
                {
                    p.Problem("the Restart Checkpoint module (mirage-levels) is missing");
                }
            }

            // Back to the test level for the steps after this one
            const std::string want = Lower(g_options.map);
            for (int i = 0; i < static_cast<int>(maps.size()); ++i)
                if (Lower(maps[i].file) == want)
                {
                    load(i, std::min(g_options.checkpoint, static_cast<int>(maps[i].checkpoints.size())),
                         g_options.map);
                    break;
                }
            End(s);
        }

        double GameSeconds();

        bool HoldKey(const std::string &key, double seconds, const std::function<void()> &each = {});

        bool KeyEvent(const std::string &key, bool down);

        // A map made with the game's own 2008 editor (step 13's milestone): tests/mods/map-test's maps/MirageEditorRoom.me1
        // (a room, a light and a player start, built in UnrealEd: tests/maps-src/MirageEditorRoom) is in the level select and
        // loads with the player standing in the room; walking forward (the forward key held for a second of game time) takes
        // the player across its floor, not off it. The room has no checkpoints of its own (the game's Restart Checkpoint needs
        // one: without it, it leaves no player); the map-test mod's layer places one, and a restart brings the player there.
        void TestEditorMap()
        {
            Step &s = Begin("Mirage editor map");
            Probe p(s);
            const auto maps = levels::Maps();
            int index = -1;
            for (int i = 0; i < static_cast<int>(maps.size()); ++i)
                if (maps[static_cast<std::size_t>(i)].file == "MirageEditorRoom") index = i;
            if (index < 0)
            {
                p.Problem("MirageEditorRoom isn't in the Levels list (is map-test loaded?)");
                End(s);
                return;
            }
            const auto loadMap = [&](int map, int checkpoint, const std::string &want) -> bool
            {
                const int before = g_loadsFinished.load();
                OnRenderThread([map, checkpoint] { levels::Load(map, checkpoint, levels::Method::Game, false); });
                if (!WaitFor(120.0, [&] { return g_loadsFinished.load() > before; }))
                {
                    p.Problem(want + " didn't load");
                    return false;
                }
                if (!WaitFor(60.0, [] { return game::GetStatus().hasPawn && !game::IsLoading(); }))
                {
                    p.Problem("no player in " + want);
                    return false;
                }
                if (const std::string why = WaitPlayerReady(30.0); !why.empty())
                {
                    p.Problem("in " + want + ": " + why);
                    return false;
                }
                return true;
            };
            // Where the player is, and whether on the floor (the room: |X|, |Y| < 1024, its floor at Z -96)
            struct Where
            {
                Classes::FVector at{};
                bool walking = false;
                std::string map, text;
            };
            const auto where = []
            {
                Where w;
                OnGameThread([&]
                {
                    auto *pawn = game::Pawn();
                    auto *pc = game::Controller();
                    if (pawn)
                    {
                        w.at = pawn->Location;
                        w.walking = pawn->Physics == Classes::EPhysics::PHYS_Walking;
                    }
                    w.map = game::MapName();
                    w.text = pawn
                                 ? fmt::format("[{:.0f}, {:.0f}, {:.0f}] physics {} vz {:.0f}{}{}", pawn->Location.X,
                                               pawn->Location.Y,
                                               pawn->Location.Z, static_cast<int>(pawn->Physics.GetValue()),
                                               pawn->Velocity.Z,
                                               pc && game::IsInState(pc, "PlayerWalking") ? ", PlayerWalking" : "",
                                               pc && pc->bIgnoreMoveInput ? ", move input ignored" : "")
                                 : std::string("no player");
                });
                return w;
            };
            const auto inRoom = [](const Classes::FVector &v)
            {
                return std::fabs(v.X) < 1024.f && std::fabs(v.Y) < 1024.f && v.Z > -96.f && v.Z < 704.f;
            };

            if (loadMap(index, 0, "MirageEditorRoom"))
            {
                Where start;
                WaitFor(10.0, [&]
                {
                    start = where();
                    return start.walking;
                });
                spdlog::info("Self-test: editor map loaded, the player: {}", start.text);
                s.notes.push_back(fmt::format("loaded {}: the player at [{:.0f}, {:.0f}, {:.0f}]{}", start.map,
                                              start.at.X, start.at.Y,
                                              start.at.Z, start.walking ? ", on the floor" : ""));
                if (Lower(start.map) != "mirageeditorroom") p.Problem(
                    "the level loaded is " + start.map + ", not MirageEditorRoom");
                else if (!inRoom(start.at) || !start.walking) p.Problem(
                    "the player isn't standing in the editor's room");

                // Walked forward for a second of game time: somewhere else on the room's floor
                std::string forward;
                OnGameThread([&] { forward = KeyFor(game::Controller(), "GBA_MoveForward", "W"); });
                if (!HoldKey(forward, 1.0)) p.Problem("the forward key couldn't be pressed (no engine input)");
                const double settle = GameSeconds();
                while (!g_aborted && GameSeconds() - settle < 0.5) WaitTicks(1);
                const Where end = where();
                const float walked = std::hypot(end.at.X - start.at.X, end.at.Y - start.at.Y);
                s.notes.push_back(fmt::format("walked {:.0f} units across the room", walked));
                if (walked < 100.f) p.
                        Problem(fmt::format("walking forward moved the player only {:.0f} units", walked));
                else if (!inRoom(end.at) || !end.walking) p.Problem(
                    "the walk didn't end on the room's floor: " + end.text);

                // The map-test mod's layer gives the room a checkpoint (levels/MirageEditorRoom.toml, at [512, -512]): the
                // game's Restart Checkpoint brings a new player there (once spawned: its class compiles on a worker first)
                if (!WaitFor(30.0, []
                {
                    bool spawned = false;
                    OnGameThread([&] { spawned = mirage::layers::Find("map-test", "RoomCheckpoint") != nullptr; });
                    return spawned;
                }))
                    p.Problem("the map-test mod's checkpoint didn't spawn in the room");
                else if (!RestartAndWait()) p.Problem(
                    "no new player came after a checkpoint restart (the mod's checkpoint)");
                else
                {
                    Where back;
                    WaitFor(10.0, [&]
                    {
                        back = where();
                        return back.walking;
                    });
                    const float off = std::hypot(back.at.X - 512.f, back.at.Y + 512.f);
                    s.notes.push_back(fmt::format(
                        "after a checkpoint restart: {}, {:.0f} units from the mod's checkpoint", back.text, off));
                    if (off > 64.f) p.
                            Problem("the restart didn't put the player at the mod's checkpoint: " + back.text);
                }
            }

            // Back to the test level
            const std::string want = Lower(g_options.map);
            for (int i = 0; i < static_cast<int>(maps.size()); ++i)
                if (Lower(maps[static_cast<std::size_t>(i)].file) == want)
                {
                    loadMap(i, std::min(g_options.checkpoint,
                                        static_cast<int>(maps[static_cast<std::size_t>(i)].checkpoints.size())),
                            g_options.map);
                    break;
                }
            End(s);
        }

        // Step 26, with tests/mods/mission-test: an objective in the Prologue. The step writes the mod's level layer (an objective
        // 350 units in front of the player, a door behind it) and the mod's Kismet layer wires the objective's event to its
        // door-opening action. The game's own HUD message shows the goal; walking in (the forward key held) makes the objective
        // the active checkpoint, shows the game's message for it, fires the event and opens the door; a checkpoint restart puts
        // the new player on the objective, which counts itself reached again and opens the new door. The level's own checkpoint
        // is put back and the layer removed at the end.
        void TestMission()
        {
            Step &s = Begin("Mirage mission");
            Probe p(s);
            std::filesystem::path dir;
            for (const auto &m: mirage::mods::List())
                if (m.id == "mission-test" && m.loaded) dir = m.dir;
            if (dir.empty())
            {
                p.Problem("the mission-test mod isn't loaded (tests/mods/mission-test)");
                End(s);
                return;
            }
            const std::filesystem::path file = dir / "levels" / "edge_p.toml";
            std::error_code ec;
            std::filesystem::remove(file, ec); // One left by a run that stopped halfway

            // The game's checkpoint manager (one, in the TdGameData data store) and the level's checkpoint, put back at the end
            const auto manager = []
            {
                Classes::UTdCheckpointManager *m = nullptr;
                const auto &objects = Classes::UObject::GetGlobalObjects();
                for (std::size_t i = 0; i < objects.Num() && !m; ++i)
                {
                    auto *o = objects.GetByIndex(i);
                    if (o && o->IsA(Classes::UTdCheckpointManager::StaticClass()) && o->GetName().rfind("Default__", 0)
                        != 0)
                        m = static_cast<Classes::UTdCheckpointManager *>(o);
                }
                return m;
            };
            const auto active = [&]
            {
                std::string name;
                OnGameThread([&]
                {
                    if (auto *m = manager()) name = m->ActiveCheckpoint.IsValid()
                                                        ? m->ActiveCheckpoint.ToString()
                                                        : "";
                });
                return name;
            };
            std::string map;
            Classes::FVector start{};
            int yaw = 0;
            OnGameThread([&]
            {
                map = Lower(game::MapName());
                if (auto *pawn = game::Pawn())
                {
                    start = pawn->Location;
                    yaw = pawn->Rotation.Yaw;
                }
            });
            const std::string before = active();
            if (map != "edge_p" || before.empty())
            {
                p.Problem(
                    "needs the Prologue with a checkpoint active (map " + map + ", checkpoint \"" + before + "\")");
                End(s);
                return;
            }
            const float rad = static_cast<float>(yaw & 0xFFFF) * 6.2831853f / 65536.f;
            const float fx = std::cos(rad), fy = std::sin(rad);
            const Classes::FVector goal{start.X + fx * 350.f, start.Y + fy * 350.f, start.Z};
            const Classes::FVector door{start.X + fx * 800.f, start.Y + fy * 800.f, start.Z};
            {
                std::filesystem::create_directories(file.parent_path(), ec);
                std::ofstream out(file, std::ios::binary);
                out << "# Written by the self-test (Mirage mission) in front of the player; removed when it ends\n"
                        << fmt::format("[[actor]]\nname = \"Objective\"\nclass = \"classes/MirageObjective.uc\"\n"
                                       "location = [{:.1f}, {:.1f}, {:.1f}]\nrotation = [0, {}, 0]\n\n", goal.X, goal.Y,
                                       goal.Z, yaw & 0xFFFF)
                        << fmt::format(
                            "[[actor]]\nname = \"Door\"\nclass = \"classes/MirageDoor.uc\"\nlocation = [{:.1f}, {:.1f}, {:.1f}]\n",
                            door.X, door.Y, door.Z);
            }
            // A property of a layer actor of the mod's classes, read by name
            const auto prop = [](const char *name, const char *member)
            {
                int v = -1;
                OnGameThread([&]
                {
                    if (auto *a = mirage::layers::Find("mission-test", name))
                        v = mirage::reflect::GetInt(mirage::reflect::Resolve(a->Class, a, member));
                });
                return v;
            };
            const auto doorAt = []
            {
                Classes::FVector at{};
                bool blocks = false;
                OnGameThread([&]
                {
                    if (auto *a = mirage::layers::Find("mission-test", "Door"))
                    {
                        at = a->Location;
                        blocks = a->bCollideActors && a->bBlockActors;
                    }
                });
                return std::pair{at, blocks};
            };
            // The game's on-screen message: a Supers message scene open with this text
            const auto hudShows = [](const std::string &text)
            {
                bool shown = false;
                OnGameThread([&]
                {
                    const auto &objects = Classes::UObject::GetGlobalObjects();
                    for (std::size_t i = 0; i < objects.Num() && !shown; ++i)
                    {
                        auto *o = objects.GetByIndex(i);
                        if (!o || !o->IsA(Classes::UTdUIScene_SupersMessage::StaticClass()) || o->GetName().rfind(
                                "Default__", 0) == 0) continue;
                        auto *scene = static_cast<Classes::UTdUIScene_SupersMessage *>(o);
                        auto *client = static_cast<Classes::UGameUISceneClient *>(scene->SceneClient);
                        bool open = false;
                        if (client)
                            for (std::size_t k = 0; k < client->ActiveScenes.Num(); ++k)
                                open |= client->ActiveScenes[k] == scene;
                        shown = open && scene->SupersLabel && scene->SupersLabel->DataSource.MarkupString.IsValid() &&
                                scene->SupersLabel->DataSource.MarkupString.ToString() == text;
                    }
                });
                return shown;
            };

            if (!WaitFor(30.0, [&] { return prop("Objective", "bReached") >= 0 && doorAt().second; }))
                p.Problem("the objective and its door didn't spawn (their classes compile first; the log says why)");
            else
            {
                const Classes::FVector closed = doorAt().first;
                if (!WaitFor(5.0, [&] { return hudShows("Reach the marker"); })) p.Problem(
                    "the game's HUD doesn't show the objective's goal");
                else s.notes.push_back("the game's HUD shows the goal");

                // Walked in: reached, the active checkpoint, the game's message, the door open
                std::string forward;
                OnGameThread([&] { forward = KeyFor(game::Controller(), "GBA_MoveForward", "W"); });
                HoldKey(forward, 2.0, {});
                if (!WaitFor(5.0, [&] { return prop("Objective", "bReached") == 1; })) p.Problem(
                    "walking into the objective didn't reach it");
                else
                {
                    const auto [opened, blocks] = doorAt();
                    s.notes.push_back(fmt::format(
                        "reached: checkpoint \"{}\" (was \"{}\"), {} event(s) fired, the door {:.0f} units up{}",
                        active(), before, prop("Objective", "Fired"), opened.Z - closed.Z,
                        blocks ? ", still blocking" : ""));
                    if (active() != "Mirage_Objective") p.Problem(
                        "the objective isn't the active checkpoint: " + active());
                    if (prop("Objective", "Fired") < 1) p.Problem(
                        "the objective fired no MirageSeqEvent_ObjectiveReached (the Kismet layer)");
                    if (opened.Z - closed.Z < 200.f || blocks) p.Problem("the mod's action didn't open the door");
                    if (!WaitFor(5.0, [&] { return hudShows("Objective reached: the door is open"); }))
                        p.Problem("the game's HUD doesn't show the objective reached");

                    // A restart from the objective: the player on it, the objective reached again and the new door open
                    if (!RestartAndWait()) p.Problem(
                        "no new player came after a checkpoint restart (from the objective)");
                    else
                    {
                        Classes::FVector at{};
                        OnGameThread([&] { if (auto *pawn = game::Pawn()) at = pawn->Location; });
                        const float off = std::hypot(at.X - goal.X, at.Y - goal.Y);
                        const bool again = WaitFor(30.0, [&]
                        {
                            return prop("Objective", "bReached") == 1 && prop(
                                       "Objective", "Fired") >= 1;
                        });
                        const auto [door2, blocks2] = doorAt();
                        s.notes.push_back(fmt::format(
                            "after a restart: the player {:.0f} units from the objective; it is {}reached, the door {:.0f} "
                            "units up", off, again ? "" : "not ", door2.Z - closed.Z));
                        if (off > 64.f) p.Problem(
                            fmt::format("the restart put the player {:.0f} units from the objective", off));
                        if (!again) p.Problem(
                            "the restarted objective didn't count itself reached (from the active checkpoint)");
                        if (door2.Z - closed.Z < 200.f || blocks2) p.Problem("the door is closed after the restart");
                    }
                }
            }

            // The level's own checkpoint back, the layer gone
            std::filesystem::remove(file, ec);
            const std::wstring back(before.begin(), before.end());
            OnGameThread([&] { if (auto *m = manager()) m->SetActiveCheckpoint(Classes::FString(back.c_str())); });
            if (!WaitFor(10.0, [&] { return prop("Objective", "bReached") < 0; })) p.Problem(
                "the objective stayed after its layer was removed");
            if (active() != before) p.Problem("the level's checkpoint wasn't put back: " + active());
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

        // Step 27's mod evaluator: lines of Lua in profile-lua's own state. An
        // expression gives its value, a statement none, a global set by one line is there for the next, print is captured,
        // the game is reachable (mirage.pawn()), errors come back as Lua's message without stopping the mod, and the profiler
        // counts the lines.
        void TestConsole()
        {
            Step &s = Begin("Mirage console");
            Probe p(s);
            if (!modules::Find("Console")) p.Problem("the Console module is missing");
            struct Case
            {
                const char *code;
                bool ok;
                const char *value;
                const char *printed;
            };
            const Case cases[] = {
                {"1 + 2", true, "3", ""},
                {"selftestX = 41", true, "", ""},
                {"selftestX + 1", true, "42", ""},
                {"print('hi', 2)", true, "", "hi\t2\n"},
                {"mirage.pawn() ~= nil", true, "true", ""},
                {"error('boom')", false, "", ""},
                {"local t = {} ; t.x.y = 1", false, "", ""},
            };
            int passed = 0;
            for (const Case &c: cases)
            {
                mirage::mods::EvalResult r;
                OnGameThread([&] { r = mirage::mods::Eval("profile-lua", c.code); });
                const bool good = r.ok == c.ok && (!c.ok || (r.value == c.value && r.printed == c.printed)) &&
                                  (c.ok || !r.error.empty());
                if (good) ++passed;
                else p.Problem(fmt::format("`{}`: ok {}, value \"{}\", printed \"{}\", error \"{}\"", c.code, r.ok,
                                           r.value, r.printed, r.error));
                if (!c.ok && std::string(c.code).find("boom") != std::string::npos && r.error.find("boom") ==
                    std::string::npos)
                    p.Problem("the error's message didn't come back: " + r.error);
            }
            s.notes.push_back(fmt::format("{} of {} lines as expected", passed, std::size(cases)));
            // The mod still runs after the errors, and its lines were profiled
            mirage::mods::EvalResult after;
            OnGameThread([&] { after = mirage::mods::Eval("profile-lua", "selftestX"); });
            if (after.value != "41") p.Problem(
                "profile-lua's state after the errors: selftestX is \"" + after.value + "\"");
            bool profiled = false;
            for (const auto &m: mirage::mods::profile::List())
                if (m.id == "profile-lua")
                    for (const auto &c: m.callbacks)
                        profiled |= c.what == "console line" && c.calls >= std::size(cases);
            if (!profiled) p.Problem("the profiler didn't count the console lines");
            mirage::mods::EvalResult missing;
            OnGameThread([&] { missing = mirage::mods::Eval("no-such-mod", "1"); });
            if (missing.ok) p.Problem("a line ran in a mod that doesn't exist");
#if MIRAGE_GAME
            OnGameThread([&]
            {
                namespace repl = mirage::repl;
                auto *pawn = game::Pawn();
                if (!pawn)
                {
                    p.Problem("the live console has no pawn");
                    return;
                }
                const float baseline = pawn->GroundSpeed;
                const auto read = repl::Evaluate("mirage.pawn().GroundSpeed");
                const auto edit = repl::Evaluate("local p = mirage.pawn(); p.GroundSpeed = p.GroundSpeed + 13");
                if (!read.ok || !edit.ok || pawn->GroundSpeed != baseline + 13.f) p.Problem(
                    "live console property read or edit failed");
                const auto failed = repl::Evaluate("mirage.pawn().GroundSpeed = 10; error('undo me')");
                if (failed.ok || pawn->GroundSpeed != baseline + 13.f) p.Problem(
                    "a failed live console command did not roll back");
                if (!repl::Evaluate(":revert").ok || pawn->GroundSpeed != baseline) p.Problem(
                    "the live console could not undo its edit");
                repl::Close();
            });
#endif
            End(s);
        }

        // Step 27's Kismet node editor (features/misc/kismet_editor.h), driven through the functions its window calls: the
        // Prologue's root sequence opened; an op added, a touch event linked to it and one of the event's links unlinked, all
        // live; saved into tests/mods/kismet-editor-test's Kismet layer, which applies them (the editor's own edits undone);
        // another op added and discarded; an undo of the last edit; a variable made and linked to a new op's slot, unlinked
        // and linked again, the op moved and a property of it set; a level op removed with its links and put back by an
        // undo; all of that saved too (varlink, set, remove in the layer); an event of the editor's fired with a breakpoint
        // on the op it leads to, which pauses the game until Continue; the layer file removed at the end puts it all back.
        void TestKismetEditor()
        {
            Step &s = Begin("Mirage Kismet editor");
            Probe p(s);
#if !MIRAGE_FEATURE_KISMET_EDITOR
            p.Problem("built without the Kismet Editor feature");
#else
            namespace ki = mirage::kismet;
            std::filesystem::path dir;
            for (const auto &m: mirage::mods::List())
                if (m.id == "kismet-editor-test" && m.loaded) dir = m.dir;
            if (dir.empty())
            {
                p.Problem("the kismet-editor-test mod isn't loaded");
                End(s);
                return;
            }
            const std::filesystem::path file = dir / "kismet" / "edge_p.toml";
            std::error_code ec;
            std::filesystem::remove(file, ec);
            if (!modules::Find("Kismet Editor")) p.Problem("the Kismet Editor module is missing");

            // The root sequence, opened
            std::string root;
            OnGameThread([&]
            {
                for (auto *q: ki::Sequences())
                {
                    const auto info = ki::ReadSequence(q, false);
                    if (info.parent.empty() && info.level == "Edge_p") root = info.path;
                }
            });
            bool opened = false;
            ki::Sequence graph;
            OnGameThread([&]
            {
                opened = kismet_editor::Open(root);
                graph = kismet_editor::Graph();
            });
            if (!opened || graph.ops.empty())
            {
                p.Problem("the Prologue's root sequence didn't open (" + root + ")");
                End(s);
                return;
            }
            int placed = 0;
            for (const auto &op: graph.ops) placed += op.x != 0 || op.y != 0;
            s.notes.push_back(fmt::format("{}: {} objects, {} with the designers' positions kept", root,
                                          graph.ops.size(), placed));

            // A touch event of this sequence with a link out, its name unique in Edge_p itself (how a layer can name it)
            std::map<std::string, int> names;
            OnGameThread([&]
            {
                for (auto *o: ki::LevelObjects()) if (ki::LevelOf(o) == "Edge_p") ++names[o->GetName()];
            });
            const ki::Op *event = nullptr;
            for (const auto &op: graph.ops)
                if (!event && op.cls == "SeqEvent_Touch" && names[op.name] == 1 && !op.outputs.empty() && !op.outputs[0]
                    .links.empty()) event = &op;
            if (!event)
            {
                p.Problem("no touch event with a link in the root sequence");
                End(s);
                return;
            }
            const ki::Link old = event->outputs[0].links[0];
            const std::string eventPath = event->path;
            std::string logPath, why;
            std::vector<std::string> edits;
            bool linked = false, unlinked = false;
            OnGameThread([&]
            {
                logPath = kismet_editor::Add("SeqAct_Log", 0, 0, &why);
                linked = !logPath.empty() && kismet_editor::Link(eventPath, 0, logPath, 0, &why);
                unlinked = kismet_editor::Unlink(eventPath, 0, old.op, old.input, &why);
                graph = kismet_editor::Graph();
                edits = kismet_editor::Edits();
            });
            const auto targetsOf = [&](const ki::Sequence &g)
            {
                std::string t;
                for (const auto &op: g.ops)
                    if (op.path == eventPath && !op.outputs.empty())
                        for (const auto &l: op.outputs[0].links) t += l.op + ";";
                return t;
            };
            const std::string live = targetsOf(graph);
            s.notes.push_back(fmt::format("live: {} edits ({})", edits.size(), edits.empty() ? "" : edits.front()));
            if (logPath.empty() || !linked || !unlinked) p.Problem("an edit failed: " + why);
            if (live.find(logPath) == std::string::npos || live.find(old.op + ";") != std::string::npos)
                p.Problem("the live graph doesn't show the edits: " + live);
            if (edits.size() != 3) p.Problem(fmt::format("{} edits listed, not 3", edits.size()));

            // Saved: the layer applies them, the editor's own are undone
            bool saved = false;
            OnGameThread([&]
            {
                saved = kismet_editor::Save("kismet-editor-test", &why);
                edits = kismet_editor::Edits();
            });
            if (!saved) p.Problem("Save failed: " + why);
            std::vector<mirage::kismet_layers::Entry> entries;
            const bool applied = WaitFor(10.0, [&]
            {
                entries.clear();
                OnGameThread([&]
                {
                    for (auto &e: mirage::kismet_layers::List())
                        if (e.mod == "kismet-editor-test") entries.push_back(e);
                });
                return entries.size() == 3;
            });
            int problems = 0;
            for (const auto &e: entries) problems += !e.problem.empty();
            std::string after;
            OnGameThread([&]
            {
                kismet_editor::Open(root);
                after = targetsOf(kismet_editor::Graph());
            });
            s.notes.push_back(fmt::format("saved: the layer has {} entries, {} skipped; the event now leads to {}",
                                          entries.size(), problems, after));
            if (!applied || problems) p.Problem("the saved layer didn't apply its 3 entries");
            if (!edits.empty()) p.Problem("the editor still lists edits after saving");
            if (after.find("SeqAct_Log") == std::string::npos || after.find(old.op + ";") != std::string::npos)
                p.Problem("after saving, the event doesn't lead to a log op alone: " + after);

            // Discarded: an op added and taken back
            std::size_t before = 0, added = 0, discarded = 0;
            OnGameThread([&]
            {
                before = kismet_editor::Graph().ops.size();
                kismet_editor::Add("Engine.SeqAct_Log", 100, 100, &why);
                added = kismet_editor::Graph().ops.size();
                kismet_editor::Discard();
                discarded = kismet_editor::Graph().ops.size();
            });
            if (added != before + 1 || discarded != before) p.Problem(
                fmt::format("discard: {} ops, {} after adding, {} after discarding", before, added, discarded));

            const auto opOf = [](const ki::Sequence &g, const std::string &path) -> const ki::Op *
            {
                for (const auto &op: g.ops) if (op.path == path) return &op;
                return nullptr;
            };
            const auto inbound = [](const ki::Sequence &g, const std::string &path)
            {
                int n = 0;
                for (const auto &op: g.ops)
                    for (const auto &out: op.outputs)
                        for (const auto &l: out.links) n += l.op == path;
                return n;
            };
            const auto tail = [](const std::string &path) { return path.substr(path.rfind('.') + 1); };

            // Undo: the last edit only
            std::size_t undone = 0;
            OnGameThread([&]
            {
                kismet_editor::Add("SeqAct_Log", 10, 10, &why);
                kismet_editor::Add("SeqAct_Log", 20, 20, &why);
                kismet_editor::UndoLast();
                undone = kismet_editor::Edits().size();
                kismet_editor::Discard();
            });
            if (undone != 1) p.Problem(fmt::format("undo: {} edits left of 2, not 1", undone));

            // Variable links, a property, a move: on a new log op and a new object variable
            std::string log2, var, slotDesc;
            int slot = -1;
            bool varLinked = false, varShown = false, varUnlinked = false, moved = false, setOk = false;
            std::string property, before2, after2;
            OnGameThread([&]
            {
                log2 = kismet_editor::Add("Engine.SeqAct_Log", 300, 300, &why);
                var = kismet_editor::Add("Engine.SeqVar_Object", 300, 450, &why);
                const ki::Sequence g = kismet_editor::Graph();
                if (const ki::Op *op = opOf(g, log2))
                    for (int i = 0; i < static_cast<int>(op->variables.size()) && slot < 0; ++i)
                        if (kismet_editor::LinkVariable(log2, i, var, &why)) slot = i, slotDesc = op->variables[i].desc;
                varLinked = slot >= 0;
                const ki::Sequence linkedGraph = kismet_editor::Graph(); // Kept: opOf points into it
                if (varLinked)
                    if (const ki::Op *op = opOf(linkedGraph, log2); op && slot < static_cast<int>(op->variables.size()))
                        for (const auto &v: op->variables[slot].variables) varShown |= v == var;
                varUnlinked = varLinked && kismet_editor::UnlinkVariable(log2, slot, var, &why) &&
                              kismet_editor::LinkVariable(log2, slot, var, &why);
                moved = kismet_editor::Move(log2, 333, 444, &why);
                const ki::Sequence movedGraph = kismet_editor::Graph();
                if (const ki::Op *op = opOf(movedGraph, log2)) moved &= op->x == 333 && op->y == 444;
                for (const auto &prop: kismet_editor::Properties(log2))
                    if (prop.editable && prop.kind == "Bool" && prop.name != "bActive")
                    {
                        property = prop.name;
                        before2 = prop.value;
                        break;
                    }
                if (!property.empty())
                {
                    setOk = kismet_editor::Set(log2, property, before2 == "true" ? "false" : "true", &why);
                    for (const auto &prop: kismet_editor::Properties(log2)) if (prop.name == property) after2 = prop.value;
                }
            });
            s.notes.push_back(fmt::format("variables: {} linked to {}'s slot {} ({}); {} set {} -> {}", tail(var), tail(log2), slot,
                                          slotDesc, property, before2, after2));
            if (!varLinked || !varShown) p.Problem("a variable link wasn't made or isn't in the graph: " + why);
            if (!varUnlinked) p.Problem("a variable link didn't unlink and link again: " + why);
            if (!moved) p.Problem("a move didn't take: " + why);
            if (property.empty() || !setOk || after2 == before2) p.Problem("a property set didn't take: " + why);

            // A level op removed with its links, then put back by an undo
            int linksBefore = 0, linksGone = -1, linksBack = -1;
            bool gone = false, back2 = false;
            std::string removed;
            OnGameThread([&]
            {
                const ki::Sequence g = kismet_editor::Graph();
                for (const auto &op: g.ops)
                    if (removed.empty() && op.kind == ki::Op::Kind::Action && inbound(g, op.path) > 0 && names[op.name] == 1)
                        removed = op.path;
                linksBefore = inbound(g, removed);
                if (kismet_editor::Remove(removed, &why))
                {
                    const ki::Sequence after = kismet_editor::Graph();
                    gone = !opOf(after, removed);
                    linksGone = inbound(after, removed);
                }
                kismet_editor::UndoLast();
                const ki::Sequence again = kismet_editor::Graph();
                back2 = opOf(again, removed) != nullptr;
                linksBack = inbound(again, removed);
            });
            s.notes.push_back(fmt::format("remove: {} ({} links in) removed and put back with {}", tail(removed), linksBefore, linksBack));
            if (removed.empty() || !gone || linksGone != 0) p.Problem("a level op wasn't removed: " + why);
            if (!back2 || linksBack != linksBefore) p.Problem("undoing a removal didn't put the op and its links back");

            // Saved with the new kinds: variable links, sets, a removal
            std::size_t pending = 0;
            OnGameThread([&]
            {
                kismet_editor::Remove(removed, &why);
                pending = kismet_editor::Edits().size();
                saved = kismet_editor::Save("kismet-editor-test", &why);
            });
            const std::size_t expect = 3 + pending; // The first save's 3, then these
            const bool applied2 = WaitFor(10.0, [&]
            {
                entries.clear();
                OnGameThread([&]
                {
                    for (auto &e: mirage::kismet_layers::List())
                        if (e.mod == "kismet-editor-test") entries.push_back(e);
                });
                return entries.size() == expect;
            });
            problems = 0;
            std::string skipped;
            for (const auto &e: entries)
                if (!e.problem.empty()) ++problems, skipped += e.what + ": " + e.problem + "; ";
            bool removedByLayer = false;
            OnGameThread([&]
            {
                kismet_editor::Open(root);
                removedByLayer = !opOf(kismet_editor::Graph(), removed);
            });
            s.notes.push_back(fmt::format("second save: {} edits, the layer has {} entries, {} skipped", pending, entries.size(), problems));
            if (!saved || !applied2 || problems) p.Problem("the second save didn't apply: " + why + " " + skipped);
            if (!removedByLayer) p.Problem("the layer didn't remove " + removed);

            // Debugging: an event of the editor's fired, a breakpoint on the op it leads to pauses the game, Continue resumes
            std::string remote, logged;
            bool fired = false;
            Module *editor = modules::Find("Kismet Editor");
            bool editorWas = false;
            OnRenderThread([&]      // Breakpoints are checked by the module's tick, which runs only while it's enabled
            {
                editorWas = editor && editor->Enabled();
                if (editor && !editorWas) editor->SetEnabled(true);
            });
            OnGameThread([&]
            {
                remote = kismet_editor::Add("Engine.SeqEvent_RemoteEvent", 600, 300, &why);
                logged = kismet_editor::Add("Engine.SeqAct_Log", 800, 300, &why);
                kismet_editor::Link(remote, 0, logged, 0, &why);
                kismet_editor::Break(logged, true);
                fired = kismet_editor::Fire(remote, "", &why);
            });
            std::string broke;
            const bool paused = fired && WaitFor(5.0, [&]
            {
                OnGameThread([&] { broke = kismet_editor::BrokeAt(); });
                return broke == logged;
            });
            bool worldPaused = false, resumed = false;
            OnGameThread([&]
            {
                auto *pawn = game::Pawn();
                worldPaused = pawn && pawn->WorldInfo && pawn->WorldInfo->Pauser;
                resumed = kismet_editor::Continue() && kismet_editor::BrokeAt().empty();
            });
            const bool unpaused = WaitFor(3.0, [&]
            {
                bool still = true;
                OnGameThread([&]
                {
                    auto *pawn = game::Pawn();
                    still = pawn && pawn->WorldInfo && pawn->WorldInfo->Pauser;
                });
                return !still;
            });
            OnGameThread([&]
            {
                kismet_editor::Break(logged, false);
                kismet_editor::Discard();
            });
            OnRenderThread([&] { if (editor && !editorWas) editor->SetEnabled(false); });
            s.notes.push_back(fmt::format("debugger: fired {}, broke at {}, world paused {}, resumed {}", tail(remote), tail(broke),
                                          worldPaused, unpaused));
            if (!fired) p.Problem("the event didn't fire: " + why);
            if (!paused) p.Problem("the breakpoint didn't stop at the log op");
            if (!worldPaused) p.Problem("the breakpoint didn't pause the game");
            if (!resumed || !unpaused) p.Problem("Continue didn't resume the game");

            // The layer file removed: the graph as the level has it
            std::filesystem::remove(file, ec);
            std::string restored;
            const bool back = WaitFor(10.0, [&]
            {
                OnGameThread([&]
                {
                    kismet_editor::Open(root);
                    restored = targetsOf(kismet_editor::Graph());
                });
                return restored.find(old.op + ";") != std::string::npos && restored.find("SeqAct_Log") ==
                       std::string::npos;
            });
            if (!back) p.Problem("removing the layer didn't put the event's link back: " + restored);
            bool returned = false;
            OnGameThread([&] { returned = !removed.empty() && opOf(kismet_editor::Graph(), removed) != nullptr; });
            if (!returned) p.Problem("removing the layer didn't put " + removed + " back");
            OnGameThread([&] { kismet_editor::Open(""); });
#endif
            End(s);
        }

        // Step 27's script editor (features/misc/script_editor.h), on profile-lua's main.lua: listed and opened; an edit saved
        // reloads the mod (Lua mods hot reload); a broken line saved makes the load fail with the error marked on that line;
        // the original saved back loads it again.
        void TestScriptEditor()
        {
            Step &s = Begin("Mirage script editor");
            Probe p(s);
#if !MIRAGE_FEATURE_SCRIPT_EDITOR
            p.Problem("built without the Script Editor feature");
#else
            const auto info = []
            {
                for (const auto &m: mirage::mods::List())
                    if (m.id == "profile-lua") return m;
                return mirage::mods::Info{};
            };
            // The editor's functions run on the render thread (it lays text out with ImGui's fonts)
            std::vector<std::string> files;
            bool opened = false;
            std::string original;
            OnRenderThread([&]
            {
                files = script_editor::Files("profile-lua");
                opened = script_editor::Open("profile-lua", "main.lua");
                original = script_editor::Text();
            });
            if (std::find(files.begin(), files.end(), "main.lua") == files.end() || !opened)
            {
                p.Problem("profile-lua's main.lua isn't listed or doesn't open");
                End(s);
                return;
            }
            if (original.find("mirage.on(\"tick\"") == std::string::npos) p.Problem(
                "the opened text isn't profile-lua's main.lua");
            // Its font (JetBrains Mono Nerd Font, a resource of the DLL) and the menu's icons (Font Awesome) were loaded
            if (!font::g_editor) p.Problem(
                "the script editor's font (JetBrains Mono Nerd Font, resource 901) wasn't loaded");
            if (!font::Icons()) p.Problem("the icon font (Font Awesome) wasn't merged into the menu font");
            const int reloads = info().reloads;

            bool saved = false;
            OnRenderThread([&]
            {
                script_editor::SetText(original + "\n-- edited in the game by the self-test\n");
                saved = script_editor::Save();
            });
            if (!saved) p.Problem("saving failed");
            if (!WaitFor(15.0, [&]
            {
                const auto m = info();
                return m.reloads > reloads && m.loaded;
            }))
                p.Problem("saving an edit didn't reload the mod");

            OnRenderThread([&]
            {
                script_editor::SetText("local broken = = 1\n" + original);
                script_editor::Save();
            });
            int line = 0;
            if (!WaitFor(15.0, [&]
            {
                line = script_editor::ErrorLine();
                return line > 0;
            }))
                p.Problem("a broken file didn't fail to load with its line marked (problem: " + info().problem + ")");
            else s.notes.push_back(fmt::format("broken: error marked on line {} ({})", line, info().problem));
            if (line != 0 && line != 1) p.Problem(fmt::format("the error is marked on line {}, not 1", line));

            OnRenderThread([&]
            {
                script_editor::SetText(original);
                script_editor::Save();
            });
            if (!WaitFor(15.0, [&] { return info().loaded && script_editor::ErrorLine() == 0; }))
                p.Problem("the original saved back didn't load again: " + info().problem);
            s.notes.push_back(fmt::format("profile-lua reloaded {} times by the step", info().reloads - reloads));
#endif
            End(s);
        }

        // The first-party mod mods/mirage-grapple, driven through its console functions (runtime/mods/mods.h Eval): hooked to a
        // point above and ahead of the player, the rope holds (the player never gets farther than its length), lifts the player
        // and is drawn in the world; in Pull mode it reels the player in until it lets go by itself; in Zip mode (the default)
        // it takes the player straight to a point in well under a second; released, the drawing is gone and the mod's move
        // ended with it.
        void TestGrapple()
        {
            Step &s = Begin("Mirage grapple");
            Probe p(s);
            Module *m = modules::Find("Grappling Hook");
            if (!m)
            {
                p.Problem("the Grappling Hook module is missing (mods/mirage-grapple)");
                End(s);
                return;
            }
            OnRenderThread([m] { m->SetEnabled(true); });
            const auto eval = [](const std::string &code)
            {
                mirage::mods::EvalResult r;
                OnGameThread([&] { r = mirage::mods::Eval("mirage-grapple", code); });
                return r;
            };
            const auto shared = [](const char *key)
            {
                char v[128]{};
                mirage::mods::game_api::ShareGet("mirage-grapple", key, v, sizeof v);
                return std::string(v);
            };
            WaitPlayerReady(10.0);
            WaitTicks(3); // The module's first tick registers its move
            Classes::FVector start{};
            int yaw = 0;
            OnGameThread([&]
            {
                if (auto *pawn = game::Pawn())
                {
                    start = pawn->Location;
                    yaw = pawn->Rotation.Yaw;
                }
            });
            const float rad = static_cast<float>(yaw & 0xFFFF) * 6.2831853f / 65536.f;
            const Classes::FVector anchor{
                start.X + std::cos(rad) * 300.f, start.Y + std::sin(rad) * 300.f, start.Z + 700.f
            };
            eval("mirage.setting('mode'):set('Swing')");
            const auto attached = eval(fmt::format("grapple_at({{x = {:.1f}, y = {:.1f}, z = {:.1f}}})", anchor.X,
                                                   anchor.Y, anchor.Z));
            if (attached.value != "true")
            {
                p.Problem("grapple_at didn't hook: " + attached.value + attached.error);
                OnRenderThread([m] { m->SetEnabled(false); });
                End(s);
                return;
            }
            const std::string fallProbe =
                    "local function blocked() return tonumber(mirage.shared('mirage-grapple', 'fall_damage_blocked')) or 0 end; "
                    "local before = blocked(); mirage.call(mirage.pawn(), 'TakeFallingDamage'); return blocked() > before";
            const auto swingDamage = eval(fallProbe);
            if (swingDamage.value != "true") p.Problem(
                "Swing did not intercept fall damage: " + swingDamage.value + swingDamage.error);
            // Swinging: the rope holds and is drawn; the player is lifted off the ground by the yank and swings below the anchor
            float worst = 0.f, highest = start.Z;
            MirageWorldStats stats{};
            stats.size = sizeof stats;
            const double t0 = GameSeconds();
            while (!g_aborted && GameSeconds() - t0 < 1.5)
            {
                WaitTicks(1);
                const float length = util::ParseFloatOr(shared("length"), 0.f), distance = util::ParseFloatOr(
                    shared("distance"), 0.f);
                if (shared("state") == "hooked") worst = std::max(worst, distance - length);
                OnGameThread([&] { if (auto *pawn = game::Pawn()) highest = std::max(highest, pawn->Location.Z); });
            }
            mirage::mods::world::DrawStats(&stats);
            s.notes.push_back(fmt::format(
                "swing: {} ; the player rose {:.0f} units; at most {:.1f} units beyond the rope; {} line(s) drawn",
                eval("grapple_status()").value, highest - start.Z, worst, stats.lines));
            if (worst > 30.f) p.Problem(fmt::format("the player got {:.0f} units beyond the rope's length", worst));
            if (highest - start.Z < 50.f) p.Problem("the hook didn't lift the player");
            if (stats.lines == 0) p.Problem("the rope wasn't drawn in the world");

            // Pulled: the rope reels in until the player is at the anchor, then lets go by itself
            eval("mirage.setting('mode'):set('Pull')");
            const bool arrived = WaitFor(8.0, [&] { return shared("state") == "free"; });
            s.notes.push_back(fmt::format("pull: {} ({})", arrived ? "let go" : "still hooked", shared("released")));
            if (!arrived || shared("released") != "arrived") p.Problem(
                "Pull mode didn't reel the player in to the anchor (" + shared("released") + ")");

            // Released (it already let go when it arrived: again from the console is harmless). The renderer's counts can't show
            // the rope gone: the mod switches the drawing off with it, and no frame counts again.
            eval("grapple_release()");
            if (const auto status = eval("grapple_status()"); status.value != "free") p.Problem(
                "after letting go: " + status.value + status.error);
            eval("mirage.setting('mode'):set('Swing')");
            const auto freeDamage = eval(fallProbe);
            if (freeDamage.value != "false")
                p.Problem("Fall damage was still intercepted after releasing: " + freeDamage.value + freeDamage.error);

            // Zipped (the default mode): straight to a point ahead and above, from wherever the player is now, letting go there
            // by itself; at the zip's speed that takes well under a second, which falling or Pull's reel can't do
            eval("mirage.setting('mode'):set('Zip')");
            Classes::FVector from{};
            OnGameThread([&] { if (auto *pawn = game::Pawn()) from = pawn->Location; });
            const Classes::FVector target{
                from.X + std::cos(rad) * 600.f, from.Y + std::sin(rad) * 600.f, from.Z + 300.f
            };
            const auto zipped = eval(fmt::format("grapple_at({{x = {:.1f}, y = {:.1f}, z = {:.1f}}})", target.X,
                                                 target.Y, target.Z));
            const double z0 = GameSeconds();
            const bool there = zipped.value == "true" && WaitFor(3.0, [&] { return shared("state") == "free"; });
            const double zipSeconds = GameSeconds() - z0;
            s.notes.push_back(fmt::format("zip: {} ({}) in {:.2f} s", zipped.value + zipped.error, shared("released"),
                                          zipSeconds));
            if (!there || shared("released") != "arrived" || zipSeconds > 1.0)
                p.Problem(fmt::format("Zip mode didn't take the player to the point ({}, {:.2f} s)", shared("released"),
                                      zipSeconds));
            OnRenderThread([m] { m->SetEnabled(false); });
            WaitPlayerReady(10.0);
            End(s);
        }

        // Post-processing from mods (render/postfx.h): tests/mods/postfx-lua's tint shader turns the frame's centre pixel the
        // colour it is given (red, then blue: the parameter reaches the shader live), and off, the frame is the game's again; a
        // shader that doesn't compile says why.
        void TestPostfx()
        {
            Step &s = Begin("Mirage post-processing");
            Probe p(s);
            p.Expect("undefined_thing"); // broken.hlsl's compile error, logged on purpose
            const auto eval = [](const std::string &code)
            {
                mirage::mods::EvalResult r;
                OnGameThread([&] { r = mirage::mods::Eval("postfx-lua", code); });
                return r;
            };
            // The centre pixel after the effects of a frame drawn from now
            const auto centre = []
            {
                WaitTicks(3);
                postfx::Probe();
                std::uint32_t argb = 0;
                if (!WaitFor(3.0, [&] { return postfx::ProbeResult(&argb); })) return std::uint32_t{0};
                return argb;
            };
            const auto rgb = [](std::uint32_t c)
            {
                return fmt::format("{} {} {}", (c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF);
            };
            const auto closeTo = [](std::uint32_t c, int r, int g, int b)
            {
                return std::abs(static_cast<int>((c >> 16) & 0xFF) - r) < 12 && std::abs(
                           static_cast<int>((c >> 8) & 0xFF) - g) < 12 &&
                       std::abs(static_cast<int>(c & 0xFF) - b) < 12;
            };
            const std::uint32_t before = centre();
            const auto on = eval("tint_on(1, 0, 0, 1)");
            const std::uint32_t red = centre();
            eval("tint_on(0, 0, 1, 1)");
            const std::uint32_t blue = centre();
            const auto stats = postfx::GetStats();
            eval("tint_off()");
            const std::uint32_t after = centre();
            std::string error;
            WaitFor(3.0, [&]
            {
                error = eval("broken_error()").value;
                return !error.empty();
            });
            eval("broken_off()");
            s.notes.push_back(fmt::format(
                "centre pixel: {} before; {} tinted red; {} tinted blue; {} off ({} effects, {} drawn a frame, {} frames)",
                rgb(before), rgb(red), rgb(blue), rgb(after), stats.effects, stats.drawn, stats.frames));
            s.notes.push_back("broken.hlsl: " + error.substr(0, 160));
            if (on.value != "true") p.Problem("tint_on: " + on.value + on.error);
            if (!before) p.Problem("the probe read no pixel (no frame drawn?)");
            if (!closeTo(red, 255, 0, 0)) p.Problem("the red tint didn't reach the frame: " + rgb(red));
            if (!closeTo(blue, 0, 0, 255)) p.Problem(
                "the blue tint didn't reach the frame (a parameter set while on): " + rgb(blue));
            if (closeTo(after, 0, 0, 255)) p.Problem("the frame stayed blue after the effect was turned off");
            if (error.find("undefined_thing") == std::string::npos) p.Problem(
                "a shader that doesn't compile gave no error naming the problem: " + error);
            End(s);
        }

        // Sound from mods (runtime/audio.h): tests/mods/sound-lua plays its own WAV (a half-second tone): it plays and ends by
        // itself; looped, it plays on until sound_stop; a path out of the mod's folder is refused.
        void TestSound()
        {
            Step &s = Begin("Mirage sound");
            Probe p(s);
            p.Expect("a path inside the mod's folder"); // tone_escape, on purpose
            const auto eval = [](const std::string &code)
            {
                mirage::mods::EvalResult r;
                OnGameThread([&] { r = mirage::mods::Eval("sound-lua", code); });
                return r;
            };
            const auto handle = [](const std::string &v) { return std::atoi(v.c_str()); };
            const auto once = eval("tone_play(false)");
            if (handle(once.value) <= 0)
            {
                p.Problem("sound_play gave no handle: " + once.value + once.error + " (no audio device?)");
                End(s);
                return;
            }
            const bool started = eval("tone_playing(" + once.value + ")").value == "true";
            const double t0 = GameSeconds();
            const bool ended = WaitFor(3.0, [&] { return eval("tone_playing(" + once.value + ")").value == "false"; });
            const double played = GameSeconds() - t0;
            const auto looped = eval("tone_play(true)");
            const double t1 = GameSeconds();
            while (!g_aborted && GameSeconds() - t1 < 0.8) WaitTicks(1);
            const bool still = eval("tone_playing(" + looped.value + ")").value == "true";
            eval("tone_stop(" + looped.value + ")");
            const bool stopped = eval("tone_playing(" + looped.value + ")").value == "false";
            const std::string escape = eval("tone_escape()").value;
            s.notes.push_back(fmt::format(
                "once: handle {}, playing {}, ended after {:.2f} s; looped: still playing after 0.8 s {}, stopped {}; "
                "out of the folder: {}", once.value, started, played, still, stopped, escape));
            if (!started) p.Problem("the sound wasn't playing right after sound_play");
            if (!ended) p.Problem("a half-second sound was still playing after 3 s");
            if (!still) p.Problem("a looping sound stopped by itself");
            if (!stopped) p.Problem("sound_stop didn't stop it");
            if (handle(escape) > 0) p.Problem("a path out of the mod's folder was played");
            End(s);
        }

        void TestFieldLab()
        {
            Step &s = Begin("Mirage Field Lab");
            Probe p(s);
            Module *module = modules::Find("Field Lab");
            if (!module)
            {
                p.Problem("The Field Lab module is missing");
                End(s);
                return;
            }
            const auto eval = [](const char *code)
            {
                mirage::mods::EvalResult result;
                OnGameThread([&] { result = mirage::mods::Eval("tech-demo", code); });
                return result.ok ? result.value : result.error;
            };
            WaitPlayerReady(10.0);
            OnRenderThread([module] { module->SetEnabled(true); });
            if (!HoldKey("F6", 0.05)) p.Problem("Could not press the deployment key");
            const bool deployed = WaitFor(45.0, [&]
            {
                return eval("return field_lab_status().phase ~= 'building' and field_lab_status().phase ~= 'ready'") ==
                       "true";
            }) && eval("return field_lab_status().model") == "true";
            if (!deployed)
            {
                p.Problem("Deployment failed: " + eval("return field_lab_status().message"));
            } else
            {
                Classes::FVector home{};
                std::string forward;
                OnGameThread([&]
                {
                    forward = KeyFor(game::Controller(), "GBA_MoveForward", "W");
                    if (auto *pawn = game::Pawn()) home = pawn->Location;
                });
                if (KeyEvent(forward, true))
                {
                    const bool pulsed = WaitFor(3.0, [&]
                    {
                        return eval("return field_lab_status().pulses == 1") == "true";
                    });
                    KeyEvent(forward, false);
                    if (!pulsed) p.Problem("Entering the scanner did not execute its UnrealScript instrument");
                    if (eval("return field_lab_status().hooks == 1") != "true") p.Problem(
                        "The instrument hook did not run");
                    if (eval("return field_lab_status().impulse") != "true") p.Problem(
                        "The probe did not receive an impulse");
                    if (eval("return field_lab_status().animation") != "true") p.Problem(
                        "The custom animation did not play");
                    if (eval("return field_lab_status().audio") != "true") p.Problem("The mod chime did not play");
                    if (!WaitFor(3.0, [&] { return eval("return field_lab_status().kismet") == "Delay activated"; }))
                        p.Problem("The Kismet action did not activate: " + eval("return field_lab_status().kismet"));
                    if (const auto error = eval("return field_lab_status().shader_error"); !error.empty())
                        p.Problem("The pulse shader failed: " + error);
                    OnGameThread([&] { if (auto *pawn = game::Pawn()) pawn->SetLocation(home); });
                } else
                {
                    p.Problem("Could not press the forward key");
                }
            }
            if (!HoldKey("F7", 0.05)) p.Problem("Could not press the cleanup key");
            if (!WaitFor(3.0, [&]
            {
                return eval(
                           "return field_lab_status().phase == 'ready' and #mirage.actors{class='MirageFieldInstrument'} == 0")
                       == "true";
            }))
                p.Problem("Packing up did not remove the Field Lab");
            OnRenderThread([module] { module->SetEnabled(false); });
            End(s);
        }

        // The first-party mod mods/mirage-blink: the blink key held draws the marker in the world, and let go blinks along the
        // view; a blink straight up to a point 400 above arrives there exactly, in well under the time a jump would take
        // (gravity can't lift her); a second one at once is refused by the cooldown.
        void TestBlink()
        {
            Step &s = Begin("Mirage blink");
            Probe p(s);
            Module *m = modules::Find("Blink");
            if (!m)
            {
                p.Problem("the Blink module is missing (mods/mirage-blink)");
                End(s);
                return;
            }
            OnRenderThread([m] { m->SetEnabled(true); });
            const auto eval = [](const std::string &code)
            {
                mirage::mods::EvalResult r;
                OnGameThread([&] { r = mirage::mods::Eval("mirage-blink", code); });
                return r;
            };
            const auto shared = [](const char *key)
            {
                char v[128]{};
                mirage::mods::game_api::ShareGet("mirage-blink", key, v, sizeof v);
                return std::string(v);
            };
            WaitPlayerReady(10.0);
            WaitGrounded();
            WaitTicks(3); // The module's first tick registers its move

            // A ledge, found as a player would aim at one: from the eye, the blink's 20 cm probe swept in many directions a little
            // downward; where it meets a wall whose top, within reach above the hit, is a floor she fits on, the view is turned
            // that way. The blink then stands on the top (up and over, or straight onto it).
            {
                const std::string eyeText = eval(
                            "string.format('%f %f %f', mirage.camera().location.x, mirage.camera().location.y, mirage.camera().location.z)")
                        .value;
                float eye[3] = {};
                sscanf_s(eyeText.c_str(), "%f %f %f", &eye[0], &eye[1], &eye[2]);
                float top = 0.f, yaw = 0.f, pitch = 0.f, distance = 0.f;
                bool found = false;
                OnGameThread([&]
                {
                    auto *pawn = game::Pawn();
                    if (!pawn) return;
                    const float probeBox[3] = {10.f, 10.f, 10.f}, body[3] = {34.f, 34.f, 96.f};
                    const auto sweep = [&](const float *from, const float *to, const float *box, MirageHit &h)
                    {
                        h = {};
                        h.size = sizeof h;
                        return mirage::mods::game_api::WorldTrace(nullptr, from, to, box, MIRAGE_TRACE_ACTORS,
                                                                  reinterpret_cast<MirageObject *>(pawn), &h) == 1;
                    };
                    for (int down = 1; down <= 4 && !found; ++down)
                    {
                        const float pa = -0.06f * static_cast<float>(down); // About 3.5 to 14 degrees down
                        for (int i = 0; i < 64 && !found; ++i)
                        {
                            const float ya = static_cast<float>(i) * 6.2831853f / 64.f;
                            const float dir[3] = {
                                std::cos(pa) * std::cos(ya), std::cos(pa) * std::sin(ya), std::sin(pa)
                            };
                            const float farEnd[3] = {
                                eye[0] + dir[0] * 1000.f, eye[1] + dir[1] * 1000.f, eye[2] + dir[2] * 1000.f
                            };
                            MirageHit wall;
                            if (!sweep(eye, farEnd, probeBox, wall) || wall.time <= 0.15f || std::abs(wall.normal[2]) >
                                0.3f) continue;
                            // The top: her body dropped onto the wall's far side of the face, from within reach above the hit
                            const float x = wall.location[0] - wall.normal[0] * 60.f, y =
                                    wall.location[1] - wall.normal[1] * 60.f;
                            const float from[3] = {x, y, wall.location[2] + 150.f + body[2]}, to[3] = {
                                x, y, wall.location[2] - 20.f
                            };
                            MirageHit land;
                            if (!sweep(from, to, body, land) || land.time <= 0.f || land.normal[2] < 0.7f) continue;
                            const float floorTop = land.location[2] - body[2];
                            if (floorTop <= wall.location[2] + 5.f) continue; // Not above the hit: no ledge
                            top = floorTop;
                            yaw = ya;
                            pitch = pa;
                            distance = wall.time * 1000.f;
                            found = true;
                        }
                    }
                });
                if (!found)
                {
                    s.notes.push_back("ledge: no wall with a top within reach seen from the eye (not checked)");
                } else
                {
                    constexpr float kUnits = 65536.f / 6.2831853f;
                    int pitchWas = 0, yawWas = 0;
                    OnGameThread([&]
                    {
                        if (auto *pc = game::Controller())
                        {
                            pitchWas = pc->Rotation.Pitch, yawWas = pc->Rotation.Yaw;
                            pc->Rotation.Yaw = static_cast<int>(yaw * kUnits) & 0xFFFF;
                            pc->Rotation.Pitch = static_cast<int>(pitch * kUnits) & 0xFFFF;
                        }
                    });
                    WaitTicks(3);
                    const std::string aimed = eval("blink_target()").value;
                    char kind[32] = {};
                    float sx = 0.f, sy = 0.f, sz = 0.f;
                    sscanf_s(aimed.c_str(), "%31s %f %f %f", kind, static_cast<unsigned>(sizeof kind), &sx, &sy, &sz);
                    s.notes.push_back(fmt::format(
                        "ledge: a wall {:.0f} away, its top {:.0f} above the eye; aimed at it: {}", distance,
                        top - eye[2], aimed));
                    // Up and over (a mantle), or straight onto the top: either way she stands on it (her middle a half height up)
                    if (std::string(kind) != "ledge" && std::string(kind) != "floor")
                        p.Problem("aimed at a wall below a ledge, the blink found '" + aimed + "', not the ledge");
                    else if (sz < top + 40.f) p.Problem(
                        fmt::format("the blink's spot ({:.0f}) isn't on the top ({:.0f})", sz, top));
                    OnGameThread([&]
                    {
                        if (auto *pc = game::Controller())
                        {
                            pc->Rotation.Pitch = pitchWas;
                            pc->Rotation.Yaw = yawWas;
                        }
                    });
                    WaitTicks(2);
                }
            }

            // The key: held, the marker is drawn; let go, a blink along the view (wherever that ends: floor, wall or air)
            const std::string aimed = eval("blink_target()").value;
            const int blinksBefore = std::atoi(eval("blink_count()").value.c_str());
            // A saved count: one more is this blink
            int drawn = 0;
            std::string armSequence;
            float handAhead = -1e9f; // How far in front of the eye, along the view, the left hand got
            const int upperBody = mirage::anim::SlotFromName("UpperBody");
            HoldKey("F", 0.4, [&]
            {
                MirageWorldStats stats{};
                stats.size = sizeof stats;
                mirage::mods::world::DrawStats(&stats);
                drawn = std::max(drawn, static_cast<int>(stats.lines));
                // HoldKey runs this on the game thread
                [&]
                {
                    auto *pawn = game::Pawn();
                    if (!pawn || !pawn->Mesh1p || !pawn->Controller) return;
                    const auto st = mirage::anim::Get(pawn, upperBody);
                    if (st.playing) armSequence = st.sequence;
                    Classes::FVector hand{};
                    mirage::call::Params c(pawn->Mesh1p, "GetBoneLocation");
                    c.SetName("BoneName", "LeftHand");
                    c.Set("Space", std::int32_t{0});
                    if (!mirage::call::Call(pawn->Mesh1p, c)) return;
                    c.GetRaw("ReturnValue", &hand, sizeof hand);
                    const float yaw = static_cast<float>(pawn->Controller->Rotation.Yaw & 0xFFFF) * 6.2831853f /
                                      65536.f;
                    const float ahead = (hand.X - pawn->Location.X) * std::cos(yaw) + (hand.Y - pawn->Location.Y) *
                                        std::sin(yaw);
                    handAhead = std::max(handAhead, ahead);
                }();
            });
            s.notes.push_back(fmt::format(
                "arm while aiming: {} on the upper body; the left hand {:.0f} ahead of the pawn", armSequence,
                handAhead));
            if (armSequence != "BlinkAim") p.Problem(
                "aiming didn't raise the arm (the upper body plays '" + armSequence + "', not BlinkAim)");
            else if (handAhead < 15.f) p.Problem(fmt::format("the aiming hand stayed out of view ({:.0f} ahead)",
                                                             handAhead));
            const bool keyed = WaitFor(2.0, [&]
            {
                return std::atoi(eval("blink_count()").value.c_str()) == blinksBefore + 1 && shared("state") == "idle";
            });
            s.notes.push_back(fmt::format("key: aimed at {}; marker lines {}; blink {} ({}); blinks {} then {}", aimed,
                                          drawn, keyed ? "done" : "not done",
                                          shared("ended"), blinksBefore, eval("blink_count()").value));
            if (drawn == 0) p.Problem("holding the blink key drew no marker");
            if (!keyed) p.Problem("letting go of the blink key didn't blink (" + shared("state") + ")");

            // Straight up to a point 400 above: there exactly, fast
            WaitFor(2.0, [&] { return eval("blink_status()").value == "ready"; });
            WaitPlayerReady(10.0);
            WaitGrounded();
            Classes::FVector from{};
            OnGameThread([&] { if (auto *pawn = game::Pawn()) from = pawn->Location; });
            const auto started = eval(fmt::format("blink_to({{x = {:.1f}, y = {:.1f}, z = {:.1f}}})", from.X, from.Y,
                                                  from.Z + 400.f));
            const double t0 = GameSeconds();
            Classes::FVector at{};
            const bool arrived = started.value == "true" && WaitFor(2.0, [&]
            {
                if (shared("state") != "idle") return false;
                OnGameThread([&] { if (auto *pawn = game::Pawn()) at = pawn->Location; });
                return true;
            });
            const double seconds = GameSeconds() - t0;
            const std::string again = eval("blink_to()").value;
            s.notes.push_back(fmt::format("up: {} ({}) in {:.2f} s, rose {:.0f}; again at once: {}",
                                          started.value + started.error, shared("ended"), seconds,
                                          at.Z - from.Z, again));
            if (!arrived || shared("ended") != "arrived") p.Problem(
                "a blink 400 up didn't arrive (" + shared("ended") + ")");
            else if (std::abs(at.Z - from.Z - 400.f) > 30.f) p.Problem(
                fmt::format("a blink 400 up ended {:.0f} up", at.Z - from.Z));
            if (seconds > 0.4) p.Problem(fmt::format("a blink 400 up took {:.2f} s", seconds));
            if (again != "false") p.Problem("a second blink at once wasn't refused by the cooldown: " + again);

            // The view's kick: wider during a blink, back to the camera's own after (the FOV lock let go)
            const auto fov = []
            {
                float f = 0.f;
                bool locked = false;
                OnGameThread([&]
                {
                    auto *c = game::Controller();
                    if (c && c->PlayerCamera) f = c->PlayerCamera->GetFOVAngle(), locked = c->PlayerCamera->bLockedFOV;
                });
                return std::pair{f, locked};
            };
            WaitFor(2.0, [&] { return eval("blink_status()").value == "ready"; });
            WaitPlayerReady(10.0);
            WaitGrounded();
            const float baseFov = fov().first;
            float widest = baseFov;
            OnGameThread([&] { if (auto *pawn = game::Pawn()) from = pawn->Location; });
            eval(fmt::format("blink_to({{x = {:.1f}, y = {:.1f}, z = {:.1f}}})", from.X, from.Y, from.Z + 150.f));
            const double k0 = GameSeconds();
            while (!g_aborted && GameSeconds() - k0 < 0.3)
            {
                widest = std::max(widest, fov().first);
                WaitTicks(1);
            }
            WaitFor(2.0, [&] { return !fov().second; });
            const auto [afterFov, stillLocked] = fov();
            s.notes.push_back(fmt::format("view: {:.1f} degrees, {:.1f} at the widest, {:.1f} after (locked {})",
                                          baseFov, widest, afterFov, stillLocked));
            if (widest < baseFov + 5.f) p.Problem("the view didn't widen during the blink");
            if (stillLocked || std::abs(afterFov - baseFov) > 0.5f) p.
                    Problem("the view didn't go back after the blink");

            // The lens pass: compiled, and on (travel) during a blink
            const std::string fxError = eval("blink_fx_error()").value;
            if (!fxError.empty()) p.Problem("the blink's lens shader: " + fxError);

            // Looking straight up: the squashed sphere's 5 m at most
            {
                int pitchWas = 0;
                OnGameThread([&]
                {
                    if (auto *pc = game::Controller()) pitchWas = pc->Rotation.Pitch, pc->Rotation.Pitch = 16000;
                });
                WaitTicks(3);
                const std::string where = eval("string.format('%f', mirage.camera().location.z)").value;
                const std::string upward = eval("blink_target()").value;
                OnGameThread([&] { if (auto *pc = game::Controller()) pc->Rotation.Pitch = pitchWas; });
                char kind[32] = {};
                float sx = 0.f, sy = 0.f, sz = 0.f;
                sscanf_s(upward.c_str(), "%31s %f %f %f", kind, static_cast<unsigned>(sizeof kind), &sx, &sy, &sz);
                const float rise = sz - static_cast<float>(std::atof(where.c_str()));
                s.notes.push_back(fmt::format("looking up: {} ({:.0f} above the eye)", upward, rise));
                if (rise > 510.f) p.Problem(fmt::format("looking up, the blink rises {:.0f}, more than 5 m", rise));
            }

            // Momentum: the velocity from before the blink is hers again after it
            WaitFor(2.0, [&] { return eval("blink_status()").value == "ready"; });
            WaitPlayerReady(10.0);
            WaitGrounded();
            std::string lens;
            Classes::FVector before{}, kept{};
            OnGameThread([&]
            {
                if (auto *pawn = game::Pawn())
                {
                    from = pawn->Location;
                    pawn->Velocity = {350.f, 0.f, 0.f};
                    before = pawn->Velocity;
                }
            });
            eval(fmt::format("blink_to({{x = {:.1f}, y = {:.1f}, z = {:.1f}}})", from.X, from.Y, from.Z + 300.f));
            WaitTicks(1);
            lens = shared("lens");
            WaitFor(2.0, [&] { return shared("state") == "idle"; });
            OnGameThread([&] { if (auto *pawn = game::Pawn()) kept = pawn->Velocity; });
            s.notes.push_back(fmt::format(
                "momentum: {:.0f} {:.0f} {:.0f} before, {:.0f} {:.0f} {:.0f} on arriving; the lens in travel: {}",
                before.X,
                before.Y, before.Z, kept.X, kept.Y, kept.Z, lens));
            if (std::abs(kept.X - before.X) > 60.f) p.Problem("the blink didn't give back the velocity from before it");
            if (lens.empty() || lens == "off") p.Problem("the lens pass wasn't on during the blink");

            OnRenderThread([m] { m->SetEnabled(false); });
            WaitPlayerReady(10.0);
            End(s);
        }

        // Step 27's Level Editor (features/misc/level_editor/level_editor.h), the level editor's first feature, through the functions its
        // window calls, on profile-lua's layer for the current level (it has none): an actor added at the view and saved
        // spawns; moved, its actor follows at once and the move is in the file once saved; deleted and saved, it is gone. The
        // layer file is removed after.
        void TestLevelEditor()
        {
            Step &s = Begin("Mirage level editor");
            Probe p(s);
#if !MIRAGE_FEATURE_LEVEL_EDITOR
            p.Problem("built without the Level Editor feature");
#else
            namespace fs = std::filesystem;
            WaitPlayerReady(10.0);
            std::string error, map;
            bool opened = false;
            int added = -1;
            OnGameThread([&]
            {
                map = mirage::layers::CurrentMap();
                opened = level_editor::Open("profile-lua", &error);
                added = opened ? level_editor::Add("Engine.DynamicSMActor_Spawnable") : -1;
            });
            fs::path file;
            for (const auto &m: mirage::mods::List())
                if (m.id == "profile-lua") file = m.dir / "levels" / (map + ".toml");
            if (!opened || added != 0 || map.empty() || file.empty())
            {
                p.Problem(fmt::format("couldn't open profile-lua's layer (map '{}', added at {}): {}", map, added,
                                      error));
                End(s);
                return;
            }
            const auto live = []
            {
                bool there = false;
                OnGameThread([&] { there = level_editor::Live(0) != nullptr; });
                return there;
            };
            bool saved = false;
            OnGameThread([&] { saved = level_editor::Save(&error); });
            const bool spawned = saved && WaitFor(3.0, live);
            s.notes.push_back(fmt::format("added {} at the view: {}", level_editor::Actors()[0].name,
                                          spawned ? "spawned" : "not spawned " + error));
            if (!spawned) p.Problem("the added actor didn't spawn after saving: " + error);

            // Picked where it shows on screen (the game's camera, a 1280x720 view: the game may run minimized, and the
            // projection is the same for any size), then dragged 100 units along X by the gizmo's function: the actor follows
            MirageCamera followed{};
            followed.size = sizeof followed;
            mirage::mods::world::CameraGet(&followed); // Starts the camera being followed (valid from the next tick)
            WaitTicks(2);
            const ImVec2 screen{1280.f, 720.f};
            float sx = 0.f, sy = 0.f;
            const bool onScreen = level_editor::Project(game::GetCamera(), level_editor::Actors()[0].location, screen.x,
                                                        screen.y, sx, sy);
            int picked = -1;
            float x0 = 0.f, x1 = 0.f;
            OnGameThread([&]
            {
                picked = level_editor::Pick(sx, sy, screen.x, screen.y);
                if (auto *a = level_editor::Live(0)) x0 = a->Location.X;
                level_editor::Drag(0, level_editor::Actors()[0].location[0] + 100.f);
                if (auto *a = level_editor::Live(0)) x1 = a->Location.X;
            });
            s.notes.push_back(fmt::format(
                "picked at ({:.0f}, {:.0f}) of {:.0f}x{:.0f}: entry {}; dragged 100 along X: moved {:.1f}", sx, sy,
                screen.x, screen.y, picked, x1 - x0));
            if (!onScreen || picked != 0) p.Problem("clicking where the actor shows didn't pick it");
            if (std::abs(x1 - x0 - 100.f) > 1.f) p.Problem("the gizmo's drag didn't move the actor 100 units");

            // Moved: the spawned actor follows at once; saved, the file has the new place
            mirage::layers::EditActor moved = level_editor::Actors()[0];
            moved.location[0] += 200.f;
            Classes::FVector before{}, after{};
            OnGameThread([&]
            {
                if (auto *a = level_editor::Live(0)) before = a->Location;
                level_editor::Set(0, moved);
                if (auto *a = level_editor::Live(0)) after = a->Location;
            });
            s.notes.push_back(fmt::format("moved 200 units: the actor moved {:.1f}, unsaved: {}", after.X - before.X,
                                          level_editor::Dirty()));
            if (std::abs(after.X - before.X - 200.f) > 1.f) p.Problem(
                fmt::format("the actor didn't follow the move ({:.1f} units)", after.X - before.X));
            std::vector<mirage::layers::EditActor> back;
            OnGameThread([&]
            {
                saved = level_editor::Save(&error);
                mirage::layers::Read("profile-lua", back);
            });
            if (!saved || back.size() != 1 || std::abs(back[0].location[0] - moved.location[0]) > 0.5f)
                p.Problem(fmt::format("the move wasn't saved ({} entries in the file) {}", back.size(), error));

            // The scene graph (level_editor/scene.h): a second entry put under the first; both ids and the parent survive
            // a save, the file it replaced is kept as .bak, and deleting the parent lifts the child to the top level
            std::string parentId, childParent, lifted = "(not checked)";
            int reparented = 0;
            OnGameThread([&]
            {
                if (level_editor::Add("Engine.DynamicSMActor_Spawnable") == 1) reparented = level_editor::SetParent({1}, 0);
                if (const auto all = level_editor::Actors(); all.size() == 2) parentId = all[0].id, childParent = all[1].parent;
                saved = level_editor::Save(&error);
                mirage::layers::Read("profile-lua", back);
            });
            fs::path backup = file;
            backup += ".bak";
            const bool persisted = back.size() == 2 && back[0].id == parentId && back[1].parent == parentId;
            s.notes.push_back(fmt::format("child put under parent: {} moved, id {}, saved and read back: {}, backup kept: {}",
                                          reparented, parentId, persisted, fs::is_regular_file(backup)));
            if (reparented != 1 || !level_editor::scene::IsId(parentId) || childParent != parentId)
                p.Problem("putting an entry under another didn't set its parent to the other's id");
            if (!saved || !persisted) p.Problem("the ids and the parent weren't saved in the layer " + error);
            if (!fs::is_regular_file(backup)) p.Problem("saving over the layer didn't keep the old file as .bak");
            OnGameThread([&]
            {
                level_editor::Remove(0);
                if (const auto all = level_editor::Actors(); all.size() == 1) lifted = all[0].parent;
            });
            if (!lifted.empty()) p.Problem("deleting the parent didn't lift its child to the top level (parent '" + lifted + "')");

            // The editor camera (level_editor/camera.h): the game's view moves to where it is put (500 up, turned a quarter
            // to the left) and goes back to Faith's when it stops
            {
                const rmath::Camera start = game::GetCamera();
                level_editor::camera::View put;
                const bool started = level_editor::camera::Start(&error);
                if (started) {
                    put = level_editor::camera::Get();
                    put.location[2] += 500.f;
                    put.yaw = (put.yaw + 16384) & 0xFFFF;
                    level_editor::camera::Set(put);
                }
                WaitTicks(3);
                const rmath::Camera flown = game::GetCamera();
                level_editor::camera::Stop();
                WaitTicks(3);
                const rmath::Camera back = game::GetCamera();
                const float rise = flown.pos.z - start.pos.z;
                const float home = std::hypot(back.pos.x - start.pos.x, back.pos.y - start.pos.y, back.pos.z - start.pos.z);
                s.notes.push_back(fmt::format("editor camera: put 500 up, the view rose {:.1f} (yaw {} of {}); stopped, {:.1f} from Faith's view",
                                              rise, flown.yaw & 0xFFFF, put.yaw, home));
                if (!started) p.Problem("the editor camera didn't start: " + error);
                else if (std::abs(rise - 500.f) > 1.f || (flown.yaw & 0xFFFF) != put.yaw)
                    p.Problem("the game's view didn't follow the editor camera");
                if (home > 50.f) p.Problem("stopping the editor camera didn't give the view back to Faith");
            }

            // Deleted: gone once saved
            OnGameThread([&]
            {
                level_editor::Remove(0);
                saved = level_editor::Save(&error);
            });
            const bool gone = saved && WaitFor(3.0, [&]
            {
                bool there = true;
                OnGameThread([&] { there = mirage::layers::Find("profile-lua", moved.name) != nullptr; });
                return !there;
            });
            s.notes.push_back(fmt::format("deleted: {}", gone ? "gone" : "still there"));
            if (!gone) p.Problem("the deleted actor is still in the level: " + error);
            std::error_code ec;
            fs::remove(file, ec);
            fs::remove(backup, ec);
            fs::remove(file.parent_path(), ec); // Only if empty
#endif
            End(s);
        }

        // Step 28's spawning, with the first-party mods/mirage-ai (classes/MirageBot.uc): a MirageBot written into another
        // mod's layer (profile-lua's, as "mirage-ai:classes/MirageBot.uc") in front of the player sets up a patrol cop the way
        // the game's Kismet spawner does: a TdBotPawn_PatrolCop possessed by a TdAI_PatrolCop, shown, with the template's health
        // and a weapon, and it takes the player as its enemy. A checkpoint restart replaces it (one bot, a new
        // one); the layer removed takes it away. The layer file is removed after, so no other step meets the cop.
        void TestAI()
        {
            Step &s = Begin("Mirage AI");
            Probe p(s);
            namespace fs = std::filesystem;
            WaitPlayerReady(10.0);
            Classes::FVector at{};
            int yaw = 0;
            std::string map;
            OnGameThread([&]
            {
                map = mirage::layers::CurrentMap();
                if (auto *pawn = game::Pawn())
                {
                    at = pawn->Location;
                    yaw = pawn->Rotation.Yaw;
                }
            });
            const float rad = static_cast<float>(yaw & 0xFFFF) * 6.2831853f / 65536.f;
            mirage::layers::EditActor cop;
            cop.name = "Cop";
            cop.cls = "mirage-ai:classes/MirageBot.uc";
            cop.location[0] = at.X + std::cos(rad) * 600.f;
            cop.location[1] = at.Y + std::sin(rad) * 600.f;
            cop.location[2] = at.Z + 40.f;
            cop.rotation[1] = (yaw + 32768) & 0xFFFF; // Facing the player
            std::string error;
            bool written = false;
            OnGameThread([&] { written = mirage::layers::Write("profile-lua", {cop}, &error); });
            if (!written)
            {
                p.Problem("couldn't write profile-lua's layer: " + error);
                End(s);
                return;
            }
            // The bots near where the layer placed it, set up (shown, possessed, not initializing)
            struct Bot
            {
                Classes::ATdBotPawn *pawn;
                std::string pawnClass, controllerClass;
                int health;
                bool weapon;
            };
            const auto botsNear = [&](float x, float y)
            {
                std::vector<Bot> out;
                OnGameThread([&]
                {
                    for (auto *a: game::ActorsOf(Classes::ATdBotPawn::StaticClass()))
                    {
                        auto *b = static_cast<Classes::ATdBotPawn *>(a);
                        const float dx = b->Location.X - x, dy = b->Location.Y - y;
                        if (b->bDeleteMe || dx * dx + dy * dy > 500.f * 500.f) continue;
                        if (b->bHidden || b->bInitializing || !b->myController) continue;
                        out.push_back({
                            b, b->Class->GetName(), b->myController->Class->GetName(), b->Health, b->Weapon != nullptr
                        });
                    }
                });
                return out;
            };
            const auto bots = [&] { return botsNear(cop.location[0], cop.location[1]); };
            std::vector<Bot> found;
            WaitFor(10.0, [&]
            {
                found = bots();
                return !found.empty();
            });
            if (found.size() != 1)
            {
                // Script logs go nowhere readable: what the MirageBot holds says how far it got
                std::string why;
                OnGameThread([&]
                {
                    auto *spawner = mirage::layers::Find("profile-lua", "Cop");
                    if (!spawner)
                    {
                        why = "no MirageBot in the level";
                        return;
                    }
                    namespace r = mirage::reflect;
                    const std::string problem = r::GetText(r::Resolve(spawner->Class, spawner, "Problem"));
                    auto *bot = static_cast<Classes::ATdBotPawn *>(
                        r::GetObj(r::Resolve(spawner->Class, spawner, "Bot")));
                    auto *controller = r::GetObj(r::Resolve(spawner->Class, spawner, "BotController"));
                    why = fmt::format("MirageBot: problem '{}', bot {}, controller {}", problem,
                                      bot ? r::ClassNameOf(bot) : "none",
                                      controller ? r::ClassNameOf(controller) : "none");
                    if (bot)
                        why += fmt::format(", hidden {}, initializing {}, possessed {}, health {}, weapon {}",
                                           !!bot->bHidden, !!bot->bInitializing,
                                           bot->myController != nullptr, bot->Health, bot->Weapon != nullptr);
                });
                s.notes.push_back(why);
                p.Problem(fmt::format("{} bot(s) set up where the layer placed one", found.size()));
            } else
            {
                const Bot &b = found[0];
                s.notes.push_back(fmt::format("spawned: {} with {}, health {}, {}", b.pawnClass, b.controllerClass,
                                              b.health,
                                              b.weapon ? "armed" : "no weapon"));
                if (b.pawnClass != "TdBotPawn_PatrolCop" || b.controllerClass != "TdAI_PatrolCop") p.Problem(
                    "not the template's pawn and controller");
                if (b.health <= 0) p.Problem("the bot has no health");
                if (!b.weapon) p.Problem("the bot has no weapon (the template's Colt 1911)");

                // It fights: the player, 600 units in front of it, becomes its enemy and is seen (and is shot at, noted)
                int healthBefore = 0, healthAfter = 0;
                OnGameThread([&] { if (auto *pawn = game::Pawn()) healthBefore = pawn->Health; });
                const bool engaged = WaitFor(8.0, [&]
                {
                    bool on = false;
                    OnGameThread([&]
                    {
                        auto *c = b.pawn->bDeleteMe ? nullptr : b.pawn->myController;
                        on = c && c->myEnemy && c->myEnemy == game::Pawn() && c->EnemyVisible;
                    });
                    return on;
                });
                WaitTicks(60);
                OnGameThread([&] { if (auto *pawn = game::Pawn()) healthAfter = pawn->Health; });
                s.notes.push_back(fmt::format("engaged the player: {}; the player's health {} -> {}",
                                              engaged ? "yes" : "no", healthBefore, healthAfter));
                if (!engaged) p.Problem("the bot didn't take the player as its enemy (seen) within 8 s");

                // A mod behaviour at the AI's own update rate: a Lua hook on TdAIController.Tick (profile-lua's) slides its bot
                // 2 units along X each update, something the game never does. Then it fails on purpose: the hook is removed and
                // the bot is the game's again (no more sliding, still fighting).
                const auto botX = [&]
                {
                    float x = 0.f;
                    OnGameThread([&] { x = b.pawn->bDeleteMe ? 0.f : b.pawn->Location.X; });
                    return x;
                };
                const auto eval = [](const std::string &code)
                {
                    mirage::mods::EvalResult r;
                    OnGameThread([&] { r = mirage::mods::Eval("profile-lua", code); });
                    return r;
                };
                const auto hooked = eval(
                    "ai_updates, ai_fail = 0, false\n"
                    "ai_hook = mirage.hook('TdGame.TdAIController.Tick', function(call)\n"
                    "  if ai_fail then error('the behaviour failed on purpose') end\n"
                    "  local p = call.object.Pawn\n"
                    "  if p then ai_updates = ai_updates + 1; local l = p.Location; p.Location = {X = l.X + 2, Y = l.Y, Z = l.Z} end\n"
                    "end, { when = 'after' })\n"
                    "return ai_hook ~= nil");
                const float x0 = botX();
                WaitTicks(60);
                const float slid = botX() - x0;
                const int updates = static_cast<int>(util::ParseFloatOr(eval("return ai_updates").value, 0.f));
                eval("ai_fail = true");
                WaitTicks(5);
                const int updatesAtFail = static_cast<int>(util::ParseFloatOr(eval("return ai_updates").value, 0.f));
                const float x1 = botX();
                WaitTicks(60);
                const float slidAfter = botX() - x1;
                const int updatesAfter = static_cast<int>(util::ParseFloatOr(eval("return ai_updates").value, 0.f)) -
                                         updatesAtFail;
                bool fightsOn = false;
                OnGameThread([&]
                {
                    fightsOn = !b.pawn->bDeleteMe && b.pawn->myController && b.pawn->myController->myEnemy ==
                               game::Pawn();
                });
                s.notes.push_back(fmt::format(
                    "behaviour hook {}: {} AI updates in 60 ticks, the bot slid {:.0f} units; failed: {} updates and "
                    "{:.0f} units after, still fighting: {}", hooked.value + hooked.error, updates, slid, updatesAfter,
                    slidAfter, fightsOn ? "yes" : "no"));
                if (updates < 30 || slid < 50.f) p.Problem(
                    "the behaviour hook didn't run at the AI's update rate or didn't move its bot");
                if (updatesAfter != 0 || std::abs(slidAfter) > 10.f) p.Problem("the failed behaviour wasn't removed");
                if (!fightsOn) p.Problem(
                    "after its behaviour failed the bot isn't fighting the player (the game's behaviour)");

                // A checkpoint restart: the layer spawns again, and the old bot goes with its MirageBot
                const game::ObjectId first = game::IdOf(b.pawn);
                if (!RestartAndWait()) p.Problem("the restart didn't come");
                std::vector<Bot> after;
                WaitFor(10.0, [&]
                {
                    after = bots();
                    return !after.empty();
                });
                const bool fresh = after.size() == 1 && !(game::IdOf(after[0].pawn) == first);
                s.notes.push_back(fmt::format("after a checkpoint restart: {} bot(s), {}", after.size(),
                                              fresh ? "a new one" : "not a new one"));
                if (!fresh) p.Problem(fmt::format("a checkpoint restart left {} bot(s) (one new one expected)",
                                                  after.size()));
            }

            // The layer emptied: the bot goes
            OnGameThread([&] { mirage::layers::Write("profile-lua", {}, &error); });
            const bool gone = WaitFor(5.0, [&]
            {
                int n = 0;
                OnGameThread([&]
                {
                    for (auto *a: game::ActorsOf(Classes::ATdBotPawn::StaticClass()))
                        n += !a->bDeleteMe && std::abs(a->Location.X - cop.location[0]) < 500.f && std::abs(
                            a->Location.Y - cop.location[1]) < 500.f;
                });
                return n == 0;
            });
            s.notes.push_back(fmt::format("layer emptied: {}", gone ? "the bot is gone" : "the bot is still there"));
            if (!gone) p.Problem("the bot outlived its layer entry");

            // Through the API (mirage.spawn, from profile-lua's Lua): an assault soldier where the cop was, its kind chosen by
            // the MirageBot's AIClass set before its first tick; the mod's changes reverted take it away
            const float *spot = cop.location;
            mirage::mods::EvalResult spawned;
            OnGameThread([&]
            {
                spawned = mirage::mods::Eval("profile-lua", fmt::format(
                                                 "local b = mirage.spawn('mirage-ai:classes/MirageBot.uc', {{x = {:.1f}, y = {:.1f}, z = {:.1f}}}) "
                                                 "if b then b.AIClass = 'AITemplate_Assault' end ai_bot = b return b ~= nil",
                                                 spot[0], spot[1], spot[2]));
            });
            std::vector<Bot> assault;
            WaitFor(15.0, [&]
            {
                assault = botsNear(spot[0], spot[1]);
                return !assault.empty();
            });
            std::string apiProblem;
            if (assault.empty()) OnGameThread([&]
            {
                apiProblem = mirage::mods::Eval("profile-lua", "return ai_bot and ai_bot.Problem").value;
            });
            s.notes.push_back(fmt::format("mirage.spawn: {}{}", spawned.value + spawned.error,
                                          assault.empty()
                                              ? ", no bot (MirageBot: '" + apiProblem + "')"
                                              : ", " + assault[0].pawnClass + " with " + assault[0].controllerClass));
            if (assault.size() != 1 || assault[0].controllerClass != "TdAI_Assault")
                p.Problem("mirage.spawn of a MirageBot with AIClass AITemplate_Assault didn't set up one assault bot");
            OnGameThread([&] { mirage::mods::Eval("profile-lua", "mirage.revert()"); });
            const bool reverted = WaitFor(5.0, [&] { return botsNear(spot[0], spot[1]).empty(); });
            if (!reverted) p.Problem("the API's bot outlived the mod's revert");
            for (const auto &m: mirage::mods::List())
                if (m.id == "profile-lua")
                {
                    std::error_code ec;
                    fs::remove(m.dir / "levels" / (map + ".toml"), ec);
                    fs::remove(m.dir / "levels", ec);
                }
            WaitPlayerReady(10.0);
            End(s);
        }

        // States in a mod's class (tests/mods/layer-test/classes/StateProbe.uc, placed through profile-lua's layer): its auto
        // state is entered when it spawns (BeginState), and the state's code runs, on across a latent Sleep.
        void TestClassStates()
        {
            Step &s = Begin("Mirage class states");
            Probe p(s);
            WaitPlayerReady(10.0);
            mirage::layers::EditActor probe;
            probe.name = "StateProbe";
            probe.cls = "layer-test:classes/StateProbe.uc";
            std::string map, error;
            OnGameThread([&]
            {
                map = mirage::layers::CurrentMap();
                if (auto *pawn = game::Pawn())
                {
                    probe.location[0] = pawn->Location.X;
                    probe.location[1] = pawn->Location.Y;
                    probe.location[2] = pawn->Location.Z + 400.f;
                }
                mirage::layers::Write("profile-lua", {probe}, &error);
            });
            namespace r = mirage::reflect;
            std::string atStart, now;
            int began = 0, ran = 0, ticks = 0;
            const auto read = [&]
            {
                OnGameThread([&]
                {
                    auto *a = mirage::layers::Find("profile-lua", probe.name);
                    if (!a) return;
                    atStart = r::GetText(r::Resolve(a->Class, a, "AtStart"));
                    now = r::GetText(r::Resolve(a->Class, a, "Now"));
                    began = r::GetInt(r::Resolve(a->Class, a, "Began"));
                    ran = r::GetInt(r::Resolve(a->Class, a, "Ran"));
                    ticks = r::GetInt(r::Resolve(a->Class, a, "Ticks"));
                });
            };
            WaitFor(15.0, [&]
            {
                read();
                return ticks > 5;
            }); // The class compiles first (seconds)
            WaitTicks(5);
            read();
            s.notes.push_back(fmt::format(
                "state at PostBeginPlay '{}', now '{}'; BeginState {} time(s), state code {} of 2 lines, {} ticks",
                atStart, now, began, ran, ticks));
            if (ticks == 0) p.Problem("the probe didn't spawn or tick: " + error);
            else
            {
                if (now != "Probing") p.Problem("the auto state isn't the actor's state ('" + now + "')");
                if (began != 1) p.Problem(fmt::format("BeginState ran {} time(s)", began));
                if (ran != 2) p.Problem(fmt::format("the state code ran {} of 2 lines", ran));
            }
            OnGameThread([&] { mirage::layers::Write("profile-lua", {}, &error); });
            for (const auto &m: mirage::mods::List())
                if (m.id == "profile-lua")
                {
                    std::error_code ec;
                    std::filesystem::remove(m.dir / "levels" / (map + ".toml"), ec);
                    std::filesystem::remove(m.dir / "levels", ec);
                }
            End(s);
        }

        // Step 31's models, with tests/mods/model-test: Blender's Suzanne (glTF, converted by `mirage model --convert`) placed by
        // a level layer as a DynamicSMActor_Spawnable at twice her size. The runtime builds her package on a worker and the
        // engine loads it; the actor shows the mesh named after the file. Then the player is dropped onto her head: standing
        // on her (the pawn's Base is her actor, above the floor she rests over) proves the engine collides with the mesh's own
        // triangles (its kDOP tree): without it the player falls through to the floor.
        void TestModels()
        {
            Step &s = Begin("Mirage models");
            Probe p(s);
            WaitPlayerReady(10.0);
            mirage::layers::EditActor monkey;
            monkey.name = "Suzanne";
            monkey.cls = "Engine.DynamicSMActor_Spawnable";
            monkey.scale = 2.f;
            monkey.mesh = "model-test:models/suzanne.glb";
            // A model with its own textures (crate.obj, whose crate.mtl gives it crate.png, blue inside a white border, a
            // normal map, crate_n.png, and a grey specular map, crate_s.png), a cube 200 units on a side at the player's left, its middle at eye height
            mirage::layers::EditActor crate;
            crate.name = "Crate";
            crate.cls = "Engine.DynamicSMActor_Spawnable";
            crate.scale = 2.f;
            crate.mesh = "model-test:models/crate.obj";
            std::string map, error;
            Classes::FVector home{};
            int yaw = 0;
            OnGameThread([&]
            {
                map = mirage::layers::CurrentMap();
                if (auto *pawn = game::Pawn())
                {
                    home = pawn->Location;
                    yaw = pawn->Rotation.Yaw & 0xFFFF;
                    const float rad = static_cast<float>(yaw) * 6.2831853f / 65536.f;
                    monkey.location[0] = pawn->Location.X + std::cos(rad) * 400.f;
                    monkey.location[1] = pawn->Location.Y + std::sin(rad) * 400.f;
                    monkey.location[2] = pawn->Location.Z;
                    crate.location[0] = pawn->Location.X + std::sin(rad) * 300.f; // A quarter turn left
                    crate.location[1] = pawn->Location.Y - std::cos(rad) * 300.f;
                    crate.location[2] = pawn->Location.Z + pawn->BaseEyeHeight;
                }
                mirage::layers::Write("profile-lua", {monkey, crate}, &error);
            });
            Classes::AActor *actor = nullptr;
            std::string meshName;
            float top = 0.f;
            const double t0 = GameSeconds();
            // The first build reads the game's Engine package with UnrealLib (seconds)
            WaitFor(60.0, [&]
            {
                OnGameThread([&]
                {
                    auto *a = mirage::layers::Find("profile-lua", monkey.name);
                    if (!a || !a->IsA(Classes::ADynamicSMActor::StaticClass())) return;
                    auto *sm = static_cast<Classes::ADynamicSMActor *>(a);
                    if (!sm->StaticMeshComponent || !sm->StaticMeshComponent->StaticMesh) return;
                    actor = a;
                    meshName = sm->StaticMeshComponent->StaticMesh->GetName();
                });
                return actor != nullptr;
            });
            WaitTicks(3); // The component's bounds follow its mesh and scale on its next update
            OnGameThread([&]
            {
                if (actor)
                {
                    auto *c = static_cast<Classes::ADynamicSMActor *>(actor)->StaticMeshComponent;
                    top = c->Bounds.Origin.Z + c->Bounds.BoxExtent.Z;
                }
            });
            s.notes.push_back(fmt::format(
                "the layer's Suzanne: {} after {:.1f} s, mesh '{}', top at {:.0f} ({:.0f} above the player's middle)",
                actor ? "in play" : "not in play", GameSeconds() - t0, meshName, top, top - home.Z));

            // The crate's section shows its own texture: its material is the MaterialInstanceConstant its package holds, of the
            // game's lit character material, with the crate's texture as its diffuse; turned to face it, the view is the
            // crate's blue, not the default material's grey
            Classes::AActor *crateActor = nullptr;
            std::string crateMaterial, crateParent, crateTexture, crateNormal, crateSpecular;
            WaitFor(30.0, [&]
            {
                OnGameThread([&]
                {
                    auto *a = mirage::layers::Find("profile-lua", crate.name);
                    if (!a || !a->IsA(Classes::ADynamicSMActor::StaticClass())) return;
                    auto *c = static_cast<Classes::ADynamicSMActor *>(a)->StaticMeshComponent;
                    if (!c || !c->StaticMesh) return;
                    crateActor = a;
                    mirage::call::Params get(c, "GetMaterial");
                    get.Set("ElementIndex", std::int32_t{0});
                    if (!get.Valid() || !mirage::call::Call(c, get)) return;
                    Classes::UObject *m = nullptr; // GetRaw: windows.h renames GetObject here
                    get.GetRaw("ReturnValue", &m, sizeof m);
                    if (!m) return;
                    crateMaterial = m->GetName();
                    if (!m->IsA(Classes::UMaterialInstanceConstant::StaticClass())) return;
                    auto *mic = static_cast<Classes::UMaterialInstanceConstant *>(m);
                    if (mic->Parent) crateParent = mic->Parent->GetFullName();
                    for (std::size_t i = 0; i < mic->TextureParameterValues.Num(); ++i)
                    {
                        const auto &v = mic->TextureParameterValues[i];
                        if (!v.ParameterValue) continue;
                        if (v.ParameterName.GetName() == mirage::models::kTexturedParameter)
                            crateTexture = v.ParameterValue->GetName();
                        if (v.ParameterName.GetName() == mirage::models::kNormalParameter)
                            crateNormal = v.ParameterValue->GetName();
                        if (v.ParameterName.GetName() == mirage::models::kSpecularParameter)
                            crateSpecular = v.ParameterValue->GetName();
                    }
                });
                return crateActor != nullptr;
            });
            std::uint32_t centre = 0;
            if (crateActor)
            {
                int yawWas = 0, pitchWas = 0;
                OnGameThread([&]
                {
                    if (auto *pc = game::Controller())
                    {
                        yawWas = pc->Rotation.Yaw;
                        pitchWas = pc->Rotation.Pitch;
                        pc->Rotation.Yaw = (yaw - 16384) & 0xFFFF;
                        pc->Rotation.Pitch = 0;
                    }
                });
                // The camera turns over a few frames: wait until the view it renders faces the crate, then a frame more
                const int want = (yaw - 16384) & 0xFFFF;
                WaitFor(3.0, [&]
                {
                    bool facing = false;
                    OnGameThread([&]
                    {
                        auto *pc = game::Controller();
                        if (!pc || !pc->PlayerCamera) return;
                        const auto &r = pc->PlayerCamera->CameraCache.POV.Rotation;
                        const int off = std::abs(((r.Yaw - want) & 0xFFFF) > 32768
                                                     ? ((r.Yaw - want) & 0xFFFF) - 65536
                                                     : (r.Yaw - want) & 0xFFFF);
                        const int pitch = std::abs((r.Pitch & 0xFFFF) > 32768
                                                       ? (r.Pitch & 0xFFFF) - 65536
                                                       : r.Pitch & 0xFFFF);
                        facing = off < 600 && pitch < 1500;
                    });
                    return facing;
                });
                WaitTicks(3);
                postfx::Probe(0.5f, 0.6f); // Below the middle: the game's reticle dot is in it
                WaitFor(3.0, [&] { return postfx::ProbeResult(&centre); });
                OnGameThread([&]
                {
                    if (auto *pc = game::Controller())
                    {
                        pc->Rotation.Yaw = yawWas;
                        pc->Rotation.Pitch = pitchWas;
                    }
                });
            }
            const int cr = (centre >> 16) & 0xFF, cg = (centre >> 8) & 0xFF, cb = centre & 0xFF;
            s.notes.push_back(fmt::format(
                "the crate: {}, material '{}' of '{}', diffuse '{}', normal map '{}', specular map '{}'; the view facing it (below its middle) {} {} {}",
                crateActor ? "in play" : "not in play", crateMaterial, crateParent, crateTexture, crateNormal,
                crateSpecular, cr, cg, cb));
            if (!crateActor) p.Problem(
                "the textured model didn't come into play: " + (
                    error.empty() ? std::string("the log says why") : error));
            else
            {
                if (crateMaterial != "crate_Material_0") p.Problem(
                    "the crate's material is '" + crateMaterial + "', not its own crate_Material_0");
                if (crateParent.find(mirage::models::kTexturedParent) == std::string::npos)
                    p.Problem(
                        "the crate's material instance's parent is '" + crateParent + "', not " +
                        mirage::models::kTexturedParent);
                if (crateTexture != "crate_Texture_0") p.Problem(
                    "the crate's material shows '" + crateTexture + "', not its texture crate_Texture_0");
                if (crateNormal != "crate_Normal_0") p.Problem(
                    "the crate's normal map is '" + crateNormal + "', not its own crate_Normal_0");
                if (crateSpecular != "crate_Specular_0") p.Problem(
                    "the crate's specular map is '" + crateSpecular + "', not its own crate_Specular_0");
                if (!(cb > cr + 40 && cb > cg + 20)) p.Problem(
                    fmt::format("the crate in view isn't blue ({} {} {})", cr, cg, cb));
            }
            if (!actor) p.Problem(
                "the layer's model didn't come into play: " + (error.empty()
                                                                   ? std::string("the log says why")
                                                                   : error));
            else
            {
                if (meshName != "suzanne") p.Problem("the actor's mesh is '" + meshName + "', not suzanne");
                // Converted at 50 units a meter, her top is 49 units above her middle; at scale 2, 98
                if (std::fabs(top - home.Z - 98.f) > 6.f)
                    p.Problem(fmt::format("her top is {:.0f} above her middle, not 98 (Suzanne at twice her size)",
                                          top - home.Z));
                Classes::FVector at{};
                OnGameThread([&]
                {
                    if (auto *pawn = game::Pawn())
                    {
                        at = {actor->Location.X, actor->Location.Y, top + 150.f};
                        pawn->SetLocation(at);
                        pawn->Velocity = Classes::FVector{};
                    }
                });
                WaitGrounded();
                bool based = false;
                Classes::FVector landed{};
                OnGameThread([&]
                {
                    if (auto *pawn = game::Pawn())
                    {
                        landed = pawn->Location;
                        based = pawn->Base == actor;
                    }
                });
                s.notes.push_back(fmt::format(
                    "dropped from {:.0f} above her top: landed at {:.0f} ({:.0f} above her top), standing on her: {}",
                    150.f,
                    landed.Z, landed.Z - top, based));
                if (!based) p.Problem(fmt::format(
                    "the player isn't standing on the model (landed {:.0f} below its top): no collision",
                    top - landed.Z));

                // Her rigid body (the mesh's RB_BodySetup, cooked by PhysX when the body is made): a physics prop of her 300
                // units above the player's middle, beside her, falls and comes to rest on the floor, not through it
                Classes::AActor *prop = nullptr;
                std::string why;
                Classes::FVector start{}, rest{};
                OnGameThread([&]
                {
                    auto *mesh = static_cast<Classes::ADynamicSMActor *>(actor)->StaticMeshComponent->StaticMesh;
                    const mirage::physics::Vec at{actor->Location.X + 300.f, actor->Location.Y, home.Z + 300.f};
                    prop = mirage::physics::SpawnProp(mesh, at, 0, 0, 0, 1.f, &why);
                    if (prop) start = prop->Location;
                });
                if (!prop) p.Problem("her mesh made no physics prop: " + why);
                else
                {
                    // At rest: hardly moving over 10 ticks, after falling
                    Classes::FVector last = start;
                    const bool rested = WaitFor(15.0, [&]
                    {
                        WaitTicks(10);
                        Classes::FVector now{};
                        OnGameThread([&] { now = prop->Location; });
                        const float moved = std::fabs(now.X - last.X) + std::fabs(now.Y - last.Y) + std::fabs(
                                                now.Z - last.Z);
                        last = now;
                        return start.Z - now.Z > 100.f && moved < 1.f;
                    });
                    rest = last;
                    s.notes.push_back(fmt::format(
                        "a physics prop of her fell {:.0f} and came to rest {:.0f} below the player's middle ({})",
                        start.Z - rest.Z, home.Z - rest.Z, rested ? "at rest" : "still moving after 15 s"));
                    if (!rested) p.Problem("her physics prop didn't fall and come to rest");
                        // The floor is about 90 below the player's middle; through it, the prop would fall on
                    else if (home.Z - rest.Z > 200.f) p.Problem(
                        fmt::format("her physics prop fell through the floor ({:.0f} below)", home.Z - rest.Z));
                    OnGameThread([&] { prop->Destroy(); });
                }
            }
            OnGameThread([&]
            {
                if (auto *pawn = game::Pawn()) pawn->SetLocation(home);
                mirage::layers::Write("profile-lua", {}, &error);
            });
            for (const auto &m: mirage::mods::List())
                if (m.id == "profile-lua")
                {
                    std::error_code ec;
                    std::filesystem::remove(m.dir / "levels" / (map + ".toml"), ec);
                    std::filesystem::remove(m.dir / "levels", ec);
                }
            WaitPlayerReady(10.0);
            End(s);
        }

        // Step 31's mesh replacement, with tests/mods/model-test's content/meshes/: the Prologue's garbage bag
        // (P_Waste.GarbageBag_01.S_GarbageBag_01) replaced by Blender's Suzanne, on from the start like any content mod. The
        // level loaded before this step opened the packages holding the bag as rewritten copies: every component drawing it
        // now has Suzanne's size. The engine's world box is the box around the mesh's own box turned with the actor: its
        // half-diagonal is at least the mesh box's (so its largest axis at least that over sqrt(3)) and no axis passes it.
        // The bag's box (25.7, 22.9, 34.4) has a half-diagonal of 48.7; Suzanne's (68.4, 42.6, 49.2), 94.4: a world box whose
        // largest axis is between 54.5 and 94.4 is Suzanne's, and can't be the bag's. Its rigid body (the bag's RB_BodySetup,
        // kept) has Suzanne's shape: one convex element of her hull points, the farthest more than the bag's half-diagonal out.
        void TestMeshReplacement()
        {
            Step &s = Begin("Mirage mesh replacement");
            Probe p(s);
            if (!mirage::textures::WaitIdle(120.0)) p.Problem("the replacement index took more than 2 minutes");
            const auto st = mirage::textures::GetStatus("model-test");
            for (const auto &problem: st.problems) p.Problem(problem);
            constexpr float kBagDiagonal = 48.7f, kSuzanneDiagonal = 94.4f;
            int count = 0, suzannes = 0, bodies = 0, suzanneBodies = 0;
            float other = 0.f, reach = 0.f, bodyReach = 0.f;
            std::size_t bodyPoints = 0;
            OnGameThread([&]
            {
                std::set<Classes::UStaticMesh *> meshes;
                for (auto *c: game::ObjectsOf<Classes::UStaticMeshComponent>())
                {
                    if (!c->StaticMesh || c->StaticMesh->GetName() != "S_GarbageBag_01" || !c->Owner) continue;
                    if (meshes.insert(c->StaticMesh).second && c->StaticMesh->BodySetup)
                    {
                        ++bodies;
                        auto &convex = c->StaticMesh->BodySetup->AggGeom.ConvexElems;
                        float farthest = 0.f;
                        bodyPoints = convex.Num() == 1 ? convex[0].VertexData.Num() : 0;
                        for (std::size_t i = 0; i < bodyPoints; ++i)
                        {
                            const auto &v = convex[0].VertexData[i];
                            farthest = std::max({farthest, std::fabs(v.X), std::fabs(v.Y), std::fabs(v.Z)});
                        }
                        bodyReach = farthest;
                        suzanneBodies += convex.Num() == 1 && bodyPoints >= 4 && bodyPoints <= 26 && farthest >
                                kBagDiagonal;
                    }
                    const Classes::AActor *a = c->Owner;
                    const float scale = a->DrawScale * std::max({
                                            a->DrawScale3D.X, a->DrawScale3D.Y, a->DrawScale3D.Z
                                        }) * c->Scale *
                                        std::max({c->Scale3D.X, c->Scale3D.Y, c->Scale3D.Z});
                    if (!(scale > 0.f) || c->Bounds.SphereRadius <= 0.f) continue;
                    ++count;
                    const auto &e = c->Bounds.BoxExtent;
                    const float largest = std::max({e.X, e.Y, e.Z}) / scale;
                    reach = largest;
                    if (largest > kSuzanneDiagonal / std::sqrt(3.f) - 0.5f && largest < kSuzanneDiagonal + 0.5f) ++
                            suzannes;
                    else other = largest;
                }
            });
            s.notes.push_back(fmt::format(
                "{} component(s) draw the bag, {} at Suzanne's size (the last reaches {:.1f} on its longest axis: "
                "the bag can't pass {:.1f})", count, suzannes, reach, kBagDiagonal));
            s.notes.push_back(fmt::format(
                "{} bag mesh(es) with a rigid body, {} of Suzanne's shape (the last: {} point(s), the farthest {:.1f} out)",
                bodies, suzanneBodies, bodyPoints, bodyReach));
            if (count == 0) p.Problem(
                "no component in the level draws S_GarbageBag_01 (is the Prologue's art map loaded?)");
            else if (suzannes != count)
                p.Problem(fmt::format("{} of {} garbage bags aren't Suzanne (one reaches {:.1f})", count - suzannes,
                                      count, other));
            if (bodies == 0) p.Problem("no replaced bag mesh has a rigid body");
            else if (suzanneBodies != bodies)
                p.Problem(fmt::format("{} of {} replaced bag meshes keep a body that isn't Suzanne's shape",
                                      bodies - suzanneBodies, bodies));
            End(s);
        }

        // Step 31's skeletal mesh replacement, with tests/mods/arms-test: Faith's first-person arms
        // (CH_TKY_Crim_Fixer_1P.SK_UpperBody, loaded with the game's scripts before Mirage) replaced by box arms, a skinned
        // model swapped in memory (runtime/content/models.h). Its module turns it on and off. On: the pawn's first-person mesh and the
        // template new pawns copy (TdGame.Default__TdPlayerPawn.TdPawnMesh1p) draw the copy's mesh, with the box arms' bounds
        // (radius 63.8; the arms' are 123.0), her hand still where her skeleton puts it (the arms' animations play on the
        // model), and a respawned pawn gets it too. Off: the original on the pawn now and on the next one. Left on.
        void TestArms()
        {
            Step &s = Begin("Mirage arms");
            Probe p(s);
            Module *m = modules::Find("Box Arms");
            if (!m)
            {
                p.Problem("the Box Arms module (tests/mods/arms-test) is missing");
                End(s);
                return;
            }
            constexpr float kArmsRadius = 123.0f, kBoxRadius = 63.8f;
            struct Arms
            {
                std::string mesh, templ;
                float radius = 0.f, hand = -1.f;
            };
            const auto read = [&]
            {
                Arms a;
                OnGameThread([&]
                {
                    auto *pawn = game::Pawn();
                    if (pawn && pawn->Mesh1p && pawn->Mesh1p->SkeletalMesh)
                    {
                        a.mesh = pawn->Mesh1p->SkeletalMesh->GetPathName();
                        a.radius = pawn->Mesh1p->SkeletalMesh->Bounds.SphereRadius;
                        mirage::call::Params c(pawn->Mesh1p, "GetBoneLocation");
                        c.SetName("BoneName", "LeftHand");
                        c.Set("Space", std::int32_t{0});
                        Classes::FVector v{};
                        if (mirage::call::Call(pawn->Mesh1p, c) && c.GetRaw("ReturnValue", &v, sizeof v))
                        {
                            const float dx = v.X - pawn->Location.X, dy = v.Y - pawn->Location.Y, dz =
                                    v.Z - pawn->Location.Z;
                            a.hand = std::sqrt(dx * dx + dy * dy + dz * dz);
                        }
                    }
                    auto *t = game::FindObject<Classes::USkeletalMeshComponent>(
                        "TdSkeletalMeshComponent TdGame.Default__TdPlayerPawn.TdPawnMesh1p");
                    if (t && t->SkeletalMesh) a.templ = t->SkeletalMesh->GetPathName();
                });
                return a;
            };
            const auto set = [&](bool on)
            {
                OnRenderThread([m, on] { m->SetEnabled(on); });
                WaitTicks(3); // Applied on the game thread; the copy built on a worker, swapped in on a tick
                const bool built = WaitFor(60.0, []
                {
                    bool pending = true;
                    OnGameThread([&] { pending = mirage::models::SkeletalPending(); });
                    return !pending;
                });
                if (!built) p.Problem("the arms' copy took more than a minute to build");
                WaitTicks(3);
            };
            const auto isCopy = [](const std::string &path)
            {
                return path.rfind("CH_TKY_Crim_Fixer_1P_", 0) == 0 && path.size() > 13 && path.ends_with(
                           ".SK_UpperBody");
            };
            const auto respawn = [&]
            {
                if (!RestartAndWait()) p.Problem("the player wasn't respawned");
                WaitTicks(10);
            };

            set(false);
            Arms a = read();
            s.notes.push_back(fmt::format(
                "off: {} (radius {:.1f}), the template {}, the left hand {:.0f} from the pawn", a.mesh, a.radius,
                a.templ, a.hand));
            if (a.mesh != "CH_TKY_Crim_Fixer_1P.SK_UpperBody" || std::fabs(a.radius - kArmsRadius) > 1.f)
                p.Problem(fmt::format("off: the arms are {} (radius {:.1f}), not Faith's", a.mesh, a.radius));
            const float hand = a.hand;

            set(true);
            a = read();
            s.notes.push_back(fmt::format("on: {} (radius {:.1f}), the template {}, the left hand {:.0f} from the pawn",
                                          a.mesh, a.radius, a.templ, a.hand));
            if (!isCopy(a.mesh) || std::fabs(a.radius - kBoxRadius) > 0.5f)
                p.Problem(fmt::format("on: the arms are {} (radius {:.1f}), not the box arms (radius {:.1f})", a.mesh,
                                      a.radius, kBoxRadius));
            if (!isCopy(a.templ)) p.Problem("on: new pawns' arms (the template) are " + a.templ + ", not the box arms");
            if (a.hand < 0.f || a.hand > 300.f || (hand > 0.f && std::fabs(a.hand - hand) > 100.f))
                p.Problem(fmt::format(
                    "on: the left hand is {:.0f} from the pawn (off: {:.0f}): the skeleton doesn't drive the box arms",
                    a.hand, hand));
            respawn();
            a = read();
            if (!isCopy(a.mesh)) p.Problem("on: a respawned pawn's arms are " + a.mesh + ", not the box arms");

            set(false);
            a = read();
            if (a.mesh != "CH_TKY_Crim_Fixer_1P.SK_UpperBody" || a.templ != a.mesh)
                p.Problem("off again: the arms are " + a.mesh + " and the template's " + a.templ + ", not Faith's");
            respawn();
            a = read();
            if (a.mesh != "CH_TKY_Crim_Fixer_1P.SK_UpperBody") p.Problem(
                "off again: a respawned pawn's arms are " + a.mesh + ", not Faith's");

            set(true); // As the player would have it
            p.Check(1, true);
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

        // Step 28's navigation, its first question: the editor's path builder (AScout::DefinePaths, through a TdScout's Exec)
        // run in the game on the loaded level. It must run, leave reach specs between the navigation points, and leave the game
        // playing: a garbage collection right after (the old reach specs freed: none may still be reachable from the
        // navigation octree), a patrol cop that then fights the player, and that cop's pathfinding routed over the new reach
        // specs and walked to a far navigation point.
        void TestPathBuilding()
        {
            Step &s = Begin("Mirage path building");
            Probe p(s);
            WaitPlayerReady(10.0);
            mirage::nav::Stats before, after;
            std::string error;
            bool built = false;
            const double t0 = GameSeconds();
            OnGameThread([&]
            {
                before = mirage::nav::Count();
                built = mirage::nav::BuildPaths(&error);
                after = mirage::nav::Count();
            }, 120.0);
            s.notes.push_back(fmt::format("{}: {} navigation points, reach specs {} -> {}, {:.1f} s of game time",
                                          built ? "built" : "not built: " + error,
                                          after.points, before.reachSpecs, after.reachSpecs, GameSeconds() - t0));
            if (!built) p.Problem("the path builder didn't run: " + error);
            else if (after.points > 1 && after.reachSpecs == 0) p.Problem("no reach specs after building paths");
            WaitPlayerReady(10.0);
            bool playing = false;
            OnGameThread([&] { playing = game::Pawn() != nullptr && !game::IsLoading(); });
            if (!playing) p.Problem("the player isn't playing after building paths");

            // The old reach specs collected, then an AI that queries the paths
            std::string gc;
            OnGameThread([&] { game::ConsoleCommand("obj garbage", &gc); });
            mirage::layers::EditActor cop;
            cop.name = "PathCop";
            cop.cls = "mirage-ai:classes/MirageBot.uc";
            std::string map;
            OnGameThread([&]
            {
                map = mirage::layers::CurrentMap();
                if (auto *pawn = game::Pawn())
                {
                    const float rad = static_cast<float>(pawn->Rotation.Yaw & 0xFFFF) * 6.2831853f / 65536.f;
                    cop.location[0] = pawn->Location.X + std::cos(rad) * 600.f;
                    cop.location[1] = pawn->Location.Y + std::sin(rad) * 600.f;
                    cop.location[2] = pawn->Location.Z + 40.f;
                }
                mirage::layers::Write("profile-lua", {cop}, &error);
            });
            Classes::FVector first{}, moved{};
            bool fighting = false;
            const auto bot = [&]() -> Classes::ATdBotPawn *
            {
                for (auto *a: game::ActorsOf(Classes::ATdBotPawn::StaticClass()))
                    if (!a->bDeleteMe && !static_cast<Classes::ATdBotPawn *>(a)->bInitializing && static_cast<
                            Classes::ATdBotPawn *>(a)->myController)
                        return static_cast<Classes::ATdBotPawn *>(a);
                return nullptr;
            };
            const auto dist = [](const Classes::FVector &a, const Classes::FVector &b)
            {
                const float dx = a.X - b.X, dy = a.Y - b.Y, dz = a.Z - b.Z;
                return std::sqrt(dx * dx + dy * dy + dz * dz);
            };
            WaitFor(15.0, [&]
            {
                bool there = false;
                OnGameThread([&]
                {
                    if (auto *b = bot())
                    {
                        there = true;
                        first = b->Location;
                    }
                });
                return there;
            });
            WaitFor(8.0, [&]
            {
                OnGameThread([&] { if (auto *b = bot()) fighting = b->myController->myEnemy == game::Pawn(); });
                return fighting;
            });
            s.notes.push_back(fmt::format("after a garbage collection, a cop on the new paths: {}",
                                          fighting ? "fighting" : "not fighting"));
            if (!fighting) p.Problem("the cop didn't take the player as its enemy after the paths were built");

            // The AI paths over the new reach specs: the controller's own FindPathTo (native) to a navigation point 1,000 to
            // 3,000 units away gives a route of several points, and the game's debug MoveToPos (TestingState_MoveToPos, not
            // interruptible) walks the cop along it to that point.
            Classes::FVector goal{};
            int route = 0, tried = 0;
            std::string why;
            OnGameThread([&]
            {
                auto *b = bot();
                auto *world = game::World();
                if (!b || !world)
                {
                    why = "no cop or world";
                    return;
                }
                if (!mirage::call::LayoutChecked(&why)) return;
                std::vector<Classes::ANavigationPoint *> distant;
                int all = 0, linked = 0;
                float nearest = 1e9f, farthest = 0.f;
                for (auto *n = world->NavigationPointList; n && all < 100000; n = n->nextNavigationPoint)
                {
                    const float d = dist(n->Location, b->Location);
                    ++all;
                    if (n->PathList.Num() > 0)
                    {
                        ++linked;
                        nearest = std::min(nearest, d);
                        farthest = std::max(farthest, d);
                    }
                    if (d > 1000.f && d < 3000.f && n->PathList.Num() > 0) distant.push_back(n);
                }
                std::sort(distant.begin(), distant.end(), [&](auto *x, auto *y)
                {
                    return dist(x->Location, b->Location) > dist(y->Location, b->Location);
                });
                for (auto *n: distant)
                {
                    if (++tried > 40) break;
                    mirage::call::Params find(b->myController, "FindPathTo");
                    find.SetRaw("aPoint", &n->Location, sizeof n->Location);
                    find.Set("MaxPathLength", std::int32_t{0});
                    find.Set("bReturnPartial", false);
                    if (!find.Valid() || !mirage::call::Call(b->myController, find, &why))
                    {
                        if (why.empty()) why = find.Error();
                        return;
                    }
                    if (b->myController->RouteCache.Num() >= 3)
                    {
                        // FindPathTo fills the route it found
                        goal = n->Location;
                        route = b->myController->RouteCache.Num();
                        b->myController->MoveToPos(goal);
                        return;
                    }
                }
                why = fmt::format(
                    "no route of 3 or more points to any of {} navigation points tried ({} points, {} with reach specs, "
                    "{:.0f} to {:.0f} units from the cop)", tried, all, linked, nearest, farthest);
            });
            float left = 0.f;
            const double walk0 = GameSeconds();
            if (route == 0) p.Problem("FindPathTo over the new paths: " + why);
            else
            {
                // shortcut: 25 s covers 3,000 units at a cop's run; a slower bot class would need more
                const bool arrived = WaitFor(25.0, [&]
                {
                    OnGameThread([&]
                    {
                        if (auto *b = bot())
                        {
                            moved = b->Location;
                            left = dist(moved, goal);
                        }
                    });
                    return left < 150.f;
                });
                s.notes.push_back(fmt::format(
                    "FindPathTo: a route of {} points to a navigation point {:.0f} units away; MoveToPos: {} ({:.0f} units left, {:.1f} s)",
                    route, dist(first, goal), arrived ? "arrived" : "didn't arrive", left, GameSeconds() - walk0));
                if (!arrived) p.Problem(fmt::format("the cop didn't walk the route to its goal ({:.0f} units left)",
                                                    left));
            }
            OnGameThread([&] { mirage::layers::Write("profile-lua", {}, &error); });
            for (const auto &m: mirage::mods::List())
                if (m.id == "profile-lua")
                {
                    std::error_code ec;
                    std::filesystem::remove(m.dir / "levels" / (map + ".toml"), ec);
                    std::filesystem::remove(m.dir / "levels", ec);
                }
            WaitPlayerReady(10.0);
            End(s);
        }

        // World access (step 14), with tests/mods/world-access (Lua): an actor (a DynamicSMActor_Spawnable) spawned with the Tag
        // "WorldGravityZ" (a name the game has, no class's) comes to the
        // mod as actor_added (its class with it); the mod finds it by tag and around the player (the player first: nearest
        // first) and an engine class's actors; destroyed, it comes as actor_removed equal (==) to the one the mod kept, which is
        // no longer valid and reads as nothing. Handles (object_handle / handle_object): valid while the object lives, invalid
        // once it is destroyed, and a handle naming another object at the same address is refused. A checkpoint restart comes
        // as restart, and a handle of the old player is invalid after it. The comparison's cost is in the notes.
        std::string WorldShared(const char *key)
        {
            char v[256]{};
            mirage::mods::game_api::ShareGet("world-access", key, v, sizeof v);
            return v;
        }

        float WorldSharedNum(const char *key) { return util::ParseFloatOr(WorldShared(key), -1.f); }

        // Step 14 from C# (tests/mods/world-cs): the same probe as the Lua step (an actor tagged "WorldGravityZ" beside the player)
        // comes to the C# mod as ActorAdded with its class; Mod.Actors finds it by tag (alone), around the player (the player
        // first) and by class, a missing class matches nothing; destroyed, ActorRemoved's object equals the kept one and the kept
        // handle no longer resolves; a checkpoint restart comes as Restart. The mod reports in its module's settings.
        void TestWorldAccessCs()
        {
            Step &s = Begin("Mirage world access (C#)");
            Probe p(s);
            Module *m = modules::Find("World access (C#)");
            if (!m)
            {
                p.Problem(
                    "the World access (C#) module is missing (tests/mods/world-cs: compiled in the game, its log says why)");
                End(s);
                return;
            }
            const auto num = [m](const char *name)
            {
                auto *v = dynamic_cast<ctl::SliderInt *>(m->FindSetting(name));
                return v ? v->Get() : -999;
            };
            OnRenderThread([m] { m->SetEnabled(true); });
            WaitTicks(5);

            Classes::AActor *probe = nullptr;
            OnGameThread([&]
            {
                auto *pawn = game::Pawn();
                if (!pawn) return;
                Classes::FVector at = pawn->Location;
                at.X += 200.f;
                probe = pawn->Spawn(Classes::ADynamicSMActor_Spawnable::StaticClass(), nullptr, Classes::FName{}, at,
                                    pawn->Rotation, nullptr, true);
                if (probe) probe->Tag = Classes::FName("WorldGravityZ");
            });
            if (!probe)
            {
                p.Problem("the probe actor didn't spawn");
                End(s);
                return;
            }
            if (!WaitFor(10.0, [&] { return num("Queried") == 1; })) p.Problem(
                "the C# mod never queried (no ActorAdded with the probe)");
            if (num("Probe class ok") != 1) p.Problem(
                "ActorAdded didn't bring the probe with its class (DynamicSMActor_Spawnable)");
            if (num("Query tag") != 1) p.Problem(fmt::format("Actors(tag:) didn't find the probe alone ({})",
                                                             num("Query tag")));
            if (num("Query near") != 1) p.Problem(
                "Actors(near: player, radius:) didn't list the player first with the probe among them");
            if (num("Query class") < 1) p.Problem("Actors(className: \"Engine.PlayerStart\") found none");
            if (num("Query missing") != 0) p.Problem("a class that doesn't exist matched actors");

            OnGameThread([&] { if (probe && !probe->bDeleteMe) probe->Destroy(); });
            if (!WaitFor(5.0, [&] { return num("Probe removed") == 1; })) p.Problem(
                "ActorRemoved didn't come equal to the probe the mod kept");
            else if (num("Handle after") != 0) p.Problem(
                "the kept probe's handle still resolved after it was destroyed");

            const int restarts = num("Restarts");
            RestartAndWait();
            if (!WaitFor(10.0, [&] { return num("Restarts") > restarts; })) p.Problem(
                "no Restart event after the checkpoint restart");
            WaitPlayerReady(10.0);
            s.notes.push_back(fmt::format("{} actors added, {} removed, PlayerStarts {}, restarts {}", num("Added"),
                                          num("Removed"),
                                          num("Query class"), num("Restarts")));
            OnRenderThread([m] { m->SetEnabled(false); });
            p.Check(1, true);
            End(s);
        }

#if MIRAGE_FEATURE_OBJECT_INSPECTOR
        void TestObjectInspector()
        {
            Step &s = Begin("Mirage inspector");
            Probe p(s);
            if (const std::string why = WaitPlayerReady(10.0); why.empty())
            {
                std::string failure;
                OnGameThread([&] { failure = mirage::inspector::SelfTest(); });
                if (!failure.empty()) p.Problem(failure);
                else p.Check(1, true);
            } else
            {
                p.Problem(why);
            }
            End(s);
        }
#endif

        void TestWorldAccess()
        {
            Step &s = Begin("Mirage world access");
            Probe p(s);
            namespace ga = mirage::mods::game_api;
            Module *m = modules::Find("World access (Lua)");
            if (!m)
            {
                p.Problem("the World access (Lua) module is missing (tests/mods/world-access)");
                End(s);
                return;
            }
            OnRenderThread([m] { m->SetEnabled(true); });
            WaitTicks(5);

            // 1. Spawned: an Actor with a tag, beside the player
            Classes::AActor *probe = nullptr;
            MirageHandle h{};
            h.size = sizeof h;
            OnGameThread([&]
            {
                auto *pawn = game::Pawn();
                if (!pawn) return;
                Classes::FVector at = pawn->Location;
                at.X += 200.f;
                probe = pawn->Spawn(Classes::ADynamicSMActor_Spawnable::StaticClass(), nullptr, Classes::FName{}, at,
                                    pawn->Rotation, nullptr, true);
                if (!probe) return;
                probe->Tag = Classes::FName("WorldGravityZ"); // A name the game has (FName only finds names)
                ga::ObjectHandle(reinterpret_cast<MirageObject *>(probe), &h);
            });
            if (!probe)
            {
                p.Problem("the probe actor didn't spawn");
                End(s);
                return;
            }
            WaitFor(5.0, [] { return WorldSharedNum("queried") == 1.f; }); // Set last, after every query
            if (WorldShared("probe_class") != "DynamicSMActor_Spawnable") p.Problem(
                "actor_added didn't bring the probe with its class (got '" + WorldShared("probe_class") + "')");
            if (WorldSharedNum("probe_valid") != 1.f) p.Problem("the probe wasn't valid in its actor_added event");
            if (WorldSharedNum("query_tag") != 1.f || WorldSharedNum("query_tag_is_probe") != 1.f)
                p.Problem(fmt::format("actors{{tag}} found {} actor(s), not the probe alone",
                                      WorldShared("query_tag")));
            if (WorldSharedNum("query_near_has_probe") != 1.f || WorldSharedNum("query_near_sorted") != 1.f)
                p.Problem(
                    "actors{near = pawn, radius} didn't list them nearest first with the player and the probe among them");
            if (WorldSharedNum("query_class") < 1.f) p.Problem("actors{class = \"Engine.PlayerStart\"} found none");
            if (WorldSharedNum("query_missing") != 0.f) p.Problem("a class that doesn't exist matched actors");

            // 2. Handles: valid now; another object at that address (a different name) is refused
            MirageObject *back = nullptr;
            MirageObject *forged = nullptr;
            OnGameThread([&]
            {
                back = ga::HandleObject(&h);
                MirageHandle other = h;
                ++other.name_number;
                forged = ga::HandleObject(&other);
            });
            if (back != reinterpret_cast<MirageObject *>(probe)) p.Problem(
                "the probe's handle didn't give the probe back");
            if (forged) p.Problem("a handle with another name at the same address gave an object");

            // 3. Destroyed: actor_removed is the kept one, which is no longer valid; the handle is invalid too
            const float removedBefore = WorldSharedNum("removed");
            OnGameThread([&] { if (probe && !probe->bDeleteMe) probe->Destroy(); });
            WaitFor(5.0, [] { return WorldSharedNum("probe_removed") == 1.f; });
            if (WorldSharedNum("probe_removed") != 1.f) p.Problem(
                "actor_removed didn't come equal (==) to the probe the mod kept");
            if (WorldSharedNum("kept_valid_after") != 0.f) p.Problem(
                "the kept probe was still valid after it was destroyed");
            if (WorldShared("kept_z_after") != "nil") p.Problem(
                "the destroyed probe read " + WorldShared("kept_z_after") + ", not nothing");
            if (WorldSharedNum("removed") <= removedBefore) p.Problem("no actor_removed counted");
            MirageObject *after = reinterpret_cast<MirageObject *>(1);
            WaitTicks(3);
            OnGameThread([&] { after = ga::HandleObject(&h); });
            if (after) p.Problem("the destroyed probe's handle still gave an object");

            // 4. A checkpoint restart: the restart event; the old player's handle is invalid after it
            MirageHandle oldPawn{};
            oldPawn.size = sizeof oldPawn;
            const float restartsBefore = WorldSharedNum("restarts");
            OnGameThread([&] { ga::ObjectHandle(reinterpret_cast<MirageObject *>(game::Pawn()), &oldPawn); });
            RestartAndWait();
            WaitFor(10.0, [&] { return WorldSharedNum("restarts") > restartsBefore; });
            MirageObject *oldBack = reinterpret_cast<MirageObject *>(1);
            OnGameThread([&] { oldBack = ga::HandleObject(&oldPawn); });
            if (WorldSharedNum("restarts") <= restartsBefore) p.
                    Problem("no restart event after the checkpoint restart");
            // level_streamed: layer-test's own sublevel (LayerTestArea) hidden, then shown again, through the engine's streaming
            {
                const float streamedBefore = WorldSharedNum("streamed");
                const auto show = [](bool visible)
                {
                    bool found = false;
                    OnGameThread([&]
                    {
                        auto *world = static_cast<Classes::AWorldInfo *>(game::World());
                        if (!world) return;
                        for (std::size_t i = 0; i < world->StreamingLevels.Num(); ++i)
                            if (Classes::ULevelStreaming *l = world->StreamingLevels[i];
                                l && l->PackageName.GetName() == "LayerTestArea")
                            {
                                l->bShouldBeVisible = visible;
                                found = true;
                            }
                    });
                    return found;
                };
                if (!show(false)) p.Problem(
                    "LayerTestArea (layer-test's sublevel) isn't streamed in: level_streamed can't be checked");
                else
                {
                    const bool out = WaitFor(10.0, [&] { return WorldShared("last_streamed") == "out LayerTestArea"; });
                    show(true);
                    const bool in = WaitFor(10.0, [&] { return WorldShared("last_streamed") == "in LayerTestArea"; });
                    if (!out) p.Problem("no level_streamed (hidden) when LayerTestArea was hidden");
                    else if (!in) p.Problem("no level_streamed (shown) when LayerTestArea was shown again");
                    else s.notes.push_back(fmt::format("level_streamed: LayerTestArea out and in ({} events)",
                                                       WorldSharedNum("streamed") - streamedBefore));
                }
            }

            // The engine's player state hook: a new move (a fall from a little above the floor) comes to mods as player_state
            WaitPlayerReady(10.0);
            const float statesBefore = WorldSharedNum("player_states");
            OnGameThread([]
            {
                auto *pawn = game::Pawn();
                if (!pawn) return;
                pawn->Location.Z += 150.f;
                pawn->Velocity = Classes::FVector{};
                pawn->Physics = Classes::EPhysics::PHYS_Falling;
                mirage::engine::SetMove(pawn, Classes::EMovement::MOVE_Falling);
            });
            WaitFor(3.0, [&] { return WorldSharedNum("player_states") > statesBefore; });
            if (WorldSharedNum("player_states") <= statesBefore) p.Problem(
                "no player_state event after a new move (the engine's state handler hook)");
            WaitGrounded();
            if (oldBack) p.Problem("the old player's handle still gave an object after the restart");

            const auto st = mirage::world_events::GetStats();
            const std::uint64_t unchanged = st.compares - st.changed;
            s.notes.push_back(fmt::format(
                "{} actors in play; compared on {} ticks, {} with a change: {:.3f} ms a tick on average, "
                "an unchanged tick {:.1f} us, max {:.3f} ms (a restart's); seen: {:.0f} added, {:.0f} removed, "
                "{:.0f} restart(s), {:.0f} streamed",
                st.actors, st.compares, st.changed, st.compares ? st.totalCompareMs / st.compares : 0.0,
                unchanged ? st.unchangedCompareMs * 1000.0 / static_cast<double>(unchanged) : 0.0,
                st.maxCompareMs, WorldSharedNum("added"), WorldSharedNum("removed"), WorldSharedNum("restarts"),
                WorldSharedNum("streamed")));
            OnRenderThread([m] { m->SetEnabled(false); });
            WaitGrounded();
            End(s);
        }

        // Reversible changes (step 15), with tests/mods/changes-lua: its transaction halves the level's gravity (written twice:
        // the first old value is kept) and lowers KillZ, and a write outside it moves StallZ. The mod manager's list has the
        // transaction with its 2 values. Off, the mod reverts: gravity and KillZ exactly as before, StallZ still moved. On again,
        // then a hot reload: unloading puts the transaction back by itself, so the mod's new code halves the level's own gravity
        // once (0.5x, not 0.25x). Off at the end: the level as it was.
        float ChangesShared(const char *key)
        {
            char v[64]{};
            mirage::mods::game_api::ShareGet("changes-lua", key, v, sizeof v);
            return util::ParseFloatOr(v, -1.f);
        }

        void TestChangeLog()
        {
            Step &s = Begin("Mirage change log");
            Probe p(s);
            Module *m = modules::Find("Changes (Lua)");
            if (!m)
            {
                p.Problem("the Changes (Lua) module is missing (tests/mods/changes-lua)");
                End(s);
                return;
            }
            struct World
            {
                float gravity = 0.f, killZ = 0.f, stallZ = 0.f;
            };
            const auto read = []
            {
                World w;
                OnGameThread([&]
                {
                    if (auto *world = static_cast<Classes::AWorldInfo *>(game::World()))
                    {
                        w.gravity = world->WorldGravityZ;
                        w.killZ = world->KillZ;
                        w.stallZ = world->StallZ;
                    }
                });
                return w;
            };
            OnRenderThread([m] { m->SetEnabled(false); });
            WaitTicks(3);
            const World before = read();

            // 1. The transaction, and the write outside it
            const float idBefore = ChangesShared("id");
            OnRenderThread([m] { m->SetEnabled(true); });
            WaitFor(5.0, [&] { return ChangesShared("id") > idBefore; });
            const World on = read();
            if (on.gravity != before.gravity * 0.5f || on.killZ != before.killZ - 1000.f || on.stallZ != before.stallZ +
                1.f)
                p.Problem(fmt::format("the mod's writes didn't land: gravity {} -> {}, KillZ {} -> {}, StallZ {} -> {}",
                                      before.gravity,
                                      on.gravity, before.killZ, on.killZ, before.stallZ, on.stallZ));
            const auto list = mirage::changes::List("changes-lua");
            if (list.empty() || list.back().paths.size() != 2)
                p.Problem(fmt::format("the mod manager's list has {} transaction(s), the last with {} value(s), not 2",
                                      list.size(),
                                      list.empty() ? 0 : list.back().paths.size()));

            // 2. Off: the mod reverts; the write outside stays
            OnRenderThread([m] { m->SetEnabled(false); });
            WaitFor(5.0, [] { return ChangesShared("reverted") >= 2.f; });
            const World off = read();
            if (off.gravity != before.gravity || off.killZ != before.killZ)
                p.Problem(fmt::format("revert left gravity {} (was {}), KillZ {} (was {})", off.gravity, before.gravity,
                                      off.killZ, before.killZ));
            if (off.stallZ != before.stallZ + 1.f) p.Problem("the write outside the transaction was put back too");

            // 3. On again, and a hot reload: the unload puts it back, the new code applies it once
            const float idOn = ChangesShared("id");
            OnRenderThread([m] { m->SetEnabled(true); });
            WaitFor(5.0, [&] { return ChangesShared("id") > idOn; });
            const float idReload = ChangesShared("id");
            std::string reload;
            OnGameThread([&] { reload = mirage::mods::Reload("changes-lua"); }, 10.0);
            if (!reload.empty()) p.Problem("hot reload: " + reload);
            WaitFor(10.0, [&] { return ChangesShared("id") > idReload; });
            const World reloaded = read();
            if (reloaded.gravity != before.gravity * 0.5f)
                p.Problem(fmt::format(
                    "after the hot reload the gravity is {} ({}x the level's): the unload didn't put it back",
                    reloaded.gravity, reloaded.gravity / before.gravity));

            // 4. Off: the level as it was (and StallZ, the write outside, by hand)
            OnRenderThread([m] { m->SetEnabled(false); });
            WaitFor(5.0, [&] { return read().gravity == before.gravity; });
            const World end = read();
            OnGameThread([&]
            {
                if (auto *world = static_cast<Classes::AWorldInfo *>(game::World())) world->StallZ = before.stallZ;
            });
            if (end.gravity != before.gravity || end.killZ != before.killZ) p.Problem(
                "switched off at the end, the level isn't as it was");
            s.notes.push_back(fmt::format(
                "gravity {} -> {} -> {} (reverted), 0.5x again after a hot reload; KillZ {} -> {} -> {}; "
                "StallZ moved outside the transaction and kept; the mod manager lists the transaction "
                "with {} values", before.gravity, on.gravity, off.gravity, before.killZ, on.killZ, off.killZ,
                list.empty() ? 0 : list.back().paths.size()));
            End(s);
        }

        float StandingJump();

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

        // Script injection (step 11), the milestone: two Lua mods (tests/mods/inject-a, inject-b) inject at one place in the
        // middle of TdGame.TdMove_Jump.StartMove. inject-a (priority 10) sets the local CurrentWeaponType to 1 before the branch
        // that picks BaseJumpZHeavy over BaseJumpZ, so a standing jump changes height; inject-b (priority 0) runs after it and
        // sees the 1. A hot reload of inject-a takes its injection out and puts it back; with both off the function is its
        // original bytecode again, byte for byte. Higher Jumps (a script patch of the same function) goes under the injections.
        void TestScriptInjectionMods()
        {
            Step &s = Begin("Mirage script injection (Lua)");
            Probe p(s);
            namespace mm = mirage::mods;
            Module *a = modules::Find("Inject A (Lua)");
            Module *b = modules::Find("Inject B (Lua)");
            Module *higher = modules::Find("Higher Jumps");
            Classes::UStruct *fn = nullptr;
            OnGameThread([&] { fn = mirage::scripts::Find("TdGame.TdMove_Jump.StartMove"); });
            if (!a || !b || !fn)
            {
                p.Problem(!fn
                              ? "TdGame.TdMove_Jump.StartMove wasn't found"
                              : "the Inject A / Inject B (Lua) modules are missing (tests/mods)");
                End(s);
                return;
            }
            const auto bytes = [&]
            {
                std::vector<std::uint8_t> out;
                OnGameThread([&]
                {
                    const auto *data = *reinterpret_cast<std::uint8_t * const*>(&fn->Script);
                    const std::int32_t count = *reinterpret_cast<const std::int32_t *>(
                        reinterpret_cast<const std::uint8_t *>(&fn->Script) + 4);
                    out.assign(data, data + count);
                });
                return out;
            };
            const auto intOf = [](Module *m, const char *name)
            {
                auto *v = dynamic_cast<ctl::SliderInt *>(m->FindSetting(name));
                return v ? v->Get() : -2;
            };
            const auto setOn = [&](Module *m, bool on)
            {
                OnRenderThread([m, on] { m->SetEnabled(on); });
                WaitTicks(10); // They inject or remove on their next tick
            };
            const bool higherWas = higher && higher->Enabled();
            if (higher) setOn(higher, false);
            setOn(a, false);
            setOn(b, false);
            OnGameThread([] { player_state::Save(); });

            const std::vector<std::uint8_t> original = bytes();
            // Every jump from the same place (a standing jump's height depends on the floor under it: after Higher Jumps' jump
            // the player lands elsewhere): the state saved above, put back before each
            const auto jumpFromStart = []
            {
                OnGameThread([] { player_state::Load(); });
                WaitGrounded();
                return StandingJump();
            };
            const float normal = jumpFromStart();

            setOn(b, true);
            setOn(a, true);
            if (bytes() == original) p.Problem(
                "with both on, StartMove's bytecode is unchanged (the mods' logs say why)");
            // A module's change lands on one of its ticks, which the scheduler may defer: wait for the change itself (who
            // patched StartMove, which injections it has; a rebuild numbers its sites anew, so the bytes differ each time)
            const auto patchedBy = [&]
            {
                std::string owner;
                OnGameThread([&] { owner = mirage::scripts::Owner(fn); });
                return owner;
            };
            const auto injectedBy = [](const char *mod)
            {
                for (const auto &i: mirage::inject::List())
                    if (i.owner == mod && i.function.find("StartMove") != std::string::npos && i.places > 0) return
                            true;
                return false;
            };
            if (auto *seen = dynamic_cast<ctl::SliderInt *>(b->FindSetting("Seen"))) OnRenderThread([seen]
            {
                seen->Set(-1);
            });
            const int runsBefore = intOf(a, "Runs");
            const float heavy = jumpFromStart();
            if (intOf(a, "Runs") <= runsBefore) p.Problem("inject-a's callback didn't run during the jump");
            if (intOf(b, "Seen") != 1) p.Problem(
                "inject-b saw CurrentWeaponType " + std::to_string(intOf(b, "Seen")) + ", not inject-a's 1 (order)");

            // Higher Jumps patches the same function: under the injections, both apply
            float both = -1.f;
            if (higher)
            {
                setOn(higher, true);
                if (!WaitFor(10.0, [&] { return patchedBy() == "higher-jumps"; })) p.Problem(
                    "Higher Jumps didn't patch under the injections");
                both = jumpFromStart();
                setOn(higher, false);
                if (!WaitFor(10.0, [&] { return patchedBy() != "higher-jumps"; })) p.Problem(
                    "Higher Jumps' patch stayed after it went off");
            }

            // Hot reload of inject-a: its injection out, the mod loaded again, its injection back on its next tick
            std::string reload = "timed out";
            OnGameThread([&] { reload = mm::Reload("inject-a"); }, 15.0);
            if (!reload.empty()) p.Problem("hot reload of inject-a: " + reload);
            Module *a2 = modules::Find("Inject A (Lua)");
            if (a2 && !a2->Enabled()) setOn(a2, true);
            if (!WaitFor(10.0, [&] { return injectedBy("inject-a"); })) p.Problem(
                "inject-a's injection didn't come back after its reload");
            if (auto *seen = dynamic_cast<ctl::SliderInt *>(b->FindSetting("Seen"))) OnRenderThread([seen]
            {
                seen->Set(-1);
            });
            const float reloaded = jumpFromStart();
            if (intOf(b, "Seen") != 1) p.Problem(
                "after inject-a's reload inject-b saw " + std::to_string(intOf(b, "Seen")) + ", not 1");

            setOn(a2 ? a2 : a, false);
            setOn(b, false);
            if (!WaitFor(10.0, [&] { return bytes() == original; })) p.Problem(
                "with both off again, StartMove isn't its original bytecode");
            const float after = jumpFromStart();
            OnGameThread([] { player_state::Load(); });
            WaitGrounded();
            if (higher && higherWas) setOn(higher, true);

            char line[240];
            std::snprintf(line, sizeof line,
                          "standing jump: %.0f, heavy by injection %.0f, with Higher Jumps under it %.0f, after inject-a's "
                          "reload %.0f, both off %.0f", normal, heavy, both, reloaded, after);
            s.notes.push_back(line);
            if (normal <= 10.f) p.Problem("the player didn't jump");
            else
            {
                if (std::fabs(heavy - normal) < normal * 0.05f) p.Problem(
                    "the injected local didn't change the jump (" + std::string(line) + ")");
                // The injection back after the reload: the jump is the heavy one, not the normal one. Its exact height varies
                // more than the first heavy jump's (42-58 against 58 in runs), so the check is which of the two it is.
                if (std::fabs(reloaded - heavy) >= std::fabs(reloaded - normal)) p.Problem(
                    "after the reload the jump isn't the injected one (" + std::string(line) + ")");
                if (std::fabs(after - normal) > normal * 0.1f) p.Problem("with both off the jump isn't the normal one");
                if (higher && both < heavy * 1.6f) p.Problem(
                    "Higher Jumps under the injections didn't raise the injected jump");
            }
            End(s);
        }

        // Script injection (step 11), the mechanism: Core.Object.FPctByRange (Value - InMin) / (InMax - InMin) called directly.
        // An injection at its head changes a parameter, one returns early with its own value, two at one place run by priority,
        // and with none left the bytecode is the original again, byte for byte. Then what an injection costs a call, next to a
        // function hook doing the same nothing.
        void TestScriptInjection()
        {
            Step &s = Begin("Mirage script injection");
            Probe p(s);
            namespace inj = mirage::inject;
            std::string why = "not run";
            bool ready = false;
            OnGameThread([&] { ready = inj::Ready(&why); });
            if (!ready)
            {
                p.Problem("injection isn't available: " + why);
                End(s);
                return;
            }
            const char *kFunction = "Core.Object.FPctByRange";
            Classes::UStruct *fn = nullptr;
            const auto bytes = [&]
            {
                std::vector<std::uint8_t> out;
                OnGameThread([&]
                {
                    const auto *data = *reinterpret_cast<std::uint8_t * const*>(&fn->Script);
                    const std::int32_t count = *reinterpret_cast<const std::int32_t *>(
                        reinterpret_cast<const std::uint8_t *>(&fn->Script) + 4);
                    out.assign(data, data + count);
                });
                return out;
            };
            OnGameThread([&]
            {
                fn = mirage::scripts::Find(kFunction);
                // What the Lua milestone works on: its tokens in the log
                if (auto *jumpFn = mirage::scripts::Find("TdGame.TdMove_Jump.StartMove"))
                {
                    UnrealLib::Script sc;
                    std::string e;
                    if (mirage::scripts::Read(jumpFn, sc, &e)) spdlog::info(
                        "Self-test: StartMove:\n{}", mirage::scripts::Dump(sc));
                }
            });
            if (!fn)
            {
                p.Problem(std::string(kFunction) + " wasn't found");
                End(s);
                return;
            }
            const std::vector<std::uint8_t> original = bytes();
            // FPctByRange(v, 0, 10) on any object (it is static): v / 10
            const auto pct = [&](float value)
            {
                float out = -1.f;
                OnGameThread([&]
                {
                    auto *pawn = game::Pawn();
                    if (!pawn) return;
                    mirage::call::Params prm(pawn, "FPctByRange");
                    prm.Set("Value", value);
                    prm.Set("InMin", 0.f);
                    prm.Set("InMax", 10.f);
                    if (mirage::call::Call(pawn, prm)) out = prm.GetFloat("ReturnValue");
                });
                return out;
            };
            const float plainResult = pct(5.f);
            if (std::fabs(plainResult - 0.5f) > 1e-4f) p.Problem(
                "FPctByRange(5, 0, 10) isn't 0.5 before any injection: " + std::to_string(plainResult));

            struct Ctx
            {
                std::vector<int> *order;
                int tag;
            };
            static std::vector<int> order;
            static Ctx high{&order, 1}, low{&order, 2}, early{&order, 3};
            const auto setValue = [](void *user, mirage::hooks::Call &call)
            {
                auto *c = static_cast<Ctx *>(user);
                c->order->push_back(c->tag);
                if (auto v = call.Param("Value")) *reinterpret_cast<float *>(v.address) = 9.f;
            };
            const auto record = [](void *user, mirage::hooks::Call &)
            {
                auto *c = static_cast<Ctx *>(user);
                c->order->push_back(c->tag);
            };
            const auto returnEarly = [](void *user, mirage::hooks::Call &call)
            {
                auto *c = static_cast<Ctx *>(user);
                c->order->push_back(c->tag);
                if (auto r = call.Param("ReturnValue")) *reinterpret_cast<float *>(r.address) = 42.f;
                call.skip = true;
            };

            // 1. Two at the head, by priority: the high one changes Value (5 -> 9), the low one runs after it
            int a = 0, b = 0, c = 0;
            std::string err;
            OnGameThread([&]
            {
                b = inj::Add(kFunction, "head", 0, +record, &low, "self-test", &err);
                a = inj::Add(kFunction, "head", 10, +setValue, &high, "self-test", &err);
            });
            if (!a || !b) p.Problem("injecting at the head: " + err);
            order.clear();
            const float changed = pct(5.f);
            if (std::fabs(changed - 0.9f) > 1e-4f) p.Problem(
                "a parameter changed at the head didn't change the result: " + std::to_string(changed));
            if (order != std::vector<int>{1, 2}) p.Problem("the two injections didn't run by priority (high first)");
            // 2. One that returns early with its own value, before every return
            OnGameThread([&] { c = inj::Add(kFunction, "return", 0, +returnEarly, &early, "self-test", &err); });
            if (!c) p.Problem("injecting before the returns: " + err);
            const float returned = pct(5.f);
            if (std::fabs(returned - 42.f) > 1e-4f) p.Problem(
                "an early return didn't return its value: " + std::to_string(returned));
            // 3. A point that matches nothing is refused and changes nothing
            int none = 0;
            OnGameThread([&]
            {
                none = inj::Add(kFunction, "before:NoSuchFunctionAnywhere", 0, +record, &low, "self-test", &err);
            });
            if (none) p.Problem("a point that matches nothing was accepted");
            // 4. All out: the original, byte for byte
            OnGameThread([&]
            {
                inj::Remove(c);
                inj::Remove(a);
                inj::Remove(b);
            });
            if (bytes() != original) p.Problem("with the injections removed the bytecode isn't the original");
            const float again = pct(5.f);
            if (std::fabs(again - 0.5f) > 1e-4f) p.Problem(
                "with the injections removed FPctByRange isn't 0.5 again: " + std::to_string(again));
            s.notes.push_back("FPctByRange: 2 at the head by priority, an early return, all removed: the original " +
                              std::to_string(original.size()) + " bytes");

            // 5. What a call costs: plain, with an injection that does nothing, with a hook that does nothing
            const auto empty = [](void *, mirage::hooks::Call &)
            {
            };
            const auto timeCalls = [&]
            {
                double best = 1e30;
                for (int round = 0; round < 3; ++round)
                    OnGameThread([&]
                    {
                        auto *pawn = game::Pawn();
                        if (!pawn) return;
                        mirage::call::Params prm(pawn, "FPctByRange");
                        prm.Set("Value", 5.f);
                        prm.Set("InMax", 10.f);
                        const auto t0 = std::chrono::steady_clock::now();
                        for (int i = 0; i < 2000; ++i) mirage::call::Call(pawn, prm);
                        best = std::min(
                            best, std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).
                                  count() / 2000.0);
                    });
                return best;
            };
            const double plain = timeCalls();
            int ci = 0;
            OnGameThread([&] { ci = inj::Add(kFunction, "head", 0, +empty, nullptr, "self-test", &err); });
            const double injected = timeCalls();
            OnGameThread([&] { inj::Remove(ci); });
            const int hi = mirage::hooks::Add(kFunction, mirage::hooks::When::Before, 0, +empty, nullptr, &err);
            const double hooked = timeCalls();
            mirage::hooks::Remove(hi);
            const double injCost = injected - plain, hookCost = hooked - plain;
            char line[200];
            std::snprintf(line, sizeof line, "a call: %.2f us; an empty injection adds %.2f us, an empty hook %.2f us",
                          plain, injCost, hookCost);
            s.notes.push_back(line);
            if (injCost > std::max(2.0 * hookCost, 0.5)) p.Problem(
                std::string("an injection costs more than twice a hook: ") + line);
            if (bytes() != original) p.Problem("after the cost test the bytecode isn't the original");

            // 6. Mod natives: "float(float)" doubles what FPctByRange returns (a script patch wraps its return value in the
            //    native), and "int(bool, byte, object, name)" called at its head receives True, 7, Self and a name
            namespace nat = mirage::natives;
            struct Got
            {
                int calls = 0;
                std::vector<MirageValue> args;
            };
            static Got got;
            got = {};
            const auto twice = [](void *, nat::Call &call)
            {
                call.result.type = MIRAGE_VALUE_FLOAT;
                call.result.f = call.args.empty() ? 0.f : call.args[0].f * 2.f;
            };
            const auto keep = [](void *, nat::Call &call)
            {
                ++got.calls;
                got.args = call.args;
                call.result.type = MIRAGE_VALUE_INT;
                call.result.i = 5;
            };
            std::string nerr;
            const int nTwice = nat::Register("self-test", "twice", "float(float)", +twice, nullptr, &nerr);
            const int nKeep = nat::Register("self-test", "keep", "int(bool, byte, object, name)", +keep, nullptr,
                                            &nerr);
            const int nAgain = nat::Register("self-test", "twice", "float(float)", +twice, nullptr, &nerr);
            if (!nTwice || !nKeep) p.Problem("registering natives: " + nerr);
            else
            {
                if (nAgain != nTwice) p.Problem("registering the same native again gave another index");
                if (nat::Register("self-test", "twice", "int(int)", +twice, nullptr, &nerr)) p.Problem(
                    "a native's signature changed in a session");
                bool applied = false;
                Classes::UObject *pawnSeen = nullptr;
                OnGameThread([&]
                {
                    pawnSeen = game::Pawn();
                    UnrealLib::Script sc;
                    if (!mirage::scripts::Read(fn, sc, &nerr)) return;
                    using UnrealLib::TokenKind;
                    for (const auto st: std::vector<std::uint32_t>(sc.statements))
                    {
                        auto &ret = sc.tokens[st];
                        if (ret.kind != TokenKind::Return || ret.children.empty() || sc.tokens[ret.children[0]].kind ==
                            TokenKind::Nothing) continue;
                        UnrealLib::Token call;
                        call.kind = TokenKind::NativeFunction;
                        call.native_index = static_cast<std::uint16_t>(nTwice);
                        call.children = {ret.children[0]};
                        sc.tokens.push_back(call);
                        sc.tokens[st].children = {static_cast<std::uint32_t>(sc.tokens.size() - 1)};
                        break;
                    }
                    // keep(True, 7, Self, 'FPctByRange') as the first statement
                    const auto add = [&](UnrealLib::Token t)
                    {
                        for (std::size_t op = 0; op < mirage::scripts::Map().kinds.size(); ++op)
                            if (mirage::scripts::Map().kinds[op] == t.kind) t.opcode = static_cast<std::uint8_t>(op);
                        sc.tokens.push_back(t);
                        return static_cast<std::uint32_t>(sc.tokens.size() - 1);
                    };
                    UnrealLib::Token tTrue, tByte, tSelf, tName, tKeep;
                    tTrue.kind = TokenKind::True;
                    tByte.kind = TokenKind::ByteConst;
                    tByte.byte_value = 7;
                    tSelf.kind = TokenKind::Self;
                    tName.kind = TokenKind::NameConst;
                    tName.name.index = fn->Name.Index;
                    tName.name.number = fn->Name.Number;
                    tKeep.kind = TokenKind::NativeFunction;
                    tKeep.native_index = static_cast<std::uint16_t>(nKeep);
                    tKeep.children = {add(tTrue), add(tByte), add(tSelf), add(tName)};
                    sc.statements.insert(sc.statements.begin(), sc.tokens.size());
                    sc.tokens.push_back(tKeep);
                    applied = mirage::scripts::Apply(fn, sc, "self-test", &nerr);
                });
                if (!applied) p.Problem("patching FPctByRange with the natives: " + nerr);
                const float doubled = pct(5.f);
                OnGameThread([&] { mirage::scripts::Restore(fn); });
                if (std::fabs(doubled - 1.f) > 1e-4f) p.Problem(
                    "FPctByRange through the native 'twice' returned " + std::to_string(doubled) + ", not 1");
                if (got.calls != 1 || got.args.size() != 4) p.Problem(
                    "the native 'keep' ran " + std::to_string(got.calls) + " times");
                else
                {
                    const auto &g = got.args;
                    if (g[0].type != MIRAGE_VALUE_BOOL || g[0].i != 1) p.Problem("keep's bool argument isn't True");
                    if (g[1].i != 7) p.Problem("keep's byte argument is " + std::to_string(g[1].i) + ", not 7");
                    if (reinterpret_cast<Classes::UObject *>(g[2].o) != pawnSeen) p.Problem(
                        "keep's object argument isn't Self");
                    if (std::string(g[3].text) != "FPctByRange") p.Problem(
                        std::string("keep's name argument is '") + g[3].text + "'");
                }
                if (bytes() != original) p.Problem("after the natives' patch the bytecode isn't the original");
                s.notes.push_back(
                    "natives " + std::to_string(nTwice) + " and " + std::to_string(nKeep) + ": FPctByRange(5, 0, 10) " +
                    std::to_string(doubled) + " through 'twice', 'keep' got its 4 arguments");
            }
            nat::Release("self-test");
            End(s);
        }

        // Mod natives from Lua (tests/mods/native-lua): its module on, FPctByRange returns through the Lua function (halved);
        // a hot reload keeps the native's index; off, the original
        void TestNativesLua()
        {
            Step &s = Begin("Mirage natives (Lua)");
            Probe p(s);
            Module *m = modules::Find("Native (Lua)");
            if (!m)
            {
                p.Problem("the Native (Lua) module (tests/mods/native-lua) is missing");
                End(s);
                return;
            }
            const auto pct = [&]
            {
                float out = -1.f;
                OnGameThread([&]
                {
                    auto *pawn = game::Pawn();
                    if (!pawn) return;
                    mirage::call::Params prm(pawn, "FPctByRange");
                    prm.Set("Value", 5.f);
                    prm.Set("InMax", 10.f);
                    if (mirage::call::Call(pawn, prm)) out = prm.GetFloat("ReturnValue");
                });
                return out;
            };
            const auto index = [](Module *mod)
            {
                auto *v = mod ? dynamic_cast<ctl::SliderInt *>(mod->FindSetting("Index")) : nullptr;
                return v ? v->Get() : -1;
            };
            const auto setOn = [](Module *mod, bool on)
            {
                OnRenderThread([mod, on] { mod->SetEnabled(on); });
                WaitTicks(10);
            };
            setOn(m, true);
            const float on = pct();
            const int before = index(m);
            std::string reload = "timed out";
            OnGameThread([&] { reload = mirage::mods::Reload("native-lua"); }, 15.0);
            if (!reload.empty()) p.Problem("hot reload of native-lua: " + reload);
            Module *again = modules::Find("Native (Lua)");
            if (again && !again->Enabled()) setOn(again, true);
            WaitTicks(10);
            const float reloaded = pct();
            const int after = index(again);
            setOn(again ? again : m, false);
            const float off = pct();
            char line[200];
            std::snprintf(line, sizeof line,
                          "FPctByRange(5, 0, 10): %.3f through the Lua native %d, %.3f after a reload (native %d), %.3f off",
                          on, before, reloaded, after, off);
            s.notes.push_back(line);
            if (std::fabs(on - 0.25f) > 1e-4f) p.
                    Problem(std::string("the Lua native didn't halve the result: ") + line);
            if (std::fabs(reloaded - 0.25f) > 1e-4f || after != before) p.Problem(
                std::string("after the reload: ") + line);
            if (std::fabs(off - 0.5f) > 1e-4f) p.Problem(std::string("off, FPctByRange isn't the original: ") + line);
            End(s);
        }

        void TestMirageScriptPatch()
        {
            Step &s = Begin("Mirage script patch");
            Probe p(s);
            Module *m = modules::Find("Higher Jumps");
            if (!m)
            {
                p.Problem("the Higher Jumps module (examples/mods/higher-jumps) is missing");
                p.Check(1, true);
                End(s);
                return;
            }
            Classes::UStruct *fn = nullptr;
            OnGameThread([&] { fn = mirage::scripts::Find("TdGame.TdMove_Jump.StartMove"); });
            if (!fn)
            {
                p.Problem("TdGame.TdMove_Jump.StartMove wasn't found");
                p.Check(1, true);
                End(s);
                return;
            }
            const auto patched = [&]
            {
                bool on = false;
                OnGameThread([&] { on = mirage::scripts::Patched(fn); });
                return on;
            };
            const auto set = [&](bool on)
            {
                OnRenderThread([m, on] { m->SetEnabled(on); });
                WaitTicks(10); // The mod patches or restores on its next tick
            };
            const auto jump = [] { return StandingJump(); };

            OnGameThread([] { player_state::Save(); });
            set(false);
            if (patched()) p.Problem("off: the function is still patched");
            const float before = jump();
            set(true);
            if (!patched()) p.Problem("on: the function wasn't patched (the mod's log says why)");
            const float on = jump();
            set(false);
            if (patched()) p.Problem("off again: the function is still patched");
            const float after = jump();
            OnGameThread([] { player_state::Load(); });
            WaitGrounded();

            char line[200];
            std::snprintf(line, sizeof line,
                          "standing jump: %.0f units high, %.0f with the patch (x%.2f), %.0f after it",
                          before, on, before > 0 ? on / before : 0.0, after);
            s.notes.push_back(line);
            if (before <= 10.f) p.Problem("the player didn't jump (" + std::to_string(before) + " units)");
            else
            {
                if (on < before * 1.6f) p.Problem(
                    "with the patch the jump isn't higher enough: " + std::to_string(on) + " vs " + std::to_string(
                        before));
                if (std::abs(after - before) > before * 0.15f)
                    p.Problem(
                        "after the patch the jump is " + std::to_string(after) + ", not the " + std::to_string(before) +
                        " of before");
            }
            set(true); // As the player would have it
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
#endif

        void TestModule(Module &m)
        {
            Step &s = Begin("module " + m.Tab() + "/" + m.Name());
            // Its column drawn open, however the player left it (a collapsed column draws none of its panels)
            gui::OpenColumnForTest(m.Tab().c_str());
            struct CloseColumn
            {
                ~CloseColumn() { gui::OpenColumnForTest(""); }
            } closeColumn;
            const unsigned n = g_options.ticks;
            Probe p(s);
            const bool drawsHud = kDrawsHud.count(m.Name()) != 0;
            unsigned hudBefore = 0;
            std::string listsBefore;
            // While a HUD is measured, the other HUDs whose text changes as the game runs (Game Status counts ticks, events and
            // health, Collision View the volumes the player is in) are off: they made "still draws after switching off" fail
            // with nothing left of the module's own
            std::vector<Module *> quieted;
            if (drawsHud)
            {
                std::set<std::string> noisy(kDrawsHud.begin(), kDrawsHud.end());
                noisy.insert({
                    "Game Status", "Info Lines", "Tool Overlay", "Collision View", "Hello (C#)"
                }); // Hello (C#): the speed
                for (const std::string &name: noisy)
                    if (Module *other = modules::Find(name); other && other != &m && other->Enabled()) quieted.
                            push_back(other);
                OnRenderThread([&quieted] { for (Module *q: quieted) q->SetEnabled(false); });
            }
            if (drawsHud)
            {
                OnRenderThread([&m] { if (m.Enabled()) m.SetEnabled(false); });
                hudBefore = HudVertices();
                listsBefore = hooks::MenuDrawLists();
                OnRenderThread([] { gui::visible = true; });
            }
            const auto runsBefore = [&]
            {
                const auto e = sched::Snapshot();
                const auto *v = FindEntry(e, m.Name());
                return v ? v->runs : 0;
            }();
#if MIRAGE_GAME
            const Expectation expect = ExpectationFor(m);
            // Main Menu loads a level; Restart Checkpoint respawns the player (a new pawn, usually without a level load)
            const bool loadsLevel = m.Name() == "Main Menu";
            const bool respawns = m.Name() == "Restart Checkpoint";
            const int loadsBefore = g_loadsFinished.load();
            game::ObjectId pawnBefore{}; // By identity: the new pawn can get the old one's memory
            if (respawns) OnGameThread([&] { pawnBefore = game::IdOf(game::Pawn()); });
            if (expect.setup) OnGameThread(expect.setup);
#endif

            if (m.IsAction())
            {
                OnRenderThread([&m]
                {
                    m.expanded = true;
                    m.Toggle();
                });
            } else
            {
                bool switchedOn = false;
                // Read right away: one-shot tools (Kickglitch, ...) may fire and switch off next tick
                OnRenderThread([&m, &switchedOn]
                {
                    m.expanded = true;
                    if (m.Enabled()) m.SetEnabled(false); // On by default: test switching it on too
                    m.SetEnabled(true);
                    switchedOn = m.Enabled();
                });
                if (!switchedOn) p.Problem("did not switch on");
            }
            WaitTicks(n);
#if MIRAGE_GAME
            if (expect.whileOn && !loadsLevel)
                if (const std::string problem = Verify(expect.whileOn); !problem.empty()) p.Problem(problem);
#endif

            // Every control that can be bound to a key, pressed once per slot (what a key press does)
            OnRenderThread([&m]
            {
                for (ctl::Setting *st: m.Settings())
                {
                    if (kNoPress.count(st->Name())) continue;
                    for (int slot = 0; slot < 2; ++slot)
                        if (st->BindLabel(slot)) st->Press(slot);
                }
            });
            WaitTicks(std::max(2u, n / 2));

            OnRenderThread([] { gui::visible = false; }); // HUD-only drawing (some modules draw differently)
            WaitTicks(std::max(3u, n / 2));
            if (drawsHud)
            {
                const unsigned hudOn = hooks::MenuVertices();
                if (hudOn <= hudBefore)
                    p.Problem("draws nothing with the menu closed (" + std::to_string(hudOn) + " vertices, " +
                              std::to_string(hudBefore) + " before it was on)");
                else s.notes.push_back("draws " + std::to_string(hudOn - hudBefore) + " vertices with the menu closed");
            }
            OnRenderThread([] { gui::visible = true; });
            WaitTicks(2);

#if MIRAGE_GAME
            // Actions may start a level load (Restart Checkpoint, Main Menu): wait for it before judging the game thread
            if (loadsLevel) WaitFor(30.0, [&] { return g_loadsFinished.load() > loadsBefore; });
            if (game::IsLoading() || g_loadsFinished.load() > loadsBefore) SettleAfterLoad(120.0);
            if (loadsLevel && g_loadsFinished.load() <= loadsBefore) p.Problem("no level load happened");
            if (respawns)
            {
                game::ObjectId pawnAfter{};
                WaitFor(30.0, [&]
                {
                    OnGameThread([&] { pawnAfter = game::IdOf(game::Pawn()); }, 1.0);
                    return pawnAfter.address && (!(pawnAfter == pawnBefore) || g_loadsFinished.load() > loadsBefore);
                });
                if (!pawnAfter.address) p.Problem("no player 30 s after restarting");
                else if (pawnAfter == pawnBefore && g_loadsFinished.load() <= loadsBefore) p.Problem(
                    "the player was not respawned");
            }
#endif

            const auto entries = sched::Snapshot();
            if (const auto *e = FindEntry(entries, m.Name()))
            {
                if (e->state == sched::State::Failed) p.Problem("the scheduler marked it failed (its OnTick threw)");
                if (!m.IsAction() && m.Enabled())
                    s.notes.push_back("OnTick ran " + std::to_string(e->runs - runsBefore) + " times, avg " +
                                      std::to_string(e->avgUs) + " us; OnRender avg " + std::to_string(e->renderAvgUs) +
                                      " us");
            }

            if (!m.IsAction())
            {
                OnRenderThread([&m] { m.SetEnabled(false); });
                if (m.Enabled()) p.Problem("did not switch off");
            }
            if (drawsHud)
            {
                const unsigned hudOff = HudVertices();
                if (hudOff > hudBefore)
                {
                    // Who else is on and draws: the usual cause is another HUD whose text changed meanwhile
                    std::string drawing;
                    for (const auto &e: sched::Snapshot())
                        if (e.renderAvgUs > 0.f)
                            if (Module *other = modules::Find(e.name); other && other != &m && other->Enabled())
                                drawing += (drawing.empty() ? "" : ", ") + e.name;
                    p.Problem("still draws after switching off (" + std::to_string(hudOff) + " vertices, " +
                              std::to_string(hudBefore) + " before it was on; now: " + hooks::MenuDrawLists() +
                              "; before: " + listsBefore + "; also on and drawing: " + (drawing.empty()
                                  ? "none"
                                  : drawing) + ")");
                }
                OnRenderThread([] { gui::visible = true; });
                OnRenderThread([&quieted] { for (Module *q: quieted) q->SetEnabled(true); });
            }
            OnRenderThread([&m] { m.expanded = false; });
            WaitTicks(3); // OnDisable hands its cleanup to the next tick
#if MIRAGE_GAME
            if (expect.afterOff)
                if (const std::string problem = Verify(expect.afterOff); !problem.empty()) p.Problem(
                    "after off: " + problem);
#endif
            p.Check(n, !m.IsAction());
            End(s);
        }

        void TestAllOn(const std::vector<Module *> &mods)
        {
            Step &s = Begin("all modules on");
            Probe p(s);
            OnRenderThread([&]
            {
                for (Module *m: mods) if (!m->IsAction()) m->SetEnabled(true); // Groups switch each other off
            });
            WaitTicks(g_options.ticks * 3);
            OnRenderThread([] { gui::visible = false; });
            WaitTicks(g_options.ticks);
            OnRenderThread([] { gui::visible = true; });
            for (const auto &e: sched::Snapshot())
                if (e.state == sched::State::Failed) p.Problem(e.name + ": the scheduler marked it failed");
            OnRenderThread([&] { for (Module *m: mods) if (!m->IsAction()) m->SetEnabled(false); });
            WaitTicks(3);
            p.Check(g_options.ticks * 4, true);
            End(s);
        }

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
                {"Mirage Field Lab", &TestFieldLab, false},
                {"Mirage mesh replacement", &TestMeshReplacement, false},
                // Opt-in: fails until every point gets reach specs (step 28)
                {"Mirage arms", &TestArms, false},
                {"Mirage options menu", &TestOptionsMenu, false},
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
