// Lua mods: the `mirage` table, bound to MirageApi only (runtime/mods/mod_lua.h).
//
// One state per mod. Callbacks come from the game thread (on_tick) and the render thread (on_render), so every entry
// into the state holds the mod's lock. Each call gets the state's instruction budget; a callback that errors is
// logged with the mod's name and its module switched off (it would otherwise log the same error every frame).

#include "runtime/lua/lua_mod.h"
#include "runtime/lua/repl.h"
#include "runtime/changes.h"
#include "runtime/mods/mod_game.h"
#include "runtime/engine/reflect.h"
#include "game/game.h"
#include "game/object_ref.h"
#include "sdk/SDK.hpp"

#include <Windows.h>
#include <cmath>
#include <limits>

namespace mirage::mods
{
    void LuaModDeleter::operator()(LuaMod* m) const { delete m; }

    std::size_t LuaMemory(const LuaMod& m) { return m.Memory(); }
    lua::Result EvalLua(LuaMod& m, const std::string& code, std::string& printed) { return m.Eval(code, printed); }

    bool LuaMod::BindRepl()
    {
        lua_State* L = state_.Get();
        if (!L) return false;
        repl_ = true;
        g_api = api_;
        const auto bind = [&](const luaL_Reg* functions)
        {
            lua_pushlightuserdata(L, this);
            luaL_setfuncs(L, functions, 1);
        };
        luaL_newmetatable(L, kProxyMeta);
        const luaL_Reg proxies[] = {
            {"__index", ProxyIndex}, {"__newindex", ProxyNewIndex}, {"__eq", ProxyEq},
            {"__len", ProxyLen}, {"__tostring", ProxyToString}, {nullptr, nullptr}
        };
        bind(proxies);
        lua_pushboolean(L, false);
        lua_setfield(L, -2, "__metatable");
        lua_pop(L, 1);
        lua_newtable(L);
        const luaL_Reg world[] = {
            {"world", World}, {"pawn", Pawn}, {"controller", Controller}, {"find", Find},
            {"valid", Valid}, {
                "log", [](lua_State* state) -> int
                {
                    const int arguments = lua_gettop(state);
                    lua_getglobal(state, "print");
                    lua_insert(state, 1);
                    lua_call(state, arguments, 0);
                    return 0;
                }
            },
            {nullptr, nullptr}
        };
        bind(world);
        lua_setglobal(L, "mirage");
        // A developer command must return to the game thread. These can defer or catch a budget abort.
        for (const char* name: {"coroutine", "pcall", "xpcall", "setmetatable", "load"})
        {
            lua_pushnil(L);
            lua_setglobal(L, name);
        }
        return true;
    }

    // require("name"): name.lua (dots for folders) in the mod's folder, run once, its result kept
    int LuaMod::Require(lua_State* L)
    {
        LuaMod& self = Self(L);
        std::string name = luaL_checkstring(L, 1);
        for (char c: name)
            if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == '.'))
                return luaL_error(L, "require: '%s' is not a module name", name.c_str());
        lua_getfield(L, LUA_REGISTRYINDEX, "mirage.loaded");
        if (lua_getfield(L, -1, name.c_str()) != LUA_TNIL) return 1;
        lua_pop(L, 1);
        std::string rel = name;
        for (char& c: rel)
            if (c == '.') c = '/';
        const auto file = self.dir_ / std::filesystem::path(std::u8string(rel.begin(), rel.end()) + u8".lua");
        std::ifstream in(file, std::ios::binary);
        if (!in) return luaL_error(L, "require: %s.lua is not in the mod's folder", rel.c_str());
        std::stringstream text;
        text << in.rdbuf();
        const std::string code = text.str(), chunk = "=" + rel + ".lua";
        if (luaL_loadbufferx(L, code.data(), code.size(), chunk.c_str(), "t") != LUA_OK) return lua_error(L);
        lua_call(L, 0, 1);
        if (lua_isnil(L, -1))
        {
            lua_pop(L, 1);
            lua_pushboolean(L, 1);
        }
        lua_pushvalue(L, -1);
        lua_setfield(L, -3, name.c_str()); // mirage.loaded[name]
        return 1;
    }

    void LuaMod::Bind()
    {
        g_api = api_;
        lua_State* L = state_.Get();
        const auto set = [&](const luaL_Reg* fns)
        {
            // Into the table on top, each with `this` as upvalue
            lua_pushlightuserdata(L, this);
            luaL_setfuncs(L, fns, 1);
        };

        lua_newtable(L);
        lua_setfield(L, LUA_REGISTRYINDEX, "mirage.loaded");

        luaL_newmetatable(L, kModuleMeta);
        lua_newtable(L);
        const luaL_Reg moduleFns[] = {
            {"enabled", ModuleEnabled}, {"set_enabled", ModuleSetEnabled},
            {"checkbox", ModuleCheckbox}, {"slider", ModuleSlider}, {"slider_int", ModuleSliderInt},
            {"text", ModuleText},
            {"key", ModuleKey}, {"color", ModuleColor}, {nullptr, nullptr}
        };
        set(moduleFns);
        lua_setfield(L, -2, "__index");
        lua_pop(L, 1);

        luaL_newmetatable(L, kSettingMeta);
        lua_newtable(L);
        const luaL_Reg settingFns[] = {
            {"get", SettingGet}, {"set", SettingSet}, {"down", SettingDown}, {"set_visible", SettingSetVisible},
            {nullptr, nullptr}
        };
        set(settingFns);
        lua_setfield(L, -2, "__index");
        lua_pop(L, 1);

        luaL_newmetatable(L, kProxyMeta);
        const luaL_Reg proxyFns[] = {
            {"__index", ProxyIndex}, {"__newindex", ProxyNewIndex}, {"__eq", ProxyEq}, {"__len", ProxyLen},
            {"__tostring", ProxyToString}, {nullptr, nullptr}
        };
        set(proxyFns);
        lua_pop(L, 1);

        luaL_newmetatable(L, kCallMeta);
        const luaL_Reg callFns[] = {{"__index", CallIndex}, {nullptr, nullptr}};
        set(callFns);
        lua_pop(L, 1);

        luaL_newmetatable(L, kCallbackMeta);
        lua_newtable(L);
        const luaL_Reg callbackFns[] = {{"remove", CallbackRemove}, {nullptr, nullptr}};
        set(callbackFns);
        lua_setfield(L, -2, "__index");
        lua_pop(L, 1);

        luaL_newmetatable(L, kScriptMeta);
        lua_newtable(L);
        const luaL_Reg scriptFns[] = {
            {"count", ScriptCount}, {"get", ScriptGet}, {"set", ScriptSet}, {"add", ScriptAdd},
            {"children", ScriptChildren}, {"set_children", ScriptSetChildren}, {"apply", ScriptApply},
            {"dump", ScriptDump},
            {"close", ScriptClose}, {nullptr, nullptr}
        };
        set(scriptFns);
        lua_setfield(L, -2, "__index");
        lua_pop(L, 1);

        lua_newtable(L); // mirage
        // Every area's functions (the LuaFunctions lists of runtime/lua/lua_*.cpp): into `mirage`, or a table of it
        for (const LuaFunctions* list: LuaFunctions::All())
        {
            if (list->table)
            {
                if (lua_getfield(L, -1, list->table) != LUA_TTABLE)
                {
                    lua_pop(L, 1);
                    lua_newtable(L);
                    lua_pushvalue(L, -1);
                    lua_setfield(L, -3, list->table);
                }
            }
            set(list->fns.data());
            if (list->table)
                lua_pop(L, 1);
        }
        lua_pushstring(L, api_->mod_id(mod_));
        lua_setfield(L, -2, "id");
        lua_pushstring(L, api_->mod_version(mod_));
        lua_setfield(L, -2, "version");
        lua_pushstring(L, api_->mod_dir(mod_));
        lua_setfield(L, -2, "dir");
        lua_pushstring(L, api_->runtime_version);
        lua_setfield(L, -2, "runtime_version");

        lua_ui::Push(L, api_->ui());
        lua_setfield(L, -2, "ui");

        if (!lua::InstallVec(L, -1)) Log(MIRAGE_LOG_ERROR, "mirage.vec didn't install");
        lua_setglobal(L, "mirage");

        lua_pushlightuserdata(L, this);
        lua_pushcclosure(L, Require, 1);
        lua_setglobal(L, "require");
    }

    bool LuaMod::Load(const std::filesystem::path& file, std::string& error)
    {
        if (!state_.Valid())
        {
            error = "no Lua state (out of memory)";
            return false;
        }
        dir_ = file.parent_path();
        std::ifstream in(file, std::ios::binary);
        if (!in)
        {
            error = "can't be read";
            return false;
        }
        std::stringstream text;
        text << in.rdbuf();
        std::lock_guard lock(lock_);
        Bind();
        const auto name = file.filename().u8string();
        const lua::Result r = state_.Run(text.str(), std::string(name.begin(), name.end()));
        if (!r.ok) error = r.error;
        return r.ok;
    }

    LuaModPtr LoadLua(const MirageApi* api, MirageMod* mod, const std::filesystem::path& file, std::string& error)
    {
        LuaModPtr m(new LuaMod(api, mod));
        if (!m->Load(file, error)) return nullptr;
        return m;
    }

    // mirage: this file's functions (Bind puts every list in)
    const LuaFunctions kFunctions(nullptr, {
                                      {"log", LuaMod::LuaLog<MIRAGE_LOG_INFO>},
                                      {"info", LuaMod::LuaLog<MIRAGE_LOG_INFO>},
                                      {"warn", LuaMod::LuaLog<MIRAGE_LOG_WARN>},
                                      {"error", LuaMod::LuaLog<MIRAGE_LOG_ERROR>}
                                  });
}

namespace mirage::repl
{
    namespace
    {
        namespace api = mods::game_api;
        using layout::Kind;
        const std::string kOwner = "mirage.repl";
        mods::LuaModPtr g_session;
        bool g_evaluating = false;
        int g_transaction = 0;
        unsigned g_writes = 0;

        template<class F>
        bool Guard(const F& fn)
        {
            __try
            {
                fn();
                return true;
            } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION || GetExceptionCode() ==
                        EXCEPTION_IN_PAGE_ERROR
                            ? EXCEPTION_EXECUTE_HANDLER
                            : EXCEPTION_CONTINUE_SEARCH) { return false; }
        }

        reflect::Value Writable(MirageObject* object, std::string_view path)
        {
            auto* live = reinterpret_cast<Classes::UObject *>(object);
            if (!live || !live->Class || game::IsDefaultObject(live) || path.find('[') != path.npos) return {};
            Classes::UStruct* type = live->Class;
            auto* address = reinterpret_cast<std::uint8_t *>(live);
            std::size_t extent = std::max(0, type->PropertySize);
            while (!path.empty())
            {
                const auto dot = path.find('.');
                const auto* m = reflect::Find(type, path.substr(0, dot));
                if (!m || (m->flags & (0x2 | 0x1000 | 0x4000 | 0x20000 | 0x40000)) || m->arrayDim != 1 ||
                    !m->elementSize || m->offset > extent || m->elementSize > extent - m->offset)
                    return {};
                address += m->offset;
                if (dot == path.npos) return {m, address};
                if (m->kind != Kind::Struct || !m->structType) return {};
                type = m->structType;
                extent = m->elementSize;
                path.remove_prefix(dot + 1);
            }
            return {};
        }

        bool Store(const reflect::Value& target, const MirageValue& value)
        {
            if (!target) return false;
            switch (target.member->kind)
            {
                case Kind::Bool: return value.type == MIRAGE_VALUE_BOOL && target.member->elementSize == 4 &&
                                        target.member->boolMask && reflect::SetInt(target, value.i);
                case Kind::Byte: return value.type == MIRAGE_VALUE_INT && target.member->elementSize == 1 &&
                                        value.i >= 0 && value.i <= 255 && reflect::SetInt(target, value.i);
                case Kind::Int: return value.type == MIRAGE_VALUE_INT && target.member->elementSize == 4 &&
                                       reflect::SetInt(target, value.i);
                case Kind::Float:
                {
                    const float number = value.type == MIRAGE_VALUE_INT ? static_cast<float>(value.i) : value.f;
                    return (value.type == MIRAGE_VALUE_FLOAT || value.type == MIRAGE_VALUE_INT) && target.member->
                           elementSize == 4 &&
                           std::isfinite(number) && reflect::SetFloat(target, number);
                }
                default: return false;
            }
        }
    }

    bool ReadProperty(MirageObject* object, const char* path, MirageValue* value)
    {
        bool read = false;
        return game::IsGameThread() && Guard([&] { read = api::ObjectGet(object, path, value) != 0; }) && read;
    }

    bool WriteProperty(MirageObject* object, const char* path, const MirageValue* value)
    {
        if (!game::IsGameThread() || !g_evaluating || !value || g_writes >= 256) return false;
        ++g_writes;
        bool wrote = false;
        return Guard([&]
        {
            MirageHandle handle{};
            handle.size = sizeof handle;
            if (!api::ObjectHandle(object, &handle) || !api::HandleObject(&handle)) return;
            const auto target = Writable(object, path);
            if (!target) return;
            MirageValue previous{};
            if (!ReadProperty(object, path, &previous) || previous.type < MIRAGE_VALUE_BOOL || previous.type >
                MIRAGE_VALUE_FLOAT ||
                (previous.type == MIRAGE_VALUE_FLOAT && !std::isfinite(previous.f)))
                return;
            if (!g_transaction) g_transaction = changes::Begin(kOwner, "REPL edit");
            if (!g_transaction || !changes::RecordUndo(path, [handle, property = std::string(path), previous]
            {
                bool restored = false;
                return Guard([&]
                {
                    restored = Store(Writable(api::HandleObject(&handle), property), previous);
                }) && restored;
            }))
                return;
            wrote = Store(target, *value);
        }) && wrote;
    }

    mods::EvalResult Evaluate(const std::string& code)
    {
        mods::EvalResult out;
        if (!game::IsGameThread() || !game::Ready() || code.size() > 8192 || code.find('\0') != code.npos)
        {
            out.error = "The game is not ready or the command exceeds 8192 bytes";
            return out;
        }
        if (code == ":revert" || code == ":revert all")
        {
            int id = -1;
            if (code == ":revert")
            {
                const auto history = changes::List(kOwner);
                for (auto it = history.rbegin(); it != history.rend(); ++it)
                    if (!it->reverted && !it->paths.empty())
                    {
                        id = it->id;
                        break;
                    }
                if (id < 0)
                {
                    out.ok = true;
                    out.value = "No REPL edits to revert";
                    return out;
                }
            }
            const auto result = id < 0 ? changes::RevertAndForget(kOwner) : changes::Revert(kOwner, id);
            out.ok = true;
            out.value = "Restored " + std::to_string(result.restored) + ", unavailable " + std::to_string(result.gone);
            return out;
        }
        try
        {
            if (g_session && g_session->Memory() > (30u << 20)) g_session.reset();
            if (!g_session)
            {
                g_session.reset(new mods::LuaMod(mods::Api(), nullptr, 1'000'000));
                if (!g_session->BindRepl())
                {
                    g_session.reset();
                    out.error = "Could not start the Lua session";
                    return out;
                }
            }
            g_evaluating = true;
            g_writes = 0;
            const auto result = g_session->Eval(code, out.printed);
            out.ok = result.ok;
            out.value = result.value.substr(0, 8192);
            out.error = result.error.substr(0, 8192);
        } catch (const std::exception& e)
        {
            out.ok = false;
            out.error = e.what();
            g_session.reset();
        } catch (...)
        {
            out.ok = false;
            out.error = "Lua session stopped unexpectedly";
            g_session.reset();
        }
        g_evaluating = false;
        if (const int transaction = std::exchange(g_transaction, 0))
        {
            changes::End();
            if (!out.ok) changes::Revert(kOwner, transaction);
        }
        return out;
    }

    void Close()
    {
        changes::RevertAndForget(kOwner);
        g_session.reset();
    }
}
