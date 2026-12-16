#pragma once
/** @file
 * @ingroup mirage_cpp_api
 * @brief Header-only helpers for developing native Mirage mods.
 * @see MirageApi
 */
// Mirage mod API for C++: a header-only wrapper over mirage/api.h, in the style of the menu's own modules.
//
//     #include <mirage/mirage.hpp>
//
//     class Hello final : public mirage::Module {
//     public:
//         Hello() : Module("Hello", "Mods", "Says hello") {}
//         void OnRender() override { mirage::DrawText(20, 200, 0xFFFFFFFF, greeting.Get()); }
//     private:
//         mirage::Text greeting{this, "Greeting", "Hello from a mod"};
//         mirage::Slider size{this, "Size", 1.f, 0.5f, 3.f};
//     };
//     MIRAGE_MODULE(Hello)
//
//     MIRAGE_MOD()    // Once per mod, in one .cpp: the exports the runtime looks for
//
// Everything here is compiled into the mod: only the C types of api.h cross into the runtime, so the mod can use any
// compiler and standard library.

#include "mirage/api.h"

#include <functional>
#include <memory>
#include <type_traits>
#include <string>
#include <vector>

namespace mirage
{
	namespace detail
	{
		inline const MirageApi*& Api()
		{
			static const MirageApi* api = nullptr;
			return api;
		}
		inline MirageMod*& Mod()
		{
			static MirageMod* mod = nullptr;
			return mod;
		}
	}

	/// @brief Borrow the loader's function table for the lifetime of this mod.
	/// @warning Call only after the runtime has loaded the mod.
	inline const MirageApi& Api() { return *detail::Api(); }
	/// @brief Borrow the mod handle initialized by the loader.
	inline MirageMod* Mod() { return detail::Mod(); }

	// ---- Logging ---------------------------------------------------------------------------------------------------
	/// @brief Write a UTF-8 message to the Mirage log.
	/// @param level Severity recorded with the message.
	/// @param text Text copied by the loader during the call.
	inline void Log(MirageLogLevel level, const std::string& text) { Api().log(Mod(), level, text.c_str()); }
	inline void Info(const std::string& text) { Log(MIRAGE_LOG_INFO, text); }
	inline void Warn(const std::string& text) { Log(MIRAGE_LOG_WARN, text); }
	inline void Error(const std::string& text) { Log(MIRAGE_LOG_ERROR, text); }

	inline std::string Id() { return Api().mod_id(Mod()); }

	/// @brief Borrow the loader's UI functions during a render-thread callback.
	/// @see MirageUi
	inline const MirageUi& Ui() { return *Api().ui(); }

	/// @brief Read a file relative to the mod directory.
	/// @param path Relative path inside the mod directory.
	/// @param[out] out Byte buffer written by the call.
	/// @return True on success. Discard the buffer when the runtime reports failure.
	inline bool ReadFile(const std::string& path, std::string& out)
	{
		const int32_t n = Api().file_read(Mod(), path.c_str(), nullptr, 0);
		if (n < 0) return false;
		out.assign(static_cast<std::size_t>(n), '\0');
		return Api().file_read(Mod(), path.c_str(), out.data(), static_cast<uint32_t>(out.size())) >= 0;
	}
	inline bool WriteFile(const std::string& path, const std::string& data)
	{
		return Api().file_write(Mod(), path.c_str(), data.data(), static_cast<uint32_t>(data.size())) != 0;
	}
	// The files in a folder of the mod's (extension like ".json", or empty: all), sorted
	inline std::vector<std::string> ListFiles(const std::string& folder, const std::string& extension = {})
	{
		const char* ext = extension.empty() ? nullptr : extension.c_str();
		const uint32_t n = Api().file_list(Mod(), folder.c_str(), ext, nullptr, 0);
		std::string all(n + 1, '\0');
		Api().file_list(Mod(), folder.c_str(), ext, all.data(), n + 1);
		all.resize(n);
		std::vector<std::string> names;
		for (std::size_t at = 0; at < all.size();) {
			const std::size_t end = all.find('\n', at);
			names.push_back(all.substr(at, end - at));
			at = end == std::string::npos ? all.size() : end + 1;
		}
		return names;
	}
	inline std::string Dir() { return Api().mod_dir(Mod()); }

	// ---- Per-mod config (<mod folder>/config.toml) -----------------------------------------------------------------
	inline std::string Config(const std::string& key, const std::string& fallback = {})
	{
		char small[256];
		const uint32_t n = Api().config_get(Mod(), key.c_str(), fallback.c_str(), small, sizeof small);
		if (n < sizeof small) return std::string(small, n);
		std::string big(n + 1, '\0');
		Api().config_get(Mod(), key.c_str(), fallback.c_str(), big.data(), n + 1);
		big.resize(n);
		return big;
	}
	inline void SetConfig(const std::string& key, const std::string& value)
	{
		Api().config_set(Mod(), key.c_str(), value.c_str());
	}

	// ---- Settings declared in mod.toml ([settings.<key>]), by key ----------------------------------------------------
	// They exist once the module they belong to is registered (after its mirage::Module constructor).
	//     const float height = mirage::Get<float>("height");
	//     mirage::Set("greeting", "Hi");
	inline MirageSetting* FindSetting(const std::string& key) { return Api().setting_find(Mod(), key.c_str()); }
	template <class T>
	T Get(const std::string& key)
	{
		MirageSetting* s = FindSetting(key);
		if constexpr (std::is_same_v<T, bool>) {
			return s && Api().setting_get_int(s) != 0;
		} else if constexpr (std::is_integral_v<T>) {
			return s ? static_cast<T>(Api().setting_get_int(s)) : T{};
		} else if constexpr (std::is_floating_point_v<T>) {
			return s ? static_cast<T>(Api().setting_get_float(s)) : T{};
		} else {
			static_assert(std::is_same_v<T, std::string>, "Get<bool / int / float / std::string>");
			if (!s) return {};
			const uint32_t n = Api().setting_get_text(s, nullptr, 0);
			std::string text(n + 1, '\0');
			Api().setting_get_text(s, text.data(), n + 1);
			text.resize(n);
			return text;
		}
	}
	inline void Set(const std::string& key, bool v) { if (auto* s = FindSetting(key)) Api().setting_set_int(s, v ? 1 : 0); }
	inline void Set(const std::string& key, int v) { if (auto* s = FindSetting(key)) Api().setting_set_int(s, v); }
	inline void Set(const std::string& key, float v) { if (auto* s = FindSetting(key)) Api().setting_set_float(s, v); }
	inline void Set(const std::string& key, const std::string& v)
	{
		if (auto* s = FindSetting(key)) Api().setting_set_text(s, v.c_str());
	}
	inline void Set(const std::string& key, const char* v) { Set(key, std::string(v)); }
	// Shows or hides a setting declared in mod.toml (one that only matters while another is on)
	inline void SetVisible(const std::string& key, bool visible)
	{
		if (auto* s = FindSetting(key)) Api().setting_set_visible(s, visible ? 1 : 0);
	}

	// ---- Drawing (OnRender only) ----------------------------------------------------------------------------------
	inline void ScreenSize(float& w, float& h) { Api().screen_size(&w, &h); }
	inline void DrawText(float x, float y, uint32_t color, const std::string& text)
	{
		Api().draw_text(x, y, color, text.c_str());
	}
	inline void DrawLine(float x1, float y1, float x2, float y2, uint32_t color, float thickness = 1.f)
	{
		Api().draw_line(x1, y1, x2, y2, color, thickness);
	}
	inline void DrawRect(float x1, float y1, float x2, float y2, uint32_t color, float thickness = 1.f)
	{
		Api().draw_rect(x1, y1, x2, y2, color, thickness);
	}
	inline void DrawRectFilled(float x1, float y1, float x2, float y2, uint32_t color)
	{
		Api().draw_rect_filled(x1, y1, x2, y2, color);
	}
	// IM_COL32 order: 0xAABBGGRR
	constexpr uint32_t Rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255)
	{
		return (uint32_t(a) << 24) | (uint32_t(b) << 16) | (uint32_t(g) << 8) | uint32_t(r);
	}

	// ---- Modules ---------------------------------------------------------------------------------------------------
	/// @ingroup mirage_cpp_api
	/// @brief Base class for a native mod's switchable feature or action.
	/// @note The instance belongs to the mod. OnTick runs on the game thread.
	/// OnRender and OnPanel run on the render thread. OnDisable also runs during unload.
	class Module
	{
	public:
		// `key`: default toggle key (virtual-key code); `flags`: MIRAGE_MODULE_ACTION, MIRAGE_MODULE_ENABLED_BY_DEFAULT
		Module(const std::string& name, const std::string& tab = "Mods", const std::string& description = {},
			   int order = 100, int key = 0, uint32_t flags = 0)
		{
			MirageModuleDesc d{};
			d.size = sizeof d;
			d.name = name.c_str();
			d.tab = tab.c_str();
			d.description = description.c_str();
			d.order = order;
			d.key = key;
			d.flags = flags;
			d.user = this;
			d.on_enable = [](void* u) { static_cast<Module*>(u)->OnEnable(); };
			d.on_disable = [](void* u) { static_cast<Module*>(u)->OnDisable(); };
			d.on_tick = [](void* u) { static_cast<Module*>(u)->OnTick(); };
			d.on_render = [](void* u) { static_cast<Module*>(u)->OnRender(); };
			d.on_trigger = [](void* u) { static_cast<Module*>(u)->OnTrigger(); };
			d.on_panel = [](void* u) { static_cast<Module*>(u)->OnPanel(); };
			handle_ = Api().module_register(Mod(), &d);
		}
		virtual ~Module() = default;
		Module(const Module&) = delete;
		Module& operator=(const Module&) = delete;

		/// @brief Handle a module being enabled on the thread that switched it.
		virtual void OnEnable() {}
		/// @brief Undo module changes on disable or unload.
		virtual void OnDisable() {}
		/// @brief Run enabled game work on the engine's tick thread.
		virtual void OnTick() {}
		/// @brief Draw the enabled module's UI on the render thread.
		virtual void OnRender() {}
		/// @brief Run an action module after activation by its button or key.
		virtual void OnTrigger() {}
		/// @brief Draw render-thread widgets below the module's settings while the panel is open.
		virtual void OnPanel() {}

		bool Enabled() const { return handle_ && Api().module_enabled(handle_) != 0; }
		void SetEnabled(bool on) { if (handle_) Api().module_set_enabled(handle_, on ? 1 : 0); }
		bool Registered() const { return handle_ != nullptr; }
		MirageModule* Handle() const { return handle_; }

	private:
		MirageModule* handle_ = nullptr;
	};

	// ---- Settings --------------------------------------------------------------------------------------------------
	/// @brief Base for a mod-owned setting wrapper backed by a loader-owned handle.
	class Setting
	{
	public:
		MirageSetting* Handle() const { return handle_; }
		bool Valid() const { return handle_ != nullptr; }

	protected:
		MirageSetting* handle_ = nullptr;
	};

	/// @brief Boolean setting displayed as a checkbox.
	class Checkbox : public Setting
	{
	public:
		Checkbox(Module* owner, const std::string& name, bool value = false, const std::string& tooltip = {})
		{
			handle_ = Api().setting_checkbox(owner->Handle(), name.c_str(), value ? 1 : 0, tooltip.c_str());
		}
		bool Get() const { return handle_ && Api().setting_get_int(handle_) != 0; }
		operator bool() const { return Get(); }
		void Set(bool v) { if (handle_) Api().setting_set_int(handle_, v ? 1 : 0); }
	};

	/// @brief Floating-point slider setting.
	class Slider : public Setting
	{
	public:
		Slider(Module* owner, const std::string& name, float value, float min, float max,
			   const std::string& format = "%.2f", const std::string& tooltip = {})
		{
			handle_ = Api().setting_slider(owner->Handle(), name.c_str(), value, min, max, format.c_str(),
										   tooltip.c_str());
		}
		float Get() const { return handle_ ? Api().setting_get_float(handle_) : 0.f; }
		operator float() const { return Get(); }
		void Set(float v) { if (handle_) Api().setting_set_float(handle_, v); }
	};

	/// @brief Integer slider setting.
	class SliderInt : public Setting
	{
	public:
		SliderInt(Module* owner, const std::string& name, int value, int min, int max, const std::string& tooltip = {})
		{
			handle_ = Api().setting_slider_int(owner->Handle(), name.c_str(), value, min, max, tooltip.c_str());
		}
		int Get() const { return handle_ ? Api().setting_get_int(handle_) : 0; }
		operator int() const { return Get(); }
		void Set(int v) { if (handle_) Api().setting_set_int(handle_, v); }
	};

	/// @brief UTF-8 text setting.
	class Text : public Setting
	{
	public:
		Text(Module* owner, const std::string& name, const std::string& value = {}, const std::string& tooltip = {})
		{
			handle_ = Api().setting_text(owner->Handle(), name.c_str(), value.c_str(), tooltip.c_str());
		}
		std::string Get() const
		{
			if (!handle_) return {};
			const uint32_t n = Api().setting_get_text(handle_, nullptr, 0);
			std::string s(n + 1, '\0');
			Api().setting_get_text(handle_, s.data(), n + 1);
			s.resize(n);
			return s;
		}
		void Set(const std::string& v) { if (handle_) Api().setting_set_text(handle_, v.c_str()); }
	};

	/// @brief Configurable key whose held state the mod can query.
	class KeyHold : public Setting
	{
	public:
		KeyHold(Module* owner, const std::string& name, int vk = 0, const std::string& tooltip = {})
		{
			handle_ = Api().setting_key(owner->Handle(), name.c_str(), vk, tooltip.c_str());
		}
		bool Down() const { return handle_ && Api().key_down(handle_) != 0; }
		int Key() const { return handle_ ? Api().setting_get_int(handle_) : 0; }
	};

	// ---- Game values (step 6): what object_get / call_get return, as C++ types ---------------------------------------
	class Object;
	namespace detail
	{
		template <class T>
		T FromValue(const MirageValue& v);
		template <class T>
		MirageValue ToValue(const T& x)
		{
			MirageValue v{};
			if constexpr (std::is_same_v<T, bool>) {
				v.type = MIRAGE_VALUE_BOOL;
				v.i = x ? 1 : 0;
			} else if constexpr (std::is_integral_v<T> || std::is_enum_v<T>) {
				v.type = MIRAGE_VALUE_INT;
				v.i = static_cast<int32_t>(x);
			} else if constexpr (std::is_floating_point_v<T>) {
				v.type = MIRAGE_VALUE_FLOAT;
				v.f = static_cast<float>(x);
			} else if constexpr (std::is_same_v<T, std::string>) {
				v.type = MIRAGE_VALUE_TEXT;
				const std::size_t n = x.size() < sizeof v.text - 1 ? x.size() : sizeof v.text - 1;
				for (std::size_t i = 0; i < n; ++i) v.text[i] = x[i];
			} else {
				static_assert(std::is_same_v<T, Object>, "a bool, number, std::string or mirage::Object");
				v.type = MIRAGE_VALUE_OBJECT;
				v.o = x.Handle();
			}
			return v;
		}
	}

	// A game object: an Actor, a Controller, ... Not owned: look it up again rather than keep it across ticks.
	//     mirage::Object pawn = mirage::Object::Pawn();
	//     if (pawn) pawn.Set("Location.Z", pawn.Get<float>("Location.Z") + 100.f);
	/// @ingroup mirage_cpp_api
	/// @brief Non-owning wrapper for a reflected engine object.
	/// @warning Use on the game thread. Reacquire the object after a level load
	/// or on the next tick. Use the ABI handle functions to track object identity.
	/// @see MirageHandle
	class Object
	{
	public:
		Object() = default;
		explicit Object(MirageObject* o) : o_(o) {}
		static Object Pawn() { return Object(Api().player_pawn()); }
		static Object Controller() { return Object(Api().player_controller()); }
		static Object World() { return Object(Api().world_info()); }
		static Object Find(const std::string& fullName) { return Object(Api().object_find(fullName.c_str())); }

		explicit operator bool() const { return o_ != nullptr; }
		bool operator==(const Object& other) const { return o_ == other.o_; }
		MirageObject* Handle() const { return o_; }

		// A property, or a member of a struct in it ("Location.Z"): T is bool, a number, std::string or Object.
		// Missing or of another kind: T{}.
		template <class T>
		T Get(const std::string& path) const
		{
			MirageValue v{};
			if (!o_ || !Api().object_get(o_, path.c_str(), &v)) return T{};
			return detail::FromValue<T>(v);
		}
		template <class T>
		bool Set(const std::string& path, const T& x) const
		{
			const MirageValue v = detail::ToValue(x);
			return o_ && Api().object_set(o_, path.c_str(), &v) != 0;
		}
		std::string Name() const { return Text(Api().object_name); }
		std::string ClassName() const { return Text(Api().object_class_name); }
		bool IsA(const std::string& className) const { return o_ && Api().object_is_a(o_, className.c_str()) != 0; }

	private:
		std::string Text(uint32_t(MIRAGE_CALL* fn)(MirageObject*, char*, uint32_t)) const
		{
			char buffer[256];
			if (!o_) return {};
			fn(o_, buffer, sizeof buffer);
			return buffer;
		}
		MirageObject* o_ = nullptr;
	};

	namespace detail
	{
		template <class T>
		T FromValue(const MirageValue& v)
		{
			if constexpr (std::is_same_v<T, bool>) {
				return v.i != 0;
			} else if constexpr (std::is_integral_v<T> || std::is_enum_v<T>) {
				return static_cast<T>(v.type == MIRAGE_VALUE_FLOAT ? static_cast<int32_t>(v.f) : v.i);
			} else if constexpr (std::is_floating_point_v<T>) {
				return static_cast<T>(v.type == MIRAGE_VALUE_FLOAT ? v.f : static_cast<float>(v.i));
			} else if constexpr (std::is_same_v<T, std::string>) {
				return std::string(v.text);
			} else {
				static_assert(std::is_same_v<T, Object>, "a bool, number, std::string or mirage::Object");
				return Object(v.o);
			}
		}
	}

	// A call of a game function, in a hook: its object, its parameters ("NewLocation.Z", "ReturnValue")
	/// @ingroup mirage_cpp_api
	/// @brief View of reflected function parameters and results.
	/// @note A hook's call is borrowed and available for the duration of its callback.
	class Call
	{
	public:
		explicit Call(MirageCall* c) : c_(c) {}
		Object Self() const { return Object(Api().call_object(c_)); }
		MirageObject* ObjectHandle() const { return Api().call_object(c_); }	// For mirage::sdk::As<T>
		std::string Function() const { return Api().call_function(c_); }
		void Skip() const { Api().call_skip(c_); }
		template <class T>
		T Get(const std::string& path) const
		{
			MirageValue v{};
			if (!Api().call_get(c_, path.c_str(), &v)) return T{};
			return detail::FromValue<T>(v);
		}
		template <class T>
		bool Set(const std::string& path, const T& x) const
		{
			const MirageValue v = detail::ToValue(x);
			return Api().call_set(c_, path.c_str(), &v) != 0;
		}

	private:
		MirageCall* c_;
	};

	// ---- Events and hooks (step 6). Removed when the mod unloads; Remove() takes one off earlier. --------------------
	/// @brief Registration wrapper for a callback that can remove itself.
	class Hooked
	{
	public:
		virtual ~Hooked() = default;
		virtual void Remove() = 0;
	};
	namespace detail
	{
		inline std::vector<std::unique_ptr<Hooked>>& Callbacks()
		{
			static std::vector<std::unique_ptr<Hooked>> c;
			return c;
		}
		struct EventCallback final : Hooked
		{
			std::function<void(const MirageEvent&)> fn;
			MirageSubscription* sub = nullptr;
			void Remove() override
			{
				if (sub) ::mirage::Api().event_unsubscribe(sub);
				sub = nullptr;
			}
		};
		struct HookCallback final : Hooked
		{
			std::function<void(Call&)> fn;
			MirageHook* hook = nullptr;
			void Remove() override
			{
				if (hook) ::mirage::Api().hook_remove(hook);
				hook = nullptr;
			}
		};
	}

	// MIRAGE_EVENT_TICK, _LEVEL_LOAD, _DEATH, _PLAYER_STATE, _KEY (api.h says what comes with each). nullptr if it fails.
	inline Hooked* On(int32_t event, std::function<void(const MirageEvent&)> fn)
	{
		auto c = std::make_unique<detail::EventCallback>();
		c->fn = std::move(fn);
		c->sub = Api().event_subscribe(Mod(), event, [](void* u, const MirageEvent* e) {
			static_cast<detail::EventCallback*>(u)->fn(*e);
		}, c.get());
		if (!c->sub) return nullptr;
		detail::Callbacks().push_back(std::move(c));
		return detail::Callbacks().back().get();
	}

	// A game function by path ("Engine.Actor.SetLocation"); when: MIRAGE_HOOK_BEFORE / _AFTER / _REPLACE; higher
	// priority runs first. nullptr if it can't be hooked (the log says why).
	inline Hooked* Hook(const std::string& function, int32_t when, int32_t priority, std::function<void(Call&)> fn)
	{
		auto c = std::make_unique<detail::HookCallback>();
		c->fn = std::move(fn);
		c->hook = Api().hook_function(Mod(), function.c_str(), when, priority, [](void* u, MirageCall* call) {
			Call wrapped(call);
			static_cast<detail::HookCallback*>(u)->fn(wrapped);
		}, c.get());
		if (!c->hook) return nullptr;
		detail::Callbacks().push_back(std::move(c));
		return detail::Callbacks().back().get();
	}

	// ---- Native code (step 6) ---------------------------------------------------------------------------------------
	// A byte pattern in the game's code ('x' must match, '?' any byte), nullptr if not found
	inline void* FindPattern(const char* pattern, const char* mask) { return Api().find_pattern(pattern, mask); }
	// Detours `target` with `detour`; `original` (a variable that outlives the detour) is what to call for the rest of
	// the chain. Higher priority runs first. Removed when the mod unloads. nullptr if it fails (the log says why).
	//     static int(__thiscall* original)(void*, int);
	//     int __fastcall Mine(void* self, void*, int x) { return original(self, x) * 2; }
	//     mirage::Detour(target, &Mine, 0, &original);
	// (The detour and the original may have different types: a __fastcall detour of a __thiscall function.)
	template <class F, class G>
	MirageDetour* Detour(void* target, F* detour, int32_t priority, G** original)
	{
		return Api().detour_create(Mod(), target, reinterpret_cast<void*>(detour), priority, reinterpret_cast<void**>(original));
	}
	inline void RemoveDetour(MirageDetour* d) { Api().detour_remove(d); }

	// ---- Engine symbols and hooks (the next ten steps' step 2) ------------------------------------------------------
	// The game's functions and globals by name ("ProcessEvent", "StaticLoadObject", "GMalloc"), nullptr if unknown or
	// not found on this game (or on a runtime without the table).
	inline void* Symbol(const char* name)
	{
		return MIRAGE_API_HAS(&Api(), symbol_find) ? Api().symbol_find(name) : nullptr;
	}
	// Detour(Symbol(name), ...) in one call: nullptr if the symbol isn't known. A fault in the detour's own code is
	// survived (the call goes on in `original`), and the mod is stopped and named.
	template <class F, class G>
	MirageDetour* DetourSymbol(const char* symbol, F* detour, int32_t priority, G** original)
	{
		if (!MIRAGE_API_HAS(&Api(), detour_symbol)) return nullptr;
		return Api().detour_symbol(Mod(), symbol, reinterpret_cast<void*>(detour), priority, reinterpret_cast<void**>(original));
	}
	// A hook at any instruction: `callback(user, registers)` runs there and may change the registers (MirageRegisters).
	inline MirageMidHook* MidHook(void* at, MirageMidHookFn callback, void* user = nullptr)
	{
		return MIRAGE_API_HAS(&Api(), mid_hook_create) ? Api().mid_hook_create(Mod(), at, callback, user) : nullptr;
	}
	inline void RemoveMidHook(MirageMidHook* h)
	{
		if (MIRAGE_API_HAS(&Api(), mid_hook_remove)) Api().mid_hook_remove(h);
	}

	// ---- The player and movement (step 4) -----------------------------------------------------------------------------
	// What the player is doing now (MirageMovement: the move, the previous one, velocity); false without a player
	inline bool Movement(MirageMovement& out)
	{
		out.size = sizeof out;
		return MIRAGE_API_HAS(&Api(), movement_get) && Api().movement_get(&out) != 0;
	}

	// ---- Kismet (step 5) -------------------------------------------------------------------------------------------
	// The loaded levels' sequences as JSON (api.h kismet_read has the shape); `level` "": every loaded level's
	inline std::string KismetJson(const std::string& level = {})
	{
		if (!MIRAGE_API_HAS(&Api(), kismet_read)) return "[]";
		std::string out(Api().kismet_read(level.c_str(), nullptr, 0) + 1, '\0');
		out.resize(Api().kismet_read(level.c_str(), out.data(), static_cast<uint32_t>(out.size())));
		return out;
	}

	// Kismet edits (api.h kismet_link): recorded in the open transaction (or one of their own), put back on revert and unload
	inline bool KismetLink(MirageObject* from, const char* output, MirageObject* to, const char* input = nullptr)
	{
		return MIRAGE_API_HAS(&Api(), kismet_link) && Api().kismet_link(Mod(), from, output, to, input) != 0;
	}
	inline bool KismetUnlink(MirageObject* from, const char* output, MirageObject* to, const char* input = nullptr)
	{
		return MIRAGE_API_HAS(&Api(), kismet_unlink) && Api().kismet_unlink(Mod(), from, output, to, input) != 0;
	}
	inline MirageObject* KismetCreate(MirageObject* sequence, const char* className)
	{
		return MIRAGE_API_HAS(&Api(), kismet_create) ? Api().kismet_create(Mod(), sequence, className) : nullptr;
	}

	// Fires a Kismet event as the engine does (api.h kismet_fire); `instigator` null: the player
	inline bool KismetFire(MirageObject* event, const char* output = nullptr, MirageObject* instigator = nullptr)
	{
		return MIRAGE_API_HAS(&Api(), kismet_fire) && Api().kismet_fire(Mod(), event, output, instigator) != 0;
	}
	// The execution trace (api.h kismet_trace): on or off, and the entries since the last read as JSON
	inline void KismetTrace(bool on)
	{
		if (MIRAGE_API_HAS(&Api(), kismet_trace)) Api().kismet_trace(Mod(), on ? 1 : 0);
	}
	inline std::string KismetTraceJson()
	{
		if (!MIRAGE_API_HAS(&Api(), kismet_trace_read)) return "[]";
		for (;;) {
			std::string out(Api().kismet_trace_read(Mod(), nullptr, 0) + 1, '\0');
			const uint32_t n = Api().kismet_trace_read(Mod(), out.data(), static_cast<uint32_t>(out.size()));
			if (n < out.size()) {
				out.resize(n);
				return out;
			}
		}
	}

	// The player's last 256 move transitions as JSON (api.h movement_transitions has the shape)
	inline std::string MovementTransitionsJson()
	{
		if (!MIRAGE_API_HAS(&Api(), movement_transitions)) return "[]";
		std::string out(Api().movement_transitions(nullptr, 0) + 1, '\0');
		out.resize((std::min)(static_cast<std::size_t>(Api().movement_transitions(out.data(), static_cast<uint32_t>(out.size()))), out.size() - 1));
		return out;
	}

	// ---- Physics and world queries (step 6) ----------------------------------------------------------------------------
	inline bool Body(MirageObject* actor, MirageBody& out)
	{
		out.size = sizeof out;
		return MIRAGE_API_HAS(&Api(), physics_body_get) && Api().physics_body_get(actor, &out) != 0;
	}
	inline bool SetBody(MirageObject* actor, MirageBody body, uint32_t fields)
	{
		body.size = sizeof body;
		return MIRAGE_API_HAS(&Api(), physics_body_set) && Api().physics_body_set(Mod(), actor, &body, fields) != 0;
	}
	inline bool Impulse(MirageObject* actor, const float (&impulse)[3], bool velocityChange = false)
	{
		return MIRAGE_API_HAS(&Api(), physics_impulse) && Api().physics_impulse(Mod(), actor, impulse, nullptr, velocityChange ? 1 : 0) != 0;
	}
	inline bool Force(MirageObject* actor, const float (&force)[3])
	{
		return MIRAGE_API_HAS(&Api(), physics_force) && Api().physics_force(Mod(), actor, force, nullptr) != 0;
	}
	inline MirageObject* SpawnProp(const char* mesh, const float (&location)[3], float massScale = 1.f)
	{
		return MIRAGE_API_HAS(&Api(), physics_spawn) ? Api().physics_spawn(Mod(), mesh, location, nullptr, massScale) : nullptr;
	}
	// A joint (api.h physics_joint): `b` null holds `a` to the world
	inline MirageObject* Joint(MirageObject* a, MirageObject* b, const float (&location)[3], int32_t kind = MIRAGE_JOINT_BALL,
							   float breakThreshold = 0.f)
	{
		return MIRAGE_API_HAS(&Api(), physics_joint) ? Api().physics_joint(Mod(), a, b, location, nullptr, kind, breakThreshold) : nullptr;
	}
	// A line trace (or, with extent, a box sweep); true when it hit something (out.hit)
	inline bool Trace(const float (&start)[3], const float (&end)[3], MirageHit& out, uint32_t flags = 0,
					  const float* extent = nullptr, MirageObject* ignore = nullptr)
	{
		out.size = sizeof out;
		return MIRAGE_API_HAS(&Api(), world_trace) && Api().world_trace(Mod(), start, end, extent, flags, ignore, &out) == 1;
	}

	// ---- Triggers (step 7) ---------------------------------------------------------------------------------------------
	// A cylinder trigger (api.h trigger_create); `fn` gets MIRAGE_TRIGGER_ENTER / _LEAVE / _STAY
	inline MirageObject* Trigger(const float (&location)[3], float radius, float height, MirageTriggerFn fn, void* user = nullptr,
								 const char* className = nullptr, bool stay = false)
	{
		if (!MIRAGE_API_HAS(&Api(), trigger_create)) return nullptr;
		MirageTriggerDesc d{};
		d.size = sizeof d;
		d.shape = MIRAGE_SHAPE_CYLINDER;
		for (int i = 0; i < 3; ++i) d.location[i] = location[i];
		d.radius = radius;
		d.height = height;
		d.class_name = className;
		d.stay = stay ? 1 : 0;
		return Api().trigger_create(Mod(), &d, fn, user);
	}

	// ---- Pieces (step 7) -----------------------------------------------------------------------------------------------
	// A swing pole: the bar's middle, the direction the player swings to, the bar's length (api.h piece_create)
	inline MirageObject* SwingPole(const float (&location)[3], int32_t yaw, float length = 200.f, uint32_t flags = 0)
	{
		if (!MIRAGE_API_HAS(&Api(), piece_create)) return nullptr;
		MiragePieceDesc d{};
		d.size = sizeof d;
		d.kind = MIRAGE_PIECE_SWING;
		for (int i = 0; i < 3; ++i) d.location[i] = location[i];
		d.yaw = yaw;
		d.length = length;
		d.flags = flags;
		return Api().piece_create(Mod(), &d);
	}
	// ---- Moves (step 8) ------------------------------------------------------------------------------------------------
	// A move of the mod's own (api.h move_register): its EMovement number, or 0. `fn` gets MIRAGE_MOVE_START / _TICK / _STOP.
	inline int32_t RegisterMove(const char* name, MirageMoveFn fn, void* user = nullptr, const char* behavesAs = nullptr)
	{
		if (!MIRAGE_API_HAS(&Api(), move_register)) return 0;
		MirageMoveDesc d{};
		d.size = sizeof d;
		d.name = name;
		d.behaves_as = behavesAs;
		d.fn = fn;
		d.user = user;
		return Api().move_register(Mod(), &d);
	}
	inline bool StartMove(int32_t move) { return MIRAGE_API_HAS(&Api(), move_start) && Api().move_start(Mod(), move) == 1; }

	// ---- Animation (step 9) --------------------------------------------------------------------------------------------
	// A sequence on a TdPawn's custom animation slot (api.h anim_play)
	inline bool PlayAnim(MirageObject* pawn, const char* sequence, int32_t slot = MIRAGE_ANIM_FULL_BODY, float rate = 1.f,
						 float blendIn = 0.15f, float blendOut = 0.2f, uint32_t flags = 0)
	{
		return MIRAGE_API_HAS(&Api(), anim_play) && Api().anim_play(pawn, slot, sequence, rate, blendIn, blendOut, flags) == 1;
	}
	inline bool StopAnim(MirageObject* pawn, int32_t slot = MIRAGE_ANIM_FULL_BODY, float blendOut = 0.2f)
	{
		return MIRAGE_API_HAS(&Api(), anim_stop) && Api().anim_stop(pawn, slot, blendOut) == 1;
	}

	// ---- Movers (step 7) -----------------------------------------------------------------------------------------------
	// A moving platform, lift or door (api.h mover_create); sent with MoveTo
	inline MirageObject* Mover(const char* mesh, const float (&location)[3], const float (&scale)[3] = {1.f, 1.f, 1.f}, int32_t yaw = 0)
	{
		if (!MIRAGE_API_HAS(&Api(), mover_create)) return nullptr;
		MirageMoverDesc d{};
		d.size = sizeof d;
		d.mesh = mesh;
		for (int i = 0; i < 3; ++i) {
			d.location[i] = location[i];
			d.scale[i] = scale[i];
		}
		d.rotation[1] = yaw;
		return Api().mover_create(Mod(), &d);
	}
	inline bool MoveTo(MirageObject* mover, const float (&location)[3], float seconds)
	{
		return MIRAGE_API_HAS(&Api(), mover_move) && Api().mover_move(mover, location, seconds) == 1;
	}
	inline bool MoverMoving(MirageObject* mover) { return MIRAGE_API_HAS(&Api(), mover_moving) && Api().mover_moving(mover) == 1; }

	// A zipline from `start` (the high end) to `end`
	inline MirageObject* Zipline(const float (&start)[3], const float (&end)[3], float landingStrip = 0.f)
	{
		if (!MIRAGE_API_HAS(&Api(), piece_create)) return nullptr;
		MiragePieceDesc d{};
		d.size = sizeof d;
		d.kind = MIRAGE_PIECE_ZIPLINE;
		for (int i = 0; i < 3; ++i) {
			d.location[i] = start[i];
			d.end[i] = end[i];
		}
		d.landing_strip = landingStrip;
		return Api().piece_create(Mod(), &d);
	}

	// ---- Mod tests (`mirage mod test`) --------------------------------------------------------------------------------
	// A test of the mod's, run by the self-test on the game thread with a level loaded and the mod on: `test()` returns
	// "" when it passed, else why it failed.
	//     mirage::Test("jumps higher", [] { return JumpHeight() > 600.f ? "" : "the jump is normal"; });
	namespace detail
	{
		inline std::vector<std::unique_ptr<std::function<std::string()>>>& Tests()
		{
			static std::vector<std::unique_ptr<std::function<std::string()>>> t;
			return t;
		}
	}
	inline bool Test(const std::string& name, std::function<std::string()> test)
	{
		if (!MIRAGE_API_HAS(&Api(), test_register)) return false;
		detail::Tests().push_back(std::make_unique<std::function<std::string()>>(std::move(test)));
		return Api().test_register(Mod(), name.c_str(), [](void* user, char* message, uint32_t capacity) -> int32_t {
			const std::string why = (*static_cast<std::function<std::string()>*>(user))();
			if (why.empty()) return 1;
			const std::size_t n = why.size() < capacity ? why.size() : capacity - 1;
			for (std::size_t i = 0; i < n; ++i) message[i] = why[i];
			message[n] = 0;
			return 0;
		}, detail::Tests().back().get()) != 0;
	}

	// ---- TAS 2.0 (api.h tas_*) -------------------------------------------------------------------------------------
	/// True when the runtime's TAS engine found its hooks.
	inline bool TasAvailable() { return MIRAGE_API_HAS(&Api(), tas_available) && Api().tas_available() != 0; }
	/// The TAS session: 0 none, 1 recording, 2 playing back.
	inline int32_t TasSession() { return MIRAGE_API_HAS(&Api(), tas_session) ? Api().tas_session() : 0; }
	/// The TAS engine's status as JSON ("{}" without the engine).
	inline std::string TasStatusJson()
	{
		if (!MIRAGE_API_HAS(&Api(), tas_status)) return "{}";
		const uint32_t need = Api().tas_status(nullptr, 0);
		std::string out(need + 1, '\0');
		out.resize((std::min)(static_cast<std::size_t>(Api().tas_status(out.data(), static_cast<uint32_t>(out.size()))), out.size() - 1));
		return out;
	}
	/// Sets the TAS engine's options from JSON.
	inline void TasSetOptionsJson(const std::string& json)
	{
		if (MIRAGE_API_HAS(&Api(), tas_set_options)) Api().tas_set_options(json.c_str());
	}
	/// Runs a MIRAGE_TAS_* command on the game thread; `arg` as that command documents. 0 without the engine.
	inline int32_t TasCommand(int32_t cmd, int64_t arg = 0)
	{
		return MIRAGE_API_HAS(&Api(), tas_command) ? Api().tas_command(cmd, arg) : 0;
	}
	/// Starts recording from `startKind`, with the console command, map or checkpoint that start needs.
	inline void TasRecord(int32_t startKind, const std::string& command = {}, const std::string& map = {}, const std::string& checkpoint = {})
	{
		if (MIRAGE_API_HAS(&Api(), tas_record)) Api().tas_record(startKind, command.c_str(), map.c_str(), checkpoint.c_str());
	}
	/// A number that changes whenever the replay does.
	inline uint64_t TasReplayRevision() { return MIRAGE_API_HAS(&Api(), tas_replay_revision) ? Api().tas_replay_revision() : 0; }
	/// The replay in the .merp format (empty without one).
	inline std::string TasReplayBytes()
	{
		if (!MIRAGE_API_HAS(&Api(), tas_replay_get)) return {};
		const uint32_t sz = Api().tas_replay_get(nullptr, 0);
		if (sz == 0) return {};
		std::string out(sz, '\0');
		Api().tas_replay_get(out.data(), sz);
		return out;
	}
	/// Replaces the replay with .merp `bytes`. True when it was replaced.
	inline bool TasSetReplayBytes(const std::string& bytes)
	{
		return MIRAGE_API_HAS(&Api(), tas_replay_set) && Api().tas_replay_set(bytes.data(), static_cast<uint32_t>(bytes.size())) != 0;
	}
	/// What may desync a playback, as a JSON array ("[]" without the engine).
	inline std::string TasPreflightJson()
	{
		if (!MIRAGE_API_HAS(&Api(), tas_preflight)) return "[]";
		const uint32_t need = Api().tas_preflight(nullptr, 0);
		std::string out(need + 1, '\0');
		out.resize((std::min)(static_cast<std::size_t>(Api().tas_preflight(out.data(), static_cast<uint32_t>(out.size()))), out.size() - 1));
		return out;
	}

	// ---- Registration ----------------------------------------------------------------------------------------------
	namespace detail
	{
		using Factory = std::unique_ptr<Module> (*)();
		inline std::vector<Factory>& Factories()
		{
			static std::vector<Factory> f;
			return f;
		}
		inline std::vector<std::unique_ptr<Module>>& Instances()
		{
			static std::vector<std::unique_ptr<Module>> m;
			return m;
		}
		inline int32_t Load(const MirageApi* api, MirageMod* mod)
		{
			if (!api || api->abi_version < 1) return 1;
			Api() = api;
			Mod() = mod;
			for (Factory make : Factories()) Instances().push_back(make());
			return 0;
		}
		inline void Unload()
		{
			Instances().clear();
			Callbacks().clear();		// The runtime took the hooks off already
		}
	}
}

// Registers a module class (default-constructible, derived from mirage::Module), once, at namespace scope
#define MIRAGE_CONCAT_(a, b) a##b
#define MIRAGE_CONCAT(a, b) MIRAGE_CONCAT_(a, b)
#define MIRAGE_MODULE(T)                                                                                   \
	[[maybe_unused]] static const bool MIRAGE_CONCAT(kMirageRegistered_, T) =                              \
		(::mirage::detail::Factories().push_back(                                                          \
			 []() -> std::unique_ptr<::mirage::Module> { return std::make_unique<T>(); }),                \
		 true);

// The mod's exports: once per mod, in one .cpp file
#define MIRAGE_MOD()                                                                                       \
	MIRAGE_EXTERN_C MIRAGE_EXPORT uint32_t MIRAGE_CALL mirage_mod_abi(void) { return MIRAGE_ABI_VERSION; } \
	MIRAGE_EXTERN_C MIRAGE_EXPORT int32_t MIRAGE_CALL mirage_mod_load(const MirageApi* api, MirageMod* mod) \
	{                                                                                                      \
		return ::mirage::detail::Load(api, mod);                                                           \
	}                                                                                                      \
	MIRAGE_EXTERN_C MIRAGE_EXPORT void MIRAGE_CALL mirage_mod_unload(void) { ::mirage::detail::Unload(); }
