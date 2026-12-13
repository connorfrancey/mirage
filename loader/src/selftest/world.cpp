#include "selftest/harness.h"

#if MIRAGE_GAME
#include "core/setting.h"
#include "game/levels.h"
#include "game/object_cache.h"
#include "game/object_query.h"
#include "game/object_ref.h"
#include "game/uobject.h"
#include "paths.h"
#include "runtime/changes.h"
#include "runtime/engine/call.h"
#include "runtime/engine/engine_calls.h"
#include "runtime/engine/reflect.h"
#include "runtime/mods/mod_game.h"
#include "runtime/mods/mod_internal.h"
#include "runtime/mods/mod_world.h"
#include "runtime/mods/mods.h"
#include "runtime/world/layers.h"
#include "runtime/world/maps.h"
#include "runtime/world/navigation.h"
#include "runtime/world/physics.h"
#include "runtime/world/routes.h"
#include "runtime/world/world_events.h"
#include "util/float_util.h"
#include "util/glz_compat.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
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
    namespace
    {
        using jc::json;

        json CollisionShared(const char *key)
        {
            std::string v(1 << 16, '\0');
            const uint32_t n = mirage::mods::game_api::ShareGet("mirage-collision", key, v.data(),
                                                                static_cast<uint32_t>(v.size()));
            v.resize(std::min<std::size_t>(n, v.size() - 1));
            const json j = jc::parse(v);
            return j.is_object() ? j : jc::new_object();
        }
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

        std::string TriggersShared(const char *key)
        {
            char v[256]{};
            mirage::mods::game_api::ShareGet("triggers-lua", key, v, sizeof v);
            return v;
        }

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

        std::string WorldShared(const char *key)
        {
            char v[256]{};
            mirage::mods::game_api::ShareGet("world-access", key, v, sizeof v);
            return v;
        }

        float WorldSharedNum(const char *key) { return util::ParseFloatOr(WorldShared(key), -1.f); }

        float ChangesShared(const char *key)
        {
            char v[64]{};
            mirage::mods::game_api::ShareGet("changes-lua", key, v, sizeof v);
            return util::ParseFloatOr(v, -1.f);
        }
    } // namespace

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
} // namespace selftest::detail
#endif
