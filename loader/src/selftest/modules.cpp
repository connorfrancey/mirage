#include "selftest/harness.h"
#include "core/devmode.h"
#include "core/input/keys.h"
#include "core/module.h"
#include "core/scheduler.h"
#include "core/setting.h"
#include "gui.h"
#include "hooks.h"
#include "paths.h"
#include "util/glz_compat.h"
#include "walkthrough.h"

#if MIRAGE_GAME
#include "game/game.h"
#include "game/player_state.h"
#include "game/uobject.h"
#include "runtime/mods/mod_game.h"
#include "runtime/mods/mods.h"
#if MIRAGE_FEATURE_MOD_MANAGER
#include "features/misc/mod_manager.h"
#endif
#if MIRAGE_FEATURE_SCRIPT_EDITOR
#include "features/misc/script_editor.h"
#endif
#endif

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <set>
#include <string>
#include <vector>

namespace selftest::detail
{
    namespace
    {
        using jc::json;

        // Buttons that would open windows on the desktop, delete files or run for minutes: never pressed
        const std::set<std::string> kNoPress = {
            "Open log file", "Open themes folder", "Open save states folder",
            "Clear saved state"
        }; // Load State is tested next and needs it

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
    } // namespace

    bool Selected(const Module &m)
    {
        // The developer tools themselves: switching them would close the Test window (or developer mode) under the run
        if (m.Name() == devmode::kModuleName || m.Name() == "Test") return false;
        if (!g_options.only.empty() && !g_options.only.count(m.Name())) return false;
        return !g_options.skip.count(m.Name());
    }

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

    // The first-run walkthrough (walkthrough.cpp): every note this build has is drawn beside its own part of the menu
    // (the search box, the categories, a module's row), not the menu window standing in for a part it could not find,
    // and Continue on the last note finishes it. Puts back the menu's visibility and whether the player had finished it.
    void TestWalkthrough()
    {
        Step &s = Begin("Mirage walkthrough");
        Probe p(s);
        bool wasVisible = true, wasDone = true;
        int steps = 0;
        OnRenderThread([&]
        {
            wasVisible = gui::visible;
            wasDone = walkthrough::Done();
            gui::visible = true;
            walkthrough::Start(true);
            steps = walkthrough::Steps();
        });
        if (steps < 5) p.Problem(fmt::format("{} notes; the menu's own five are always there", steps));
        for (int i = 0; i < steps && !g_aborted; ++i)
        {
            int at = -1;
            bool onPart = false;
            WaitFor(3.0, [&]
            {
                OnRenderThread([&] { at = walkthrough::Step(); onPart = walkthrough::OnItsPart(); });
                return at == i && onPart;
            });
            if (at != i) p.Problem(fmt::format("note {}: the walkthrough is at {}", i + 1, at));
            else if (!onPart) p.Problem(fmt::format("note {} of {}: its part of the menu was not drawn", i + 1, steps));
            OnRenderThread([] { walkthrough::Continue(); });
        }
        bool done = false;
        OnRenderThread([&] { done = walkthrough::Done() && walkthrough::Step() == -1; });
        if (!done) p.Problem("Continue on the last note did not finish the walkthrough");
        s.notes.push_back(fmt::format("{} notes", steps));
        OnRenderThread([&]
        {
            walkthrough::SetDone(wasDone);
            gui::visible = wasVisible;
        });
        p.Check(1, true);
        End(s);
    }
} // namespace selftest::detail
