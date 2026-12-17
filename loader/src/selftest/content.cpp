#include "selftest/harness.h"

#if MIRAGE_GAME
#include "core/setting.h"
#include "game/levels.h"
#include "game/object_cache.h"
#include "game/object_query.h"
#include "game/uobject.h"
#include "paths.h"
#include "render/postfx.h"
#include "render/texture_upload.h"
#include "runtime/classes.h"
#include "runtime/content/file_redirect.h"
#include "runtime/content/model_files.h"
#include "runtime/content/models.h"
#include "runtime/content/packages.h"
#include "runtime/content/resource_pack.h"
#include "runtime/content/resource_packs.h"
#include "runtime/content/texture_overlays.h"
#include "runtime/engine/call.h"
#include "runtime/engine/reflect.h"
#include "runtime/mods/mod_game.h"
#include "runtime/mods/mods.h"
#include "runtime/world/layers.h"
#include "runtime/world/material_layers.h"
#include "runtime/world/physics.h"
#include "util/float_util.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <thread>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace selftest::detail
{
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

    // The player's view turned to `yaw` (level), waited for until the camera renders it, then a few frames more; put back
    // where it was when this goes out of scope
    struct ViewTurn
    {
        int yawWas = 0, pitchWas = 0;

        explicit ViewTurn(int yaw)
        {
            const int want = yaw & 0xFFFF;
            OnGameThread([&]
            {
                if (auto *pc = game::Controller())
                {
                    yawWas = pc->Rotation.Yaw;
                    pitchWas = pc->Rotation.Pitch;
                    pc->Rotation.Yaw = want;
                    pc->Rotation.Pitch = 0;
                }
            });
            // The camera turns over a few frames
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
        }

        ~ViewTurn()
        {
            OnGameThread([&]
            {
                if (auto *pc = game::Controller())
                {
                    pc->Rotation.Yaw = yawWas;
                    pc->Rotation.Pitch = pitchWas;
                }
            });
        }
    };

    // The drawn frame's colour (0x00RRGGBB) at (x, y), fractions of the frame; 0 if no probe came back
    std::uint32_t ProbePixel(float x, float y)
    {
        std::uint32_t argb = 0;
        postfx::Probe(x, y);
        WaitFor(3.0, [&] { return postfx::ProbeResult(&argb); });
        return argb;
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
            const ViewTurn turn((yaw - 16384) & 0xFFFF);
            centre = ProbePixel(0.5f, 0.6f); // Below the middle: the game's reticle dot is in it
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

    // Step 51's materials at runtime, from Lua (profile-lua, through the console): model-test's crate (blue inside a white
    // border) is placed at the player's left by a level layer; the mod makes a MaterialInstanceConstant of the crate's own
    // material (mirage.material), points its diffuse at the engine's white texture (mirage.call SetTextureParameterValue)
    // and puts it on the crate in a transaction (mirage.set_material). Facing the crate, the view turns from blue toward
    // white (the level's light is dim and bluish). mirage.revert puts the crate's own material back: the view is blue again.
    // Then the mod's own image (textures/red.png) through mirage.texture, built into a texture package on a worker, as
    // another instance's diffuse: the view turns red, and revert brings the blue back.
    void TestMaterials()
    {
        Step &s = Begin("Mirage materials");
        Probe p(s);
        WaitPlayerReady(10.0);
        mirage::layers::EditActor crate;
        crate.name = "MaterialCrate";
        crate.cls = "Engine.DynamicSMActor_Spawnable";
        crate.scale = 2.f;
        crate.mesh = "model-test:models/crate.obj";
        std::string map, error;
        int yaw = 0;
        OnGameThread([&]
        {
            map = mirage::layers::CurrentMap();
            if (auto *pawn = game::Pawn())
            {
                yaw = pawn->Rotation.Yaw & 0xFFFF;
                const float rad = static_cast<float>(yaw) * 6.2831853f / 65536.f;
                crate.location[0] = pawn->Location.X + std::sin(rad) * 300.f; // A quarter turn left
                crate.location[1] = pawn->Location.Y - std::cos(rad) * 300.f;
                crate.location[2] = pawn->Location.Z + pawn->BaseEyeHeight;
            }
            mirage::layers::Write("profile-lua", {crate}, &error);
        });
        // The crate's mesh component (game thread; nullptr until its mesh is there), and the name of its material now
        // (GetMaterial of element 0)
        const auto crateMesh = [&]() -> Classes::UObject *
        {
            auto *a = mirage::layers::Find("profile-lua", crate.name);
            if (!a || !a->IsA(Classes::ADynamicSMActor::StaticClass())) return nullptr;
            auto *c = static_cast<Classes::ADynamicSMActor *>(a)->StaticMeshComponent;
            return c && c->StaticMesh ? c : nullptr;
        };
        Classes::UObject *component = nullptr;
        std::string fullName;
        const auto material = [&]
        {
            std::string name;
            OnGameThread([&]
            {
                Classes::UObject *c = crateMesh();
                if (!c) return;
                mirage::call::Params get(c, "GetMaterial");
                get.Set("ElementIndex", std::int32_t{0});
                Classes::UObject *m = nullptr;
                if (get.Valid() && mirage::call::Call(c, get) && get.GetRaw("ReturnValue", &m, sizeof m) && m)
                    name = m->GetName();
            });
            return name;
        };
        WaitFor(60.0, [&]
        {
            OnGameThread([&]
            {
                component = crateMesh();
                if (component) fullName = component->GetFullName();
            });
            return component != nullptr;
        });
        if (!component)
            p.Problem("the crate didn't come into play: " + (error.empty() ? std::string("the log says why") : error));
        else
        {
            const auto colour = [](std::uint32_t c)
            {
                return fmt::format("{} {} {}", (c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF);
            };
            const auto blue = [](std::uint32_t c)
            {
                const int r = (c >> 16) & 0xFF, g = (c >> 8) & 0xFF, b = c & 0xFF;
                return b > r + 40 && b > g + 20;
            };
            // The crate's own diffuse is blue; the white texture under the level's dim, bluish light still draws bluish,
            // but red and green come up: blue over red falls to under half, and red and green are 10 brighter
            const auto whiter = [](std::uint32_t was, std::uint32_t now)
            {
                const int r0 = (was >> 16) & 0xFF, g0 = (was >> 8) & 0xFF, b0 = was & 0xFF;
                const int r = (now >> 16) & 0xFF, g = (now >> 8) & 0xFF, b = now & 0xFF;
                return b * std::max(r0, 1) * 2 < b0 * std::max(r, 1) && r >= r0 + 10 && g >= g0 + 10;
            };
            const auto same = [](std::uint32_t a, std::uint32_t b)
            {
                for (int shift: {16, 8, 0})
                    if (std::abs(static_cast<int>((a >> shift) & 0xFF) - static_cast<int>((b >> shift) & 0xFF)) > 8)
                        return false;
                return true;
            };
            const auto eval = [](const std::string &code)
            {
                mirage::mods::EvalResult r;
                OnGameThread([&] { r = mirage::mods::Eval("profile-lua", code); });
                return r;
            };
            const ViewTurn turn((yaw - 16384) & 0xFFFF);
            const std::string own = material();
            const std::uint32_t before = ProbePixel(0.5f, 0.6f); // Below the middle: the game's reticle dot is in it
            const mirage::mods::EvalResult made = eval(fmt::format(R"(
                local c = mirage.find("{1}")
                local mic = mirage.material(mirage.call(c, "GetMaterial", {{ ElementIndex = 0 }}))
                if not mic then return "no instance" end
                local white = mirage.find("Texture2D EngineResources.WhiteSquareTexture")
                mirage.call(mic, "SetTextureParameterValue", {{ ParameterName = "{0}", Value = white }})
                print("white texture " .. tostring(white) .. ", the instance's {0}: " .. tostring(mic.TextureParameterValues[1] and mic.TextureParameterValues[1].ParameterValue))
                local ok
                selftest_material = mirage.transaction("selftest material", function() ok = mirage.set_material(c, 0, mic) end)
                return ok and "assigned" or "not assigned")", mirage::models::kTexturedParameter, fullName));
            WaitTicks(3);
            const std::string assigned = material();
            const std::uint32_t during = ProbePixel(0.5f, 0.6f);
            const mirage::mods::EvalResult reverted = eval("return mirage.revert(selftest_material)");
            WaitTicks(3);
            const std::string back = material();
            const std::uint32_t after = ProbePixel(0.5f, 0.6f);
            s.notes.push_back(fmt::format(
                "the crate's material '{}', the view {}; the mod's instance: {} ({}), material '{}', the view {}; "
                "reverted ({} put back): material '{}', the view {}", own, colour(before),
                made.ok ? made.value : made.error, made.printed, assigned, colour(during),
                reverted.ok ? reverted.value : reverted.error, back, colour(after)));
            if (!blue(before)) p.Problem("the crate in view isn't blue before the mod's material: " + colour(before));
            if (!made.ok || made.value != "assigned")
                p.Problem("the mod's material wasn't assigned: " + (made.ok ? made.value : made.error));
            else
            {
                if (assigned == own || assigned.find("MaterialInstanceConstant") == std::string::npos)
                    p.Problem("the crate's material is '" + assigned + "', not the mod's new instance");
                if (!whiter(before, during))
                    p.Problem("the crate in view didn't turn from its blue toward white with the mod's material: " +
                              colour(before) + " to " + colour(during));
            }
            if (back != own) p.Problem("after revert the crate's material is '" + back + "', not its own '" + own + "'");
            if (!blue(after) || !same(before, after))
                p.Problem("the crate in view isn't its blue again after revert: " + colour(after) + ", was " +
                          colour(before));

            // The mod's own image (tests/mods/profile-lua/textures/red.png, solid red) as the instance's diffuse:
            // mirage.texture builds it on a worker ("pending" until then), and the crate in view turns red
            std::string texture;
            const bool built = WaitFor(60.0, [&]
            {
                const mirage::mods::EvalResult r = eval(R"(
                    local t, state = mirage.texture("textures/red.png")
                    return t and tostring(t) or (state or "failed"))");
                texture = r.ok ? r.value : r.error;
                return texture != "pending";
            });
            const mirage::mods::EvalResult red = eval(fmt::format(R"(
                local c = mirage.find("{1}")
                local mic = mirage.material(mirage.call(c, "GetMaterial", {{ ElementIndex = 0 }}))
                local tex = mirage.texture("textures/red.png")
                if not (mic and tex) then return "no instance or texture" end
                mirage.call(mic, "SetTextureParameterValue", {{ ParameterName = "{0}", Value = tex }})
                local ok
                selftest_texture = mirage.transaction("selftest texture", function() ok = mirage.set_material(c, 0, mic) end)
                return ok and "assigned" or "not assigned")", mirage::models::kTexturedParameter, fullName));
            WaitTicks(3);
            const std::uint32_t reddened = ProbePixel(0.5f, 0.6f);
            const mirage::mods::EvalResult undone = eval("return mirage.revert(selftest_texture)");
            WaitTicks(3);
            const std::uint32_t blueAgain = ProbePixel(0.5f, 0.6f);
            s.notes.push_back(fmt::format("the mod's texture: {}; its instance {}, the view {}; reverted ({}), the view {}",
                                          texture, red.ok ? red.value : red.error, colour(reddened),
                                          undone.ok ? undone.value : undone.error, colour(blueAgain)));
            const int rr = (reddened >> 16) & 0xFF, rb = reddened & 0xFF;
            if (!built || texture == "failed" || texture == "nil")
                p.Problem("the mod's image didn't become a texture: " + texture + " (the log says why)");
            else if (!red.ok || red.value != "assigned")
                p.Problem("the mod's textured material wasn't assigned: " + (red.ok ? red.value : red.error));
            else if (!(rr > rb + 10 && rr >= ((before >> 16) & 0xFF) + 10))
                p.Problem("the crate in view didn't turn red with the mod's texture: " + colour(reddened));
            if (!same(before, blueAgain))
                p.Problem("the crate in view isn't its blue again after the texture's revert: " + colour(blueAgain));

            // A colour the mod sets as it likes: an instance of the engine's unlit colour material
            // (EngineMaterials.LevelColorationUnlitMaterial, its vector parameter "Color"), set red, then green from Lua;
            // the view follows it, and revert brings the blue back
            const mirage::mods::EvalResult tinted = eval(fmt::format(R"(
                local c = mirage.find("{0}")
                selftest_tint = mirage.material(mirage.find("Material EngineMaterials.LevelColorationUnlitMaterial"))
                if not selftest_tint then return "no instance" end
                mirage.call(selftest_tint, "SetVectorParameterValue", {{ ParameterName = "Color", Value = {{ R = 1, G = 0, B = 0, A = 1 }} }})
                local ok
                selftest_colour = mirage.transaction("selftest colour", function() ok = mirage.set_material(c, 0, selftest_tint) end)
                return ok and "assigned" or "not assigned")", fullName));
            WaitTicks(3);
            const std::uint32_t asRed = ProbePixel(0.5f, 0.6f);
            const mirage::mods::EvalResult green = eval(R"(
                mirage.call(selftest_tint, "SetVectorParameterValue", { ParameterName = "Color", Value = { R = 0, G = 1, B = 0, A = 1 } })
                return "set")");
            WaitTicks(3);
            const std::uint32_t asGreen = ProbePixel(0.5f, 0.6f);
            const mirage::mods::EvalResult uncoloured = eval("return mirage.revert(selftest_colour)");
            WaitTicks(3);
            const std::uint32_t blueAfterColour = ProbePixel(0.5f, 0.6f);
            s.notes.push_back(fmt::format(
                "the colour material: {}, set red the view {}, set green ({}) the view {}; reverted ({}), the view {}",
                tinted.ok ? tinted.value : tinted.error, colour(asRed), green.ok ? green.value : green.error,
                colour(asGreen), uncoloured.ok ? uncoloured.value : uncoloured.error, colour(blueAfterColour)));
            const auto dominant = [](std::uint32_t c, int shift)
            {
                const int v = (c >> shift) & 0xFF;
                for (int other: {16, 8, 0})
                    if (other != shift && v < static_cast<int>((c >> other) & 0xFF) + 60) return false;
                return true;
            };
            if (!tinted.ok || tinted.value != "assigned")
                p.Problem("the colour material wasn't assigned: " + (tinted.ok ? tinted.value : tinted.error));
            else
            {
                if (!dominant(asRed, 16)) p.Problem("the crate in view isn't red with Color red: " + colour(asRed));
                if (!dominant(asGreen, 8)) p.Problem("the crate in view didn't follow Color to green: " + colour(asGreen));
            }
            if (!same(before, blueAfterColour))
                p.Problem("the crate in view isn't its blue again after the colour's revert: " + colour(blueAfterColour));

            // A render target of the mod's as the diffuse: green while nothing draws into it, then a scene capture
            // (mirage.scene_capture at the player's eye, looking ahead) draws the level into it and the view leaves the
            // green. Two 2048x2048 targets more pass the mod's 32 MiB: the second is refused.
            float eye[3]{};
            OnGameThread([&]
            {
                if (auto *pawn = game::Pawn())
                {
                    eye[0] = pawn->Location.X;
                    eye[1] = pawn->Location.Y;
                    eye[2] = pawn->Location.Z + pawn->BaseEyeHeight;
                }
            });
            const mirage::mods::EvalResult targeted = eval(fmt::format(R"(
                selftest_rt = mirage.render_target(256, 256, {{ 0, 1, 0, 1 }})
                if not selftest_rt then return "no render target" end
                local c = mirage.find("{1}")
                local mic = mirage.material(mirage.call(c, "GetMaterial", {{ ElementIndex = 0 }}))
                mirage.call(mic, "SetTextureParameterValue", {{ ParameterName = "{0}", Value = selftest_rt }})
                local ok
                selftest_target = mirage.transaction("selftest render target", function() ok = mirage.set_material(c, 0, mic) end)
                return ok and "assigned" or "not assigned")", mirage::models::kTexturedParameter, fullName));
            WaitTicks(5);
            const std::uint32_t asTarget = ProbePixel(0.5f, 0.6f);
            // Pixels the mod writes: solid red over the green, uploaded at the next frame
            const unsigned uploadsBefore = mirage::texture_upload::Counts().uploaded;
            const mirage::mods::EvalResult painted = eval(R"(
                return mirage.set_pixels(selftest_rt, 256, 256, string.rep("\0\0\255\255", 256 * 256)) and "written" or "refused")");
            WaitTicks(5);
            const std::uint32_t asPixels = ProbePixel(0.5f, 0.6f);
            // And again, blue: the texture follows each write
            const mirage::mods::EvalResult repainted = eval(R"(
                return mirage.set_pixels(selftest_rt, 256, 256, string.rep("\255\0\0\255", 256 * 256)) and "written" or "refused")");
            WaitTicks(5);
            const std::uint32_t asBlue = ProbePixel(0.5f, 0.6f);
            const mirage::texture_upload::Stats uploads = mirage::texture_upload::Counts();
            const mirage::mods::EvalResult captured = eval(fmt::format(R"(
                selftest_capture = mirage.transaction("selftest capture", function()
                    selftest_camera = mirage.scene_capture(selftest_rt, {{ {0}, {1}, {2} }}, {{ pitch = 0, yaw = {3}, roll = 0 }}, 90)
                end)
                return selftest_camera and "capturing" or "no camera")", eye[0], eye[1], eye[2], yaw));
            WaitTicks(10);
            const std::uint32_t asCapture = ProbePixel(0.5f, 0.6f);
            const mirage::mods::EvalResult budget = eval(R"(
                local a = mirage.render_target(2048, 2048)
                local b = mirage.render_target(2048, 2048)
                if a then mirage.release(a) end
                if b then mirage.release(b) end
                return (a and "first made" or "first refused") .. ", " .. (b and "second made" or "second refused"))");
            const mirage::mods::EvalResult untargeted = eval(R"(
                mirage.revert(selftest_target)
                mirage.revert(selftest_capture)
                mirage.release(selftest_rt)
                return "reverted")");
            WaitTicks(3);
            s.notes.push_back(fmt::format(
                "the mod's render target: {}, the view {}; its pixels {} ({} uploaded, {} failed), the view {}, then "
                "blue ({}) {}; {}, the view {}; budget: {}; {}",
                targeted.ok ? targeted.value : targeted.error, colour(asTarget),
                painted.ok ? painted.value : painted.error, uploads.uploaded - uploadsBefore, uploads.failed,
                colour(asPixels), repainted.ok ? repainted.value : repainted.error, colour(asBlue),
                captured.ok ? captured.value : captured.error, colour(asCapture), budget.ok ? budget.value : budget.error,
                untargeted.ok ? untargeted.value : untargeted.error));
            const auto differs = [](std::uint32_t a, std::uint32_t b)
            {
                for (int shift: {16, 8, 0})
                    if (std::abs(static_cast<int>((a >> shift) & 0xFF) - static_cast<int>((b >> shift) & 0xFF)) > 20)
                        return true;
                return false;
            };
            const int tr = (asTarget >> 16) & 0xFF, tg = (asTarget >> 8) & 0xFF, tb = asTarget & 0xFF;
            if (!targeted.ok || targeted.value != "assigned")
                p.Problem("the render target material wasn't assigned: " + (targeted.ok ? targeted.value : targeted.error));
            else
            {
                if (!(tg > tr + 10 && tg > tb))
                    p.Problem("the crate in view isn't green with the render target's clear colour: " + colour(asTarget));
                const int pr = (asPixels >> 16) & 0xFF, pg = (asPixels >> 8) & 0xFF, pb = asPixels & 0xFF;
                if (!painted.ok || painted.value != "written" || uploads.uploaded == uploadsBefore)
                    p.Problem("the mod's pixels weren't uploaded: " + (painted.ok ? painted.value : painted.error));
                else if (!(pr > pg + 10 && pr > pb))
                    p.Problem("the crate in view didn't turn red with the mod's pixels: " + colour(asPixels));
                else if (!(static_cast<int>(asBlue & 0xFF) > static_cast<int>((asBlue >> 16) & 0xFF) + 20))
                    p.Problem("the crate in view didn't follow the mod's second write to blue: " + colour(asBlue));
                if (!captured.ok || captured.value != "capturing")
                    p.Problem("the scene capture wasn't made: " + (captured.ok ? captured.value : captured.error));
                else if (!differs(asBlue, asCapture))
                    p.Problem("the crate in view didn't change once the capture drew into the target: " +
                              colour(asBlue) + " to " + colour(asCapture));
            }
            if (!budget.ok || budget.value != "first made, second refused")
                p.Problem("the render target budget: " + (budget.ok ? budget.value : budget.error) +
                          " (expected the first 2048x2048 made, the second refused)");

            // Step 52: a material of the mod's own (material_new): magenta, its red pulsing with time (Time -> Sine,
            // + (1, 1, 1), times the colour, on Emissive, unlit; this engine pads a scalar meeting a vector with zeros, so
            // the sine reaches red only), its shaders compiled by the engine. On the crate the view is magenta and its red
            // changes from one moment to the next. Made again, the engine's shader cache has it (the Id comes from the graph),
            // so nothing compiles; a graph with a node missing its inputs, or an unknown class, gives nil.
            const std::string graph = R"(
                [nodes.time]
                class = "MaterialExpressionTime"
                [nodes.wave]
                class = "MaterialExpressionSine"
                Input = "time"
                Period = 1.5
                [nodes.one]
                class = "MaterialExpressionConstant3Vector"
                R = 1.0
                G = 1.0
                B = 1.0
                [nodes.lift]
                class = "MaterialExpressionAdd"
                A = "wave"
                B = "one"
                [nodes.tint]
                class = "MaterialExpressionConstant3Vector"
                R = 0.5
                B = 0.5
                [nodes.glow]
                class = "MaterialExpressionMultiply"
                A = "tint"
                B = "lift"
                [material]
                EmissiveColor = "glow"
                LightingModel = 2
            )";
            const auto timed = [&](const std::string &code, double &ms)
            {
                const auto start = std::chrono::steady_clock::now();
                mirage::mods::EvalResult r = eval(code);
                ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
                return r;
            };
            double firstMs = 0, againMs = 0;
            const mirage::mods::EvalResult fresh = timed(fmt::format(R"(
                selftest_glow = mirage.material_new([=[{1}]=])
                if not selftest_glow then return "not made" end
                local c = mirage.find("{0}")
                local ok
                selftest_shader = mirage.transaction("selftest shader", function() ok = mirage.set_material(c, 0, selftest_glow) end)
                return ok and "assigned" or "not assigned")", fullName, graph), firstMs);
            std::uint32_t glows[6]{};
            for (std::uint32_t &g: glows)
            {
                WaitTicks(2);
                g = ProbePixel(0.5f, 0.6f);
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
            }
            // An eval waits for a game tick, so an empty one is the baseline the second compile is measured against
            // (the least of three each: an eval lands anywhere in a tick, a compile costs 50 ms)
            double tickMs = 1e9;
            mirage::mods::EvalResult again;
            for (int i = 0; i < 3; ++i)
            {
                double ms = 0;
                timed("return 'made'", ms);
                tickMs = std::min(tickMs, ms);
                again = timed(fmt::format("return mirage.material_new([=[{}]=]) and 'made' or 'not made'", graph), ms);
                againMs = i ? std::min(againMs, ms) : ms;
            }
            const mirage::mods::EvalResult broken = eval(R"(
                local a = mirage.material_new('[nodes.m]\nclass = "MaterialExpressionMultiply"\n[material]\nEmissiveColor = "m"')
                local b = mirage.material_new('[nodes.x]\nclass = "MaterialExpressionNoSuchThing"')
                return (a and "unlinked made" or "unlinked refused") .. ", " .. (b and "unknown made" or "unknown refused"))");
            eval("mirage.revert(selftest_shader)");
            WaitTicks(3);
            int lo = 255, hi = 0;
            bool magenta = true;
            std::string seen;
            for (const std::uint32_t g: glows)
            {
                const int r = (g >> 16) & 0xFF, gr = (g >> 8) & 0xFF, b = g & 0xFF;
                lo = std::min(lo, r);
                hi = std::max(hi, r);
                if (!(b > gr + 60)) magenta = false; // Blue held, red with the sine
                seen += (seen.empty() ? "" : ", ") + colour(g);
            }
            s.notes.push_back(fmt::format("material_new: {} ({:.0f} ms), the view {}; again {} ({:.0f} ms, an empty eval {:.0f}); {}",
                                          fresh.ok ? fresh.value : fresh.error, firstMs, seen,
                                          again.ok ? again.value : again.error, againMs, tickMs,
                                          broken.ok ? broken.value : broken.error));
            if (!fresh.ok || fresh.value != "assigned")
                p.Problem("the mod's new material wasn't made or assigned: " + (fresh.ok ? fresh.value : fresh.error));
            else if (!magenta || hi - lo < 25)
                p.Problem("the crate in view isn't the new material's pulsing magenta: " + seen);
            if (!again.ok || again.value != "made")
                p.Problem("the new material wasn't made a second time: " + (again.ok ? again.value : again.error));
            else if (againMs - tickMs > 30)
                p.Problem(fmt::format("the same graph again took {:.0f} ms over an empty eval's {:.0f}: its shaders "
                                      "weren't reused", againMs - tickMs, tickMs));
            if (!broken.ok || broken.value != "unlinked refused, unknown refused")
                p.Problem("broken graphs: " + (broken.ok ? broken.value : broken.error) + " (expected both refused)");

            // The same from data: profile-lua's materials/<map>.toml gives the crate (its level layer entry, by name) an
            // instance of its own material with textures/red.png; the view turns red. The file taken away, the crate's
            // own material is back.
            std::filesystem::path layerFile;
            for (const auto &m: mirage::mods::List())
                if (m.id == "profile-lua") layerFile = m.dir / "materials" / (map + ".toml");
            std::error_code ec;
            std::filesystem::create_directories(layerFile.parent_path(), ec);
            std::ofstream(layerFile) << "[[material]]\nactor = \"MaterialCrate\"\n"
                    "[material.texture]\n\"" << mirage::models::kTexturedParameter << "\" = \"textures/red.png\"\n";
            std::vector<mirage::material_layers::Entry> entries;
            const bool layered = WaitFor(15.0, [&]
            {
                OnGameThread([&] { entries = mirage::material_layers::List(); });
                return !entries.empty();
            });
            WaitTicks(3);
            const std::uint32_t fromData = ProbePixel(0.5f, 0.6f);
            const std::string dataMaterial = material();
            std::string listed;
            for (const auto &e: entries) listed += e.what + (e.problem.empty() ? "" : " (" + e.problem + ")") + "; ";
            std::filesystem::remove_all(layerFile.parent_path(), ec);
            WaitFor(10.0, [&]
            {
                OnGameThread([&] { entries = mirage::material_layers::List(); });
                return entries.empty();
            });
            WaitTicks(3);
            const std::uint32_t afterData = ProbePixel(0.5f, 0.6f);
            const std::string afterDataMaterial = material();
            s.notes.push_back(fmt::format("materials/{}.toml: {}material '{}', the view {}; taken away: '{}', the view {}",
                                          map, listed, dataMaterial, colour(fromData), afterDataMaterial,
                                          colour(afterData)));
            const int dr = (fromData >> 16) & 0xFF, db = fromData & 0xFF;
            if (!layered) p.Problem("materials/" + map + ".toml wasn't applied");
            else if (dataMaterial.find("MaterialInstanceConstant") == std::string::npos || !(dr > db + 10))
                p.Problem("the crate didn't take the material layer's red instance: '" + dataMaterial + "', the view " +
                          colour(fromData));
            if (afterDataMaterial != own || !blue(afterData)) // Blue, a little brighter: the view's exposure drifts
                p.Problem("the crate isn't its own material again once the layer file is gone: '" + afterDataMaterial +
                          "', the view " + colour(afterData));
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
        const auto problemsBefore = mirage::textures::GetStatus().problems; // Other mods' own, not this pack's
        if (mirage::files::Redirects(tfc)) p.Problem("before: the pack's shard is already redirected");

        mirage::resource_packs::RegisterModPacks(kMod, {mrp});
        if (!mirage::textures::WaitIdle(120.0)) p.Problem("on: the replacement index took more than 2 minutes");
        const auto st = mirage::textures::GetStatus();
        for (const auto &problem: st.problems)
            if (std::find(problemsBefore.begin(), problemsBefore.end(), problem) == problemsBefore.end()) p.Problem(problem);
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

} // namespace selftest::detail
#endif
