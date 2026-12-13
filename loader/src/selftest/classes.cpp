#include "selftest/harness.h"

#if MIRAGE_GAME
#include "core/clock.h"
#include "core/setting.h"
#include "game/object_query.h"
#include "game/uobject.h"
#include "paths.h"
#include "runtime/classes.h"
#include "runtime/content/class_source.h"
#include "runtime/content/packages.h"
#include "runtime/engine/call.h"
#include "runtime/engine/reflect.h"
#include "runtime/mods/mod_game.h"
#include "runtime/mods/mods.h"
#include "runtime/world/layers.h"
#include "util/float_util.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace selftest::detail
{
    namespace
    {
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
    } // namespace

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
} // namespace selftest::detail
#endif
