#include "runtime/world/material_layers.h"

#include "game/game.h"
#include "game/object_query.h"
#include "game/uobject.h"
#include "runtime/classes.h"
#include "runtime/content/models.h"
#include "runtime/engine/call.h"
#include "runtime/mods/mods.h"
#include "runtime/world/layers.h"
#include "sdk/SDK.hpp"

#include <fmt/format.h>
#include <spdlog/spdlog.h>
#include <toml.hpp>

#include <algorithm>
#include <filesystem>
#include <functional>
#include <map>

namespace fs = std::filesystem;

namespace mirage::material_layers
{
    namespace
    {
        // An object the layer touched: trusted while its GObjects slot still holds it (never dereferenced before)
        struct Ref
        {
            Classes::UObject* object = nullptr;
            std::size_t slot = 0;
            bool Alive() const { return object && game::AliveAt(object, slot); }
        };

        Ref RefOf(Classes::UObject* o) { return o ? Ref{o, game::IndexOf(o)} : Ref{}; }

        struct Applied
        {
            int reloads = -1;               // The mod's reload count when applied (a hot reload applies it again)
            fs::file_time_type stamp{};     // Its file's then (an edited file applies it again)
            bool waiting = false;           // A mod texture is still being built: applied on a later tick
            std::vector<std::function<void()> > undo; // Newest last
            std::vector<Entry> entries;
        };

        std::map<std::string, Applied> g_applied; // By mod id: the current level's
        std::string g_map;
        bool g_levelChanged = true;
        unsigned g_ticks = 0;

        std::string Lower(std::string s)
        {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return s;
        }

        void Undo(Applied& a)
        {
            for (auto it = a.undo.rbegin(); it != a.undo.rend(); ++it) (*it)();
            a.undo.clear();
            a.entries.clear();
        }

        fs::path FileOf(const mods::Info& mod) { return mod.dir / "materials" / (Lower(g_map) + ".toml"); }

        bool SetMaterial(Classes::UObject* mesh, std::int32_t element, Classes::UObject* material)
        {
            call::Params set(mesh, "SetMaterial");
            return set.Valid() && set.Set("ElementIndex", element) && set.Set("Material", material) && call::Call(mesh, set);
        }

        // An actor of the level by object name, or the mod's own layer entry by its name
        Classes::AActor* ActorNamed(const std::string& modId, const std::string& name)
        {
            if (Classes::AActor* a = layers::Find(modId, name)) return a;
            Classes::UClass* cls = Classes::AActor::StaticClass();
            const auto& objects = Classes::UObject::GetGlobalObjects();
            for (std::size_t i = 0; i < objects.Num(); ++i)
            {
                auto* o = objects.GetByIndex(i);
                if (!o || !o->Outer || !o->IsA(cls) || o->GetName() != name) continue;
                auto* a = static_cast<Classes::AActor*>(o);
                if (!a->bDeleteMe && o->Outer->IsA(Classes::ULevel::StaticClass())) return a;
            }
            return nullptr;
        }

        Classes::UMeshComponent* MeshOf(Classes::AActor* a)
        {
            for (std::size_t i = 0; i < a->Components.Num(); ++i)
                if (Classes::UActorComponent* c = a->Components[i]; c && c->IsA(Classes::UMeshComponent::StaticClass()))
                    return static_cast<Classes::UMeshComponent*>(c);
            return nullptr;
        }

        // A texture parameter's value: the mod's image (nullptr and *pending while it builds) or a game texture
        Classes::UObject* TextureFor(const mods::Info& mod, const std::string& value, bool* pending, std::string* why)
        {
            const fs::path root = mod.dir.lexically_normal();
            const fs::path file = (root / fs::path(std::u8string(value.begin(), value.end()))).lexically_normal();
            const fs::path rel = file.lexically_relative(root);
            std::error_code ec;
            if (!rel.empty() && !rel.native().starts_with(L"..") && fs::is_regular_file(file, ec))
                return models::TextureOf(file, why, pending);
            Classes::UObject* t = game::FindByPath(value);
            if (t && t->IsA(Classes::UTexture::StaticClass())) return t;
            *why = "not an image of the mod nor a loaded texture";
            return nullptr;
        }

        // Applies `mod`'s layer for the current level; false: a mod texture is still building (everything applied so
        // far undone: the whole layer goes on, in order, on a later tick)
        bool Apply(const mods::Info& mod, Applied& applied)
        {
            applied.reloads = mod.reloads;
            applied.waiting = false;
            const fs::path file = FileOf(mod);
            std::error_code ec;
            applied.stamp = fs::last_write_time(file, ec);
            if (!fs::is_regular_file(file, ec)) return true;
            toml::value root;
            try
            {
                root = toml::parse(file);
            } catch (const std::exception& e)
            {
                spdlog::error("[mod {}] materials/{}: {}", mod.id, file.filename().string(), e.what());
                return true;
            }
            if (!root.contains("material") || !root.at("material").is_array()) return true;
            Classes::UObject* transient = game::FindByPath("Transient");
            for (const toml::value& entry: root.at("material").as_array())
            {
                const auto add = [&](std::string what, std::string problem = {})
                {
                    applied.entries.push_back({mod.id, std::move(what), std::move(problem)});
                };
                const std::string name = entry.contains("actor") && entry.at("actor").is_string() ? entry.at("actor").as_string() : "";
                const int element = entry.contains("element") && entry.at("element").is_integer()
                                        ? static_cast<int>(entry.at("element").as_integer()) : 0;
                const std::string label = fmt::format("{}[{}]", name, element);
                Classes::AActor* actor = name.empty() ? nullptr : ActorNamed(mod.id, name);
                Classes::UMeshComponent* mesh = actor ? MeshOf(actor) : nullptr;
                if (!mesh)
                {
                    add(label, name.empty() ? "no actor = \"...\"" : actor ? "the actor has no mesh" : "no such actor");
                    continue;
                }
                call::Params count(mesh, "GetNumElements");
                if (!count.Valid() || !call::Call(mesh, count) || element < 0 || element >= count.GetInt("ReturnValue"))
                {
                    add(label, "the mesh has no such element");
                    continue;
                }
                call::Params now(mesh, "GetMaterial");
                Classes::UObject* current = now.Valid() && now.Set("ElementIndex", element) && call::Call(mesh, now)
                                                ? now.GetObject("ReturnValue") : nullptr;
                Classes::UObject* parent = current;
                if (entry.contains("parent") && entry.at("parent").is_string())
                {
                    parent = game::FindByPath(entry.at("parent").as_string());
                    if (!parent || !parent->IsA(Classes::UMaterialInterface::StaticClass()))
                    {
                        add(label, "parent " + entry.at("parent").as_string() + " isn't a loaded material");
                        continue;
                    }
                }
                // The textures first: one still building puts the whole layer off
                std::vector<std::pair<std::string, Classes::UObject*> > textures;
                std::string problem;
                if (entry.contains("texture") && entry.at("texture").is_table())
                    for (const auto& [key, v]: entry.at("texture").as_table())
                    {
                        bool pending = false;
                        std::string why;
                        Classes::UObject* t = v.is_string() ? TextureFor(mod, v.as_string(), &pending, &why) : nullptr;
                        if (pending)
                        {
                            Undo(applied);
                            applied.waiting = true;
                            return false;
                        }
                        if (!t) problem = "texture " + key + ": " + (v.is_string() ? why : "not a string");
                        textures.emplace_back(key, t);
                    }
                if (!problem.empty())
                {
                    add(label, problem);
                    continue;
                }
                auto* mic = transient && parent
                                ? game::Construct(Classes::UMaterialInstanceConstant::StaticClass(), transient)
                                : nullptr;
                call::Params parented(mic, "SetParent");
                if (!mic || !parented.Valid() || !parented.Set("NewParent", parent) || !call::Call(mic, parented))
                {
                    add(label, "the instance couldn't be made");
                    continue;
                }
                classes::Keep(mic, true);
                const auto param = [&](const char* fn, const std::string& key, auto&& set)
                {
                    call::Params p(mic, fn);
                    if (!p.Valid() || !p.SetName("ParameterName", key.c_str()) || !set(p) || !call::Call(mic, p))
                        problem = fmt::format("{} {} didn't take", fn, key);
                };
                if (entry.contains("scalar") && entry.at("scalar").is_table())
                    for (const auto& [key, v]: entry.at("scalar").as_table())
                    {
                        const float f = v.is_floating() ? static_cast<float>(v.as_floating())
                                        : v.is_integer() ? static_cast<float>(v.as_integer()) : 0.f;
                        param("SetScalarParameterValue", key, [&](call::Params& p) { return p.Set("Value", f); });
                    }
                if (entry.contains("vector") && entry.at("vector").is_table())
                    for (const auto& [key, v]: entry.at("vector").as_table())
                    {
                        Classes::FLinearColor c{0, 0, 0, 1};
                        float* out[4] = {&c.R, &c.G, &c.B, &c.A};
                        if (v.is_array())
                            for (std::size_t i = 0; i < std::min<std::size_t>(4, v.as_array().size()); ++i)
                            {
                                const toml::value& x = v.as_array()[i];
                                *out[i] = x.is_floating() ? static_cast<float>(x.as_floating())
                                          : x.is_integer() ? static_cast<float>(x.as_integer()) : 0.f;
                            }
                        param("SetVectorParameterValue", key,
                              [&](call::Params& p) { return p.SetRaw("Value", &c, sizeof c); });
                    }
                for (const auto& [key, t]: textures)
                    param("SetTextureParameterValue", key, [&](call::Params& p) { return p.Set("Value", t); });
                // The override it replaces (none: the mesh's own material), put back on undo
                Classes::UObject* old = element < static_cast<int>(mesh->Materials.Num())
                                            ? mesh->Materials[static_cast<std::size_t>(element)] : nullptr;
                if (!SetMaterial(mesh, element, mic))
                {
                    classes::Keep(mic, false);
                    add(label, "SetMaterial didn't run");
                    continue;
                }
                applied.undo.push_back([m = RefOf(mesh), o = RefOf(old), i = RefOf(mic), element, hadOld = old != nullptr]
                {
                    if (m.Alive() && (!hadOld || o.Alive())) SetMaterial(m.object, element, hadOld ? o.object : nullptr);
                    if (i.Alive()) classes::Keep(i.object, false);
                });
                add(fmt::format("{} <- {} of {}", label, mic->GetName(), parent->GetName()), problem);
            }
            std::size_t skipped = 0;
            for (const Entry& e: applied.entries) skipped += !e.problem.empty();
            spdlog::info("[mod {}] materials/{}: {} applied, {} skipped", mod.id, file.filename().string(),
                         applied.entries.size() - skipped, skipped);
            for (const Entry& e: applied.entries)
                if (!e.problem.empty()) spdlog::warn("[mod {}] materials {}: {}", mod.id, e.what, e.problem);
            return true;
        }
    }

    void OnLevelLoaded() { g_levelChanged = true; }

    void Tick()
    {
        if (game::IsLoading() || !game::Pawn()) return;
        if (g_levelChanged)
        {
            g_applied.clear(); // The old level's meshes went with it: nothing to put back
            g_map = game::MapName();
            g_levelChanged = false;
            g_ticks = 0;
        }
        if (g_map.empty()) return;
        bool waiting = false;
        for (auto& [id, a]: g_applied) waiting |= a.waiting;
        if (g_ticks++ % (waiting ? 10 : 60) != 0) return; // About every second (more often while a texture builds)
        const std::vector<mods::Info> list = mods::List();
        for (auto it = g_applied.begin(); it != g_applied.end();)
        {
            const auto m = std::find_if(list.begin(), list.end(), [&](const mods::Info& i) { return i.id == it->first; });
            if (m == list.end() || !m->loaded)
            {
                Undo(it->second);
                it = g_applied.erase(it);
            } else
                ++it;
        }
        for (const mods::Info& m: list)
        {
            if (!m.loaded) continue;
            auto it = g_applied.find(m.id);
            std::error_code ec;
            const auto stamp = fs::last_write_time(FileOf(m), ec);
            if (it != g_applied.end() && !it->second.waiting && it->second.reloads == m.reloads && it->second.stamp == stamp)
                continue;
            Applied& a = g_applied[m.id];
            Undo(a);
            Apply(m, a);
        }
    }

    void Remove(const std::string& modId)
    {
        const auto it = g_applied.find(modId);
        if (it == g_applied.end()) return;
        Undo(it->second);
        g_applied.erase(it);
    }

    std::vector<Entry> List()
    {
        std::vector<Entry> out;
        for (const auto& [id, a]: g_applied) out.insert(out.end(), a.entries.begin(), a.entries.end());
        return out;
    }
}
