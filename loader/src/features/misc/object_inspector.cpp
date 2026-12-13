// The Object Inspector: the engine's live objects (GObjects) found by class, path or name, and one object at a time
// with its outer chain, its class chain and every property's value, read through the engine's own UProperty objects
// (runtime/reflect). Object references, outers and classes are links: a click inspects that object.
//
// Its Classes tab is the class explorer: every loaded UClass as a tree by what it extends (or a flat list while
// searching), and one class at a time with its base classes, its direct subclasses, the properties it declares (with
// their values in its class default object), its functions and states, and how many instances are alive.
//
// The search and the selected object's rows are read on the game thread (OnTick, while the window is open) and drawn
// on the render thread from snapshots. Retained selections use the same identity handles as mod transactions.

#include "core/module.h"
#include "core/setting.h"
#include "core/tasks.h"
#include "diag.h"
#include "game/game.h"
#include "game/object_query.h"
#include "game/object_ref.h"
#include "game/uobject.h"
#include "gui.h"
#include "features/misc/object_inspector.h"
#include "features/misc/object_inspector_model.h"
#include "features/misc/object_inspector_preview.h"
#include "paths.h"
#include "runtime/engine/call.h"
#include "runtime/changes.h"
#include "runtime/world/layout.h"
#include "runtime/mods/mod_game.h"
#include "runtime/mods/mod_world.h"
#include "runtime/mods/mods.h"
#include "runtime/engine/reflect.h"
#include "sdk/SDK.hpp"
#include "theme.h"
#include "util/glz_compat.h"

#include <fmt/format.h>
#include <IconsFontAwesome6.h>
#include <imgui.h>
#include <spdlog/spdlog.h>
#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <numbers>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace
{
	namespace reflect = mirage::reflect;
	namespace api = mirage::mods::game_api;
	namespace inspector = mirage::inspector;
	using mirage::layout::Kind;

	constexpr std::size_t kMaxResults = 5000;	// A search stops there (GObjects holds ~100k objects)
	constexpr int kPageSize = 32;
	constexpr std::size_t kPropertyPageSize = 24;
	constexpr int kMaxDepth = 8;				// Structs and arrays opened inside each other
	constexpr std::size_t kMaxRows = 2048;

	struct Handle : MirageHandle
	{
		Handle() : MirageHandle{} { size = sizeof(MirageHandle); }
		bool operator==(const Handle& other) const
		{
			return object == other.object && object_class == other.object_class &&
				inspector::EqualIdentity(slot, name_index, name_number, other.slot, other.name_index, other.name_number);
		}
	};

	template<class F>
	bool Guard(const F& read)
	{
		__try {
			read();
			return true;
		} __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION || GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR
			? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
			return false;
		}
	}

	Classes::UObject* Resolve(const Handle& h)
	{
		MirageObject* object = nullptr;
		Guard([&] { object = api::HandleObject(&h); });
		return reinterpret_cast<Classes::UObject*>(object);
	}

	// A handle for an object pointer found in memory (a property, an outer): empty unless it is a live object
	Handle HandleOf(Classes::UObject* object)
	{
		Handle h;
		if (object && Guard([&] { api::ObjectHandle(reinterpret_cast<MirageObject*>(object), &h); }) && Resolve(h)) return h;
		return {};
	}

	template<class T>
	bool ReadBytes(const void* source, T& value)
	{
		return source && Guard([&] { std::memcpy(&value, source, sizeof value); });
	}

	using inspector::Lower;

	struct Result
	{
		Handle handle;
		std::string name;	// "Class Package.Outer.Name"
		float distance = -1.f;
	};

	// One line of the property tree
	struct Row
	{
		int depth = 0;
		std::string key;		// The path from the object ("Location.X", "Controllers[2]"): what opening a row remembers
		std::string name, type, value;
		std::uint32_t offset = 0;
		Handle link;			// An object the value refers to
		bool children = false;	// A struct or an array: can be opened
		int count = 0;
		std::string declaring, defaultValue, readOnly;
		bool hasDefault = false;
		MirageValue scalar{};
		std::vector<MirageValue> components;
		std::vector<std::string> choices;
		Kind kind = Kind::Unknown;
	};

	struct Link
	{
		std::string label;
		Handle handle;
	};

	// What the window shows, built on the game thread
	struct View
	{
		Handle selected;
		bool alive = false;
		std::string fullName, address, classPath, stableTag;
		inspector::Target target = inspector::Target::Named;
		std::vector<Link> outers, classes;	// The outer chain (innermost first), the class and what it extends
		Link archetype;
		std::vector<Row> rows;
		std::vector<Row> watched;
		std::size_t propertyCount = 0, propertyPage = 0;
	};

	std::mutex g_lock;
	std::string g_query;				// The search the render thread asked for
	bool g_search = false, g_skipDefaults = true;
	std::vector<Result> g_results;
	std::string g_searchStatus;
	Handle g_selected;
	std::vector<Handle> g_back;			// Objects inspected before the selected one
	std::set<std::string> g_open;		// Rows opened (their keys)
	std::unordered_map<std::string, int> g_pages;
	std::string g_filter, g_actorClass, g_actorTag, g_actorName;
	bool g_subclasses = true, g_sortDistance = true, g_changedOnly = false, g_readProperties = false;
	float g_radius = 0.f;
	std::size_t g_propertyPage = 0;
	std::vector<Link> g_history, g_pins;
	std::atomic<bool> g_visible{false};
	std::atomic<unsigned> g_generation{0};
	bool g_dirty = true;
	bool g_readWatch = false;
	std::map<std::string, std::set<std::string>> g_watch;
	std::map<std::string, std::deque<float>> g_samples;
	Handle g_sampleObject;
	struct Frozen { Handle target; std::string path; MirageValue value; int transaction; };
	std::vector<Frozen> g_frozen;
	std::atomic<bool> g_hasFrozen{false};
	std::string g_status;
	const std::string kOwner = "mirage.object-inspector";
	enum class QuickPick { None, Pawn, Controller, World, Crosshair };
	QuickPick g_pick = QuickPick::None;
	View g_view;
	bool g_readPreview = false, g_outline = true;
	std::vector<inspector::PreviewAsset> g_assets;
	inspector::PreviewAsset g_previewAsset;
	tasks::Task<inspector::PreviewModel> g_preview;
	bool g_hasOutline = false;
	std::atomic<bool> g_invalidateVisuals{false};

	// The class explorer: every loaded class, linked to what it extends
	struct ClassEntry
	{
		Handle handle;
		std::string name, path;			// "TdPawn", "TdGame.TdPawn"
		int super = -1;					// Index of what it extends in g_classes (-1: a root, or its base isn't loaded)
		std::vector<int> children;		// What extends it directly, by name
	};

	struct Function
	{
		std::string name, flags;		// "Tick", "native, event"
	};

	struct Callable
	{
		Handle handle;
		std::string signature, unavailable, name;
		std::vector<mirage::layout::Property> parameters;
	};
	struct Argument
	{
		bool toggle = false;
		int integer = 0;
		float values[3]{};
		Handle object;
		std::string objectLabel;
	};
	std::vector<Callable> g_functions;
std::vector<int> g_functionRows; // The function picker's matches: indices into g_functions, rebuilt each frame
	Handle g_functionTarget;
	bool g_readFunctions = false;

	// The selected class, built on the game thread when the selection changes
	struct ClassView
	{
		Handle handle;
		bool alive = false;
		std::string path, package;
		int size = 0, instances = 0, inherited = 0;
		std::vector<Link> supers, subclasses;
		Link defaults;					// The class default object
		std::vector<Row> declared;		// Properties it declares, with the default object's values
		std::vector<Function> functions;
		std::vector<std::string> states;
	};

	std::vector<ClassEntry> g_classes;
	std::string g_classStatus;
	bool g_loadClasses = false;			// The render thread asks for the list (again)
	Handle g_class;						// The selected class
	ClassView g_classView;

	// ---- Game thread ------------------------------------------------------------------------------------------------

	std::string Label(const Handle& h)
	{
		const auto* object = Resolve(h);
		std::string label = "(none)";
		if (object) Guard([&] { label = object->GetFullName(); });
		return label;
	}

	// A class first ("TdPawn", "Engine.Actor"), then a path ("TdGame.Default__TdPawn"), then part of a name
	void Search(const std::string& query, bool skipDefaults, std::vector<Result>& out, std::string& status)
	{
		out.clear();
		auto add = [&](Classes::UObject* o, float distance = -1.f) {
			if (out.size() >= kMaxResults || (skipDefaults && game::IsDefaultObject(o))) return;
			if (const Handle h = HandleOf(o); h.object) out.push_back({h, o->GetFullName(), distance});
		};
		if (query.empty()) {
			const auto* pawn = game::Pawn();
			const auto* cls = g_actorClass.empty() ? nullptr : game::FindClass(g_actorClass);
			if (!g_actorClass.empty() && !cls) { status = "Actor class not found"; return; }
			if (!pawn && g_radius > 0.f) { status = "Distance needs a player pawn"; return; }
			const std::string name = Lower(g_actorName), tag = Lower(g_actorTag);
			for (Classes::AActor* a : game::ActorsInPlay()) {
				if (a->bDeleteMe || (cls && !(g_subclasses ? game::IsA(a, cls) : a->Class == cls))) continue;
				if ((!tag.empty() && Lower(a->Tag.GetName()) != tag) ||
					(!name.empty() && Lower(a->GetName()).find(name) == std::string::npos)) continue;
				const float distance = pawn ? std::hypot(a->Location.X - pawn->Location.X,
					a->Location.Y - pawn->Location.Y, a->Location.Z - pawn->Location.Z) : -1.f;
				if (g_radius > 0.f && distance > g_radius) continue;
				add(a, distance);
			}
			status = fmt::format("{} actors in play", out.size());
		} else if (Classes::UClass* cls = game::FindClass(query, game::Freshness::Exact)) {
			for (Classes::UObject* o : game::ObjectsOf(cls, game::Freshness::Exact)) add(o);
			status = fmt::format("{} objects of class {}", out.size(), cls->GetName());
		} else if (Classes::UObject* found = game::FindByPath(query, game::Freshness::Exact)) {
			out.push_back({HandleOf(found), found->GetFullName()});
			status = "found by path";
		} else {
			const std::string needle = Lower(query);
			auto& objects = Classes::UObject::GetGlobalObjects();
			for (std::size_t i = 0; i < objects.Num() && out.size() < kMaxResults; ++i)
				if (Classes::UObject* o = objects.GetByIndex(i); o && Lower(o->GetName()).find(needle) != std::string::npos) add(o);
			status = fmt::format("{} objects named like \"{}\"", out.size(), query);
		}
		if (out.size() >= kMaxResults) status += fmt::format(" (the first {})", kMaxResults);
		std::sort(out.begin(), out.end(), [](const Result& a, const Result& b) {
			if (g_sortDistance && a.distance != b.distance) return a.distance < b.distance;
			return a.name < b.name;
		});
	}

	std::string TypeOf(const reflect::Member& m)
	{
		std::string type = mirage::layout::KindName(m.kind);
		if (m.structType) type += " " + reflect::NameOf(m.structType);
		if (m.objectClass) type += " " + reflect::NameOf(m.objectClass);
		if (m.kind == Kind::Array && m.inner) type += "<" + TypeOf(*m.inner) + ">";
		if (m.arrayDim > 1) type += fmt::format("[{}]", m.arrayDim);
		return type;
	}

	std::vector<const reflect::Member*> Members(Classes::UStruct* type)
	{
		std::vector<const reflect::Member*> members = reflect::List(type);
		std::sort(members.begin(), members.end(), [](const auto* a, const auto* b) {
			return a->offset != b->offset ? a->offset < b->offset : a->boolMask < b->boolMask;
		});
		return members;
	}

	bool LayoutFits(const reflect::Member& m, std::size_t capacity)
	{
		if (!inspector::FitsExtent(capacity, m.offset, m.elementSize, m.arrayDim)) return false;
		switch (m.kind) {
		case Kind::Byte: return m.elementSize == 1;
		case Kind::Bool: return m.elementSize == 4 && m.boolMask && !(m.boolMask & (m.boolMask - 1));
		case Kind::Int: case Kind::Float: case Kind::Object: case Kind::Class: case Kind::Component:
			return m.elementSize == 4;
		case Kind::Name: return m.elementSize == sizeof(Classes::FName);
		case Kind::Str: case Kind::Array: return m.elementSize == sizeof(reflect::ArrayHeader);
		case Kind::Struct: return m.structType && m.structType->PropertySize > 0 &&
			static_cast<std::uint32_t>(m.structType->PropertySize) <= m.elementSize;
		default: return false;
		}
	}

	reflect::Value VisualField(Classes::UObject* object, const char* name)
	{
		const auto field = reflect::Resolve(object->Class, object, name);
		return field && field.member->arrayDim == 1 && LayoutFits(*field.member, std::max(0, object->Class->PropertySize))
			? field : reflect::Value{};
	}

	bool ReadFlag(Classes::UObject* object, const char* name)
	{
		const auto field = VisualField(object, name);
		return field && field.member->kind == Kind::Bool && reflect::GetInt(field) != 0;
	}

	template<class T>
	bool ReadVisualStruct(Classes::UObject* object, const char* fieldName, const char* structName, T& out)
	{
		const auto field = VisualField(object, fieldName);
		return field && field.member->kind == Kind::Struct && field.member->elementSize == sizeof(T) &&
			reflect::NameOf(field.member->structType) == structName && ReadBytes(field.address, out);
	}

	struct SelectionVisuals
	{
		std::vector<inspector::PreviewAsset> assets;
		inspector::OutlineBounds meshBounds, fallbackBounds;
		std::optional<rmath::Mat4> staticPlacement;
		unsigned boundedMeshes = 0;
	};

	inspector::PreviewAsset MeshAsset(Classes::UObject* object)
	{
		if (!object) return {};
		if (game::IsA(object, Classes::UStaticMesh::StaticClass())) return {object->GetPathName(), false};
		if (game::IsA(object, Classes::USkeletalMesh::StaticClass())) return {object->GetPathName(), true};
		return {};
	}

	void ReadComponentVisuals(SelectionVisuals& result, Classes::UObject* component, bool findModels, bool outline)
	{
		if (!component || !game::IsA(component, Classes::UPrimitiveComponent::StaticClass())) return;
		const bool rigid = game::IsA(component, Classes::UStaticMeshComponent::StaticClass());
		const bool skinned = game::IsA(component, Classes::USkeletalMeshComponent::StaticClass());
		inspector::PreviewAsset asset;
		if (findModels && (rigid || skinned)) {
			const auto mesh = VisualField(component, rigid ? "StaticMesh" : "SkeletalMesh");
			asset = MeshAsset(Resolve(HandleOf(reflect::GetObj(mesh))));
			if (!asset.path.empty() && result.assets.size() < 16 && std::ranges::find(result.assets, asset) == result.assets.end())
				result.assets.push_back(asset);
		}
		if (!outline || !ReadFlag(component, "bAttached")) return;
		Classes::FBoxSphereBounds bounds{};
		if (!ReadVisualStruct(component, "Bounds", "BoxSphereBounds", bounds)) return;
		const auto& p = bounds.Origin;
		const auto& e = bounds.BoxExtent;
		if (!(rigid || skinned) || ReadFlag(component, "HiddenGame")) {
			result.fallbackBounds.Include({p.X, p.Y, p.Z}, {e.X, e.Y, e.Z});
			return;
		}
		result.meshBounds.Include({p.X, p.Y, p.Z}, {e.X, e.Y, e.Z});
		++result.boundedMeshes;
		if (rigid && !asset.path.empty() && asset == g_previewAsset && result.boundedMeshes == 1) {
			rmath::Mat4 transform{};
			if (ReadVisualStruct(component, "LocalToWorld", "Matrix", transform)) result.staticPlacement = transform;
		}
	}

	SelectionVisuals ReadVisuals(Classes::UObject* object, bool findModels, bool outline)
	{
		SelectionVisuals result;
		if (game::IsA(object, Classes::AActor::StaticClass())) {
			const auto components = VisualField(object, "AllComponents");
			if (components && components.member->kind == Kind::Array && components.member->inner &&
				components.member->inner->elementSize == sizeof(void*) &&
				(components.member->inner->kind == Kind::Component || components.member->inner->kind == Kind::Object)) {
				reflect::ArrayHeader array{};
				if (ReadBytes(components.address, array) && array.data && array.count > 0 && array.count <= array.max) {
					for (int i = 0; i < std::min(array.count, 64); ++i) {
						Classes::UObject* component = nullptr;
						if (ReadBytes(array.data + i * sizeof(component), component))
							ReadComponentVisuals(result, Resolve(HandleOf(component)), findModels, outline);
					}
				}
			}
			if (outline && !result.meshBounds.valid && !result.fallbackBounds.valid) {
				const auto collision = VisualField(object, "CollisionComponent");
				ReadComponentVisuals(result, Resolve(HandleOf(reflect::GetObj(collision))), false, true);
			}
		} else {
			ReadComponentVisuals(result, object, findModels, outline);
			if (findModels && result.assets.empty()) {
				auto asset = MeshAsset(object);
				if (!asset.path.empty()) result.assets.push_back(std::move(asset));
			}
		}
		return result;
	}

	void ClearOutline()
	{
		if (std::exchange(g_hasOutline, false)) mirage::mods::world::SetInspectorOutline({});
	}

	void ClearPreview()
	{
		g_preview.Cancel();
		g_preview = {};
		g_previewAsset = {};
		g_assets.clear();
	}

	void InvalidateVisuals()
	{
		g_invalidateVisuals.store(true);
		mirage::mods::world::SetInspectorOutline({});
	}

	void UpdateVisuals()
	{
		auto* object = Resolve(g_selected);
		if (!object) {
			ClearPreview();
			ClearOutline();
			return;
		}
		SelectionVisuals visuals;
		const bool keepModels = g_readPreview || (!g_previewAsset.path.empty() && g_outline);
		{
			diag::ExpectedFault expected;
			Guard([&] { visuals = ReadVisuals(object, keepModels, g_outline); });
		}
		g_assets = std::move(visuals.assets);
		if (std::ranges::find(g_assets, g_previewAsset) == g_assets.end() && !g_previewAsset.path.empty()) {
			g_preview.Cancel();
			g_preview = {};
			g_previewAsset = {};
		}
		const auto& bounds = visuals.meshBounds.valid ? visuals.meshBounds : visuals.fallbackBounds;
		if (!bounds.valid) {
			ClearOutline();
			return;
		}
		rmesh::MeshData outline;
		const auto* model = g_preview.Result();
		if (visuals.boundedMeshes == 1 && visuals.staticPlacement && model && model->edges.size() <= 4096) {
			outline.lines.reserve(model->edges.size());
			for (const auto& edge : model->edges) {
				const auto p = rmath::TransformPoint(*visuals.staticPlacement, {edge.x, edge.y, edge.z});
				if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) ||
					std::max({std::abs(p.x), std::abs(p.y), std::abs(p.z)}) >= 1e7f) {
					outline.lines.clear();
					break;
				}
				outline.lines.push_back({p.x, p.y, p.z, inspector::kSelectionColor});
			}
		}
		if (outline.lines.empty()) {
			rmesh::Builder builder(outline);
			builder.SetStyle({inspector::kSelectionColor, false, true, inspector::kSelectionColor});
			builder.Box(rmath::Translation((bounds.high + bounds.low) * 0.5f), (bounds.high - bounds.low) * 0.5f);
		}
		g_hasOutline = true;
		mirage::mods::world::SetInspectorOutline(std::move(outline.lines));
	}

	std::string TextPreview(const std::uint8_t* address, Kind kind)
	{
		if (kind == Kind::Name) {
			Classes::FName name{};
			std::string text;
			if (ReadBytes(address, name) && Guard([&] { text = name.GetName(); })) return text.substr(0, 256);
			return "Unreadable name";
		}
		reflect::ArrayHeader header{};
		if (!ReadBytes(address, header) || header.count < 0 || header.max < header.count || (header.count && !header.data))
			return "Unreadable string";
		if (header.count <= 1) return {};
		wchar_t text[128]{};
		const int count = std::min(header.count - 1, static_cast<int>(std::size(text)));
		if (!Guard([&] { std::memcpy(text, header.data, count * sizeof(wchar_t)); })) return "Unreadable string";
		char utf8[512]{};
		const int size = WideCharToMultiByte(CP_UTF8, 0, text, count, utf8, sizeof utf8, nullptr, nullptr);
		return std::string(utf8, size) + (count < header.count - 1 ? "…" : "");
	}

	std::string ReadOnly(const reflect::Member& m)
	{
		if (m.flags & 0x2) return "Const property";
		if (m.flags & 0x1000) return "Native-only property";
		if (m.flags & (0x4000 | 0x40000)) return "Config property";
		if (m.flags & 0x20000) return "Read-only property";
		return {};
	}

	int PageStart(const Row& row)
	{
		const auto it = g_pages.find(row.key);
		return it == g_pages.end() ? 0 : std::clamp(it->second, 0, (row.count - 1) / kPageSize) * kPageSize;
	}

	void AddRows(std::vector<Row>& rows, const reflect::Member& m, std::uint8_t* base, std::size_t capacity,
		const std::string& name, const std::string& key, int depth, std::string_view restriction = {});

	// One value (an element of a static array is its own value): the row, and its children when it is open
	void AddValue(std::vector<Row>& rows, const reflect::Member& m, std::uint8_t* address, const std::string& name,
				  const std::string& key, int depth, std::string_view restriction)
	{
		if (rows.size() >= kMaxRows) return;
		Row row{depth, key, name, TypeOf(m)};
		row.kind = m.kind;
		row.readOnly = restriction;
		const bool open = depth < kMaxDepth && g_open.contains(key);
		switch (m.kind) {
		case Kind::Byte: {
			std::uint8_t byte{};
			if (!ReadBytes(address, byte)) break;
			row.scalar.type = MIRAGE_VALUE_INT;
			row.scalar.i = byte;
			row.value = std::to_string(byte);
			if (m.declaration) Guard([&] {
				const auto* prop = static_cast<const Classes::UByteProperty*>(m.declaration);
				if (!prop->Enum || prop->Enum->Names.Num() > 256) return;
				for (std::size_t i = 0; i < prop->Enum->Names.Num(); ++i)
					row.choices.push_back(prop->Enum->Names[i].GetName());
				if (!row.choices.empty() && row.choices.back().ends_with("_MAX")) row.choices.pop_back();
				row.value = inspector::EnumLabel(byte, row.choices);
			});
			break;
		}
		case Kind::Int: case Kind::Bool: {
			std::uint32_t bits{};
			if (!ReadBytes(address, bits)) break;
			row.scalar.type = m.kind == Kind::Bool ? MIRAGE_VALUE_BOOL : MIRAGE_VALUE_INT;
			row.scalar.i = m.kind == Kind::Bool ? (bits & m.boolMask) != 0 : static_cast<std::int32_t>(bits);
			row.value = m.kind == Kind::Bool ? (row.scalar.i ? "true" : "false") : std::to_string(row.scalar.i);
			break;
		}
		case Kind::Float:
			if (ReadBytes(address, row.scalar.f)) { row.scalar.type = MIRAGE_VALUE_FLOAT; row.value = fmt::format("{:g}", row.scalar.f); }
			break;
		case Kind::Name:
		case Kind::Str: row.value = TextPreview(address, m.kind); row.readOnly = "Text preview"; break;
		case Kind::Object:
		case Kind::Class:
		case Kind::Component: {
			Classes::UObject* o = nullptr;
			if (!ReadBytes(address, o)) break;
			row.link = HandleOf(o);
			row.value = !o ? "None" : row.link.object ? Label(row.link) : "<destroyed>";
			row.readOnly = "Object reference";
			break;
		}
		case Kind::Struct: {
			row.children = m.structType != nullptr;
			row.value = "{...}";
			const std::string type = m.structType->GetName();
			if (type == "Vector" || type == "Rotator" || type == "Color" || type == "LinearColor") {
				const auto names = type == "Vector" ? std::vector{"X", "Y", "Z"} : type == "Rotator" ?
					std::vector{"Pitch", "Yaw", "Roll"} : std::vector{"R", "G", "B", "A"};
				std::string composite;
				for (const char* part : names) {
					const auto* member = reflect::Find(m.structType, part);
					if (!member || !LayoutFits(*member, m.elementSize)) { composite.clear(); break; }
					std::vector<Row> values;
					AddValue(values, *member, address + member->offset, part, key + "." + part, kMaxDepth, restriction);
					if (values.empty()) break;
					composite += (composite.empty() ? "" : ", ") + std::string(part) + "=" + values.front().value;
					if ((type == "Vector" || type == "Rotator") && values.front().scalar.type && values.front().readOnly.empty() &&
						ReadOnly(*member).empty()) row.components.push_back(values.front().scalar);
				}
				if (!composite.empty()) row.value = std::move(composite);
			}
			rows.push_back(row);
			if (open && m.structType)
				for (const reflect::Member* c : Members(m.structType))
					AddRows(rows, *c, address, m.elementSize, c->name, key + "." + c->name, depth + 1, restriction);
			return;
		}
		case Kind::Array: {
			reflect::ArrayHeader header{};
			if (!ReadBytes(address, header) || header.count < 0 || header.count > header.max ||
				(header.count && !header.data)) break;
			row.children = m.inner && LayoutFits(*m.inner, m.inner->elementSize) && header.count > 0 &&
				static_cast<std::uint64_t>(header.count) * m.inner->elementSize <= UINT32_MAX;
			row.count = header.count;
			row.value = fmt::format("{} element(s)", header.count);
			rows.push_back(row);
			if (open && row.children)
				for (int i = PageStart(row), n = i + std::min(kPageSize, row.count - i); i < n; ++i)
					AddValue(rows, *m.inner, header.data + static_cast<std::size_t>(i) * m.inner->elementSize,
						fmt::format("[{}]", i), fmt::format("{}[{}]", key, i), depth + 1, "Array elements are read-only");
			return;
		}
		default: break;
		}
		if (row.value.empty() && m.kind != Kind::Str) row.readOnly = row.value = "Property value could not be read";
		rows.push_back(std::move(row));
	}

	// Re-resolve every segment at the point of use. An array index can move or be reused between ticks.
	reflect::Value CheckedValue(Classes::UObject* object, std::string_view path, bool writable)
	{
		if (!object || !object->Class || path.empty() || path.find('[') != std::string_view::npos ||
			(writable && game::IsDefaultObject(object))) return {};
		Classes::UStruct* type = object->Class;
		auto* memory = reinterpret_cast<std::uint8_t*>(object);
		std::size_t extent = std::max(0, type->PropertySize);
		while (!path.empty()) {
			const auto dot = path.find('.');
			const auto* member = reflect::Find(type, path.substr(0, dot));
			if (!member || member->arrayDim != 1 || !LayoutFits(*member, extent) ||
				(writable && !ReadOnly(*member).empty())) return {};
			memory += member->offset;
			if (dot == std::string_view::npos) return {member, memory};
			if (member->kind != Kind::Struct) return {};
			extent = member->elementSize;
			type = member->structType;
			path.remove_prefix(dot + 1);
		}
		return {};
	}

	bool Store(const Handle& handle, const std::string& path, const MirageValue& value)
	{
		bool stored = false;
		return Guard([&] {
			const auto target = CheckedValue(Resolve(handle), path, true);
			if (!target) return;
			switch (target.member->kind) {
			case Kind::Float:
				if (value.type == MIRAGE_VALUE_FLOAT && std::isfinite(value.f)) stored = reflect::SetFloat(target, value.f);
				break;
			case Kind::Bool:
				if (value.type == MIRAGE_VALUE_BOOL) stored = reflect::SetInt(target, value.i != 0);
				break;
			case Kind::Byte: case Kind::Int:
				if (value.type == MIRAGE_VALUE_INT && (target.member->kind != Kind::Byte || (value.i >= 0 && value.i <= 255)))
					stored = reflect::SetInt(target, value.i);
				break;
			default: break;
			}
		}) && stored;
	}

	using Assignment = std::pair<std::string, MirageValue>;

	bool EditValues(const Handle& handle, const std::vector<Assignment>& edits, const std::string& label,
		const std::string& owner, int* transaction)
	{
		std::vector<MirageValue> previous;
		for (const auto& [path, replacement] : edits) {
			std::vector<Row> snapshot;
			if (!Guard([&] {
				const auto value = CheckedValue(Resolve(handle), path, true);
				if (value) AddValue(snapshot, *value.member, value.address, path, path, kMaxDepth, {});
			}) || snapshot.empty()) return false;
			const Row& old = snapshot.front();
			if (!old.scalar.type || old.scalar.type != replacement.type ||
				(old.scalar.type == MIRAGE_VALUE_FLOAT && (!std::isfinite(old.scalar.f) || !std::isfinite(replacement.f))) ||
				(!old.choices.empty() && (replacement.i < 0 || static_cast<std::size_t>(replacement.i) >= old.choices.size()))) return false;
			previous.push_back(old.scalar);
		}
		const int id = mirage::changes::Begin(owner, (transaction ? "Freeze " : "Edit ") + label);
		if (!id) return false;
		bool applied = true;
		{
			struct Finish { ~Finish() { mirage::changes::End(); } } finish;
			for (std::size_t i = 0; i < edits.size(); ++i) {
				const auto& [path, replacement] = edits[i];
				if (!mirage::changes::RecordUndo(path, [handle, path, value = previous[i]] { return Store(handle, path, value); }) ||
					!Store(handle, path, replacement)) { applied = false; break; }
			}
		}
		if (!applied) { mirage::changes::Revert(owner, id); return false; }
		if (transaction) *transaction = id;
		return true;
	}

	bool Edit(const Handle& handle, const std::string& path, const MirageValue& value, const std::string& owner = kOwner,
		int* transaction = nullptr)
	{
		return EditValues(handle, {{path, value}}, path, owner, transaction);
	}

	void RevertInspector(int id)
	{
		const auto result = mirage::changes::Revert(kOwner, id);
		std::lock_guard lock(g_lock);
		std::erase_if(g_frozen, [id](const Frozen& entry) { return id < 0 || entry.transaction == id; });
		g_hasFrozen.store(!g_frozen.empty());
		g_status = fmt::format("Restored {} change(s), {} unavailable", result.restored, result.gone);
		g_dirty = true;
	}

	// A member of the object or struct at `base`: a static array is a row with its elements under it
	void AddRows(std::vector<Row>& rows, const reflect::Member& m, std::uint8_t* base, std::size_t capacity,
		const std::string& name, const std::string& key, int depth, std::string_view restriction)
	{
		if (rows.size() >= kMaxRows) return;
		if (!LayoutFits(m, capacity)) {
			Row row{depth, key, name, TypeOf(m), "Layout not verified", m.offset};
			row.readOnly = "Property layout not verified for this class, read-only";
			rows.push_back(std::move(row));
			return;
		}
		const std::string reason = restriction.empty() ? ReadOnly(m) : std::string(restriction);
		std::uint8_t* address = base + m.offset;
		if (m.arrayDim == 1) {
			const std::size_t at = rows.size();
			AddValue(rows, m, address, name, key, depth, reason);
			rows[at].offset = m.offset;
			return;
		}
		Row row{depth, key, name, TypeOf(m), fmt::format("{} element(s)", m.arrayDim), m.offset, {}, true};
		row.count = static_cast<int>(m.arrayDim);
		rows.push_back(row);
		if (depth < kMaxDepth && g_open.contains(key))
			for (int i = PageStart(row), n = i + std::min(kPageSize, row.count - i); i < n; ++i)
				AddValue(rows, m, address + i * m.elementSize, fmt::format("[{}]", i), fmt::format("{}[{}]", key, i), depth + 1,
					"Array elements are read-only");
	}

	View Read(const Handle& h, bool dump = false)
	{
		View view;
		view.selected = h;
		Classes::UObject* o = Resolve(h);
		if (!(view.alive = o != nullptr)) return view;
		view.fullName = o->GetFullName();
		view.address = fmt::format("GObjects[{}]", h.slot);
		for (auto outer = HandleOf(o->Outer); outer.object && view.outers.size() < 64; ) {
			view.outers.push_back({Label(outer), outer});
			outer = HandleOf(Resolve(outer)->Outer);
		}
		for (Classes::UStruct* c = o->Class; c && view.classes.size() < 64; c = game::SuperOf(c))
			view.classes.push_back({c->GetName(), HandleOf(c)});
		std::reverse(view.classes.begin(), view.classes.end());
		const Handle archetype = HandleOf(o->ObjectArchetype);
		if (archetype.object) view.archetype = {Label(archetype), archetype};
		if (!o->Class) return view;
		view.classPath = o->Class->GetPathName();
		if (o == game::Pawn()) view.target = inspector::Target::Pawn;
		else if (o == game::Controller()) view.target = inspector::Target::Controller;
		else if (o == game::World()) view.target = inspector::Target::World;
		if (view.target == inspector::Target::Named && game::IsA(o, Classes::AActor::StaticClass())) {
			if (g_view.alive && g_view.selected == h && g_view.classPath == view.classPath) view.stableTag = g_view.stableTag;
			else {
				const std::string tag = static_cast<Classes::AActor*>(o)->Tag.GetName();
				if (!tag.empty() && tag != "None" && tag != o->Class->GetName()) {
					MirageActorQuery query{};
					query.size = sizeof query;
					query.class_name = view.classPath.c_str();
					query.tag = tag.c_str();
					MirageObject* match = nullptr;
					if (api::ActorsQuery(&query, &match, 1) == 1 && match == h.object) view.stableTag = tag;
				}
			}
		}
		if (g_readWatch) {
			if (const auto watches = g_watch.find(view.classPath); watches != g_watch.end()) {
				for (const auto& path : watches->second) {
					const auto value = CheckedValue(o, path, false);
					if (value) AddValue(view.watched, *value.member, value.address, path, path, kMaxDepth, {});
					else view.watched.push_back({0, path, path, {}, "Property is unavailable"});
				}
			}
		}
		if (!g_readProperties && !dump) return view;
		const std::size_t capacity = std::max(0, o->Class->PropertySize);
		auto* defaults = Resolve(archetype);
		if (defaults && defaults->Class != o->Class) defaults = nullptr;
		auto members = Members(o->Class);
		std::unordered_map<const Classes::UObject*, int> rank;
		for (Classes::UStruct* c = o->Class; c && rank.size() < 64; c = game::SuperOf(c)) {
			if (!rank.emplace(c, static_cast<int>(rank.size())).second) break;
		}
		const auto declaring = [](const reflect::Member* m) { return m->declaration ? m->declaration->Outer : nullptr; };
		const auto order = [&](const reflect::Member* m) {
			const auto found = rank.find(declaring(m));
			return found == rank.end() ? -1 : found->second;
		};
		std::stable_sort(members.begin(), members.end(), [&](const auto* a, const auto* b) { return order(a) > order(b); });
		if (!dump) std::erase_if(members, [](const auto* m) { return !inspector::Matches(m->name, g_filter); });
		view.propertyCount = members.size();
		view.propertyPage = members.empty() ? 0 : std::min(g_propertyPage, (members.size() - 1) / kPropertyPageSize);
		const std::size_t first = dump ? 0 : view.propertyPage * kPropertyPageSize;
		const std::size_t last = dump ? members.size() : std::min(members.size(), first + kPropertyPageSize);
		const std::string_view restriction = game::IsDefaultObject(o) ? "Class defaults are read-only" : "";
		for (std::size_t index = first; index < last; ++index) {
			const auto* m = members[index];
			const std::size_t start = view.rows.size();
			AddRows(view.rows, *m, reinterpret_cast<std::uint8_t*>(o), capacity, m->name, m->name, 0, restriction);
			if (start == view.rows.size()) continue;
			const std::string owner = m->declaration && m->declaration->Outer ? m->declaration->Outer->GetName() : "Unknown";
			std::vector<Row> baseline;
			if (defaults) AddRows(baseline, *m, reinterpret_cast<std::uint8_t*>(defaults), capacity, m->name, m->name, 0);
			bool changed = false;
			for (std::size_t i = start; i < view.rows.size(); ++i) {
				Row& row = view.rows[i];
				row.declaring = owner;
				const auto it = std::find_if(baseline.begin(), baseline.end(), [&](const Row& other) { return other.key == row.key; });
				if (it != baseline.end() && it->value != "Layout not verified") {
					row.defaultValue = it->value;
					row.hasDefault = true;
					changed |= row.value != it->value && row.value != "Layout not verified";
				}
			}
			if (!dump && g_changedOnly && !changed) view.rows.resize(start);
		}
		return view;
	}

	void Select(const Handle& h)
	{
		if (h == g_selected) return;
		if (g_selected.object) {
			g_back.push_back(g_selected);
			if (g_back.size() > 24) g_back.erase(g_back.begin());
		}
		g_selected = h;
		ClearPreview();
		ClearOutline();
		g_status.clear();
		g_open.clear();
		g_pages.clear();
		g_propertyPage = 0;
		g_dirty = true;
	}

	Handle Pick(QuickPick kind)
	{
		if (kind == QuickPick::Pawn) return HandleOf(game::Pawn());
		if (kind == QuickPick::Controller) return HandleOf(game::Controller());
		if (kind == QuickPick::World) return HandleOf(game::World());
		MirageCamera camera{};
		camera.size = sizeof camera;
		if (!mirage::mods::world::CameraGet(&camera)) return {};
		constexpr float units = 2.f * std::numbers::pi_v<float> / 65536.f;
		const float pitch = camera.pitch * units, yaw = camera.yaw * units;
		const float start[]{camera.x, camera.y, camera.z};
		const float end[]{camera.x + 10000.f * std::cos(pitch) * std::cos(yaw),
			camera.y + 10000.f * std::cos(pitch) * std::sin(yaw), camera.z + 10000.f * std::sin(pitch)};
		MirageHit hit{};
		hit.size = sizeof hit;
		if (api::WorldTrace(nullptr, start, end, nullptr, MIRAGE_TRACE_ACTORS, api::PlayerPawn(), &hit) != 1) return {};
		return HandleOf(reinterpret_cast<Classes::UObject*>(hit.actor ? hit.actor : hit.component));
	}

	void LoadClasses(std::vector<ClassEntry>& out, std::string& status)
	{
		out.clear();
		std::unordered_map<const Classes::UObject*, int> at;
		for (Classes::UObject* o : game::ObjectsOf(Classes::UClass::StaticClass(), game::Freshness::Exact))
			if (const Handle h = HandleOf(o); h.object) {
				at[o] = static_cast<int>(out.size());
				out.push_back({h, o->GetName(), o->GetPathName()});
			}
		for (ClassEntry& e : out)
			if (auto* cls = static_cast<Classes::UClass*>(Resolve(e.handle)))
				if (const auto it = at.find(game::SuperOf(cls)); it != at.end()) e.super = it->second;
		for (int i = 0; i < static_cast<int>(out.size()); ++i)
			if (out[i].super >= 0) out[out[i].super].children.push_back(i);
		for (ClassEntry& e : out)
			std::sort(e.children.begin(), e.children.end(), [&](int a, int b) { return out[a].name < out[b].name; });
		status = fmt::format("{} classes loaded", out.size());
	}

	std::string FunctionFlags(std::uint32_t flags)
	{
		// FUNC_* (UE3): Final 0x1, Exec 0x200, Native 0x400, Event 0x800, Static 0x2000
		std::string out;
		for (const auto& [bit, name] : {std::pair{0x400u, "native"}, {0x800u, "event"}, {0x2000u, "static"}, {0x1u, "final"}, {0x200u, "exec"}})
			if (flags & bit) out += (out.empty() ? "" : ", ") + std::string(name);
		return out;
	}

	Callable DescribeFunction(Classes::UFunction* fn)
	{
		Callable entry{HandleOf(fn)};
		entry.name = fn->GetName();
		const auto flags = fn->FunctionFlags;
		if (flags & 0x8) entry.unavailable = "Latent functions cannot run here";
		else if (flags & 0x400) entry.unavailable = "Native calls require a reviewed layout";
		else if (!(flags & 0x2) || (flags & (0x40 | 0x200 | 0x1000 | 0x2000 | 0x100000)))
			entry.unavailable = "This function cannot be called from the inspector";
		const auto size = game::PropertySizeOf(fn);
		if (size > 65536) entry.unavailable = "Function layout is not verified";
		std::string result = "void", arguments;
		for (auto& p : mirage::layout::LiveProperties(fn)) {
			if (!(p.flags & 0x80)) continue;
			const std::string type = p.type.empty() ? mirage::layout::KindName(p.kind) : p.type;
			const bool returns = (p.flags & 0x400) != 0;
			const auto* member = reflect::Find(fn, p.name);
			const bool supported = p.kind == Kind::Bool || p.kind == Kind::Int || p.kind == Kind::Float || p.kind == Kind::Byte ||
				p.kind == Kind::Object || (p.kind == Kind::Struct && p.type == "Vector" && p.elementSize == sizeof(Classes::FVector));
			if (entry.unavailable.empty() && (!supported || p.arrayDim != 1 || !member || !LayoutFits(*member, size) ||
				member->offset != p.offset || member->elementSize != p.elementSize || (!returns && (p.flags & 0x100))))
				entry.unavailable = "This parameter layout is not supported";
			if (returns) result = type;
			else arguments += (arguments.empty() ? "" : ", ") + type + " " + p.name;
			entry.parameters.push_back(std::move(p));
		}
		entry.signature = result + " " + entry.name + "(" + arguments + ")";
		return entry;
	}

	std::vector<Callable> ReadFunctions(const Handle& handle)
	{
		std::vector<Callable> result;
		const auto* object = Resolve(handle);
		if (!object) return result;
		std::set<std::string> names;
		int depth = 0;
		for (Classes::UStruct* c = object->Class; c && depth++ < 64; c = game::SuperOf(c)) {
			int fields = 0;
			for (auto* field = game::ChildrenOf(c); field && fields++ < 4096; field = game::NextOf(field))
				if (game::IsA(field, Classes::UFunction::StaticClass()) && names.insert(field->GetName()).second)
					result.push_back(DescribeFunction(static_cast<Classes::UFunction*>(field)));
		}
		std::sort(result.begin(), result.end(), [](const Callable& a, const Callable& b) { return a.signature < b.signature; });
		return result;
	}

	std::string Invoke(const Handle& target, const Callable& chosen, const std::vector<Argument>& args)
	{
		auto* object = Resolve(target);
		auto* fn = static_cast<Classes::UFunction*>(Resolve(chosen.handle));
		if (!object || !fn || game::IsDefaultObject(object)) return "Object or function is gone";
		const auto metadata = DescribeFunction(fn);
		if (!metadata.unavailable.empty()) return metadata.unavailable;
		if (metadata.signature != chosen.signature || args.size() != metadata.parameters.size()) return "The function changed";
		mirage::call::Params params(fn);
		const auto sameParameter = [](const auto& a, const auto& b) {
			return a.name == b.name && a.kind == b.kind && a.offset == b.offset && a.elementSize == b.elementSize &&
				a.arrayDim == b.arrayDim && a.flags == b.flags && a.typePath == b.typePath;
		};
		if (!std::equal(params.Parameters().begin(), params.Parameters().end(), metadata.parameters.begin(),
			metadata.parameters.end(), sameParameter)) return "The function layout changed";
		for (std::size_t index = 0; index < metadata.parameters.size(); ++index) {
			const auto& p = metadata.parameters[index];
			if (p.flags & 0x400) continue;
			const auto& a = args[index];
			bool ok = false;
			switch (p.kind) {
			case Kind::Bool: ok = params.Set(p.name, a.toggle); break;
			case Kind::Float: ok = std::isfinite(a.values[0]) && params.Set(p.name, a.values[0]); break;
			case Kind::Int: ok = params.Set(p.name, static_cast<std::int32_t>(a.integer)); break;
			case Kind::Byte: ok = a.integer >= 0 && a.integer <= 255 && params.Set(p.name, static_cast<std::uint8_t>(a.integer)); break;
			case Kind::Object: {
				auto* value = Resolve(a.object);
				const auto* member = reflect::Find(fn, p.name);
				ok = (!a.object.object || (value && member && member->objectClass && game::IsA(value, member->objectClass))) &&
					params.Set(p.name, value);
				break;
			}
			case Kind::Struct: {
				const Classes::FVector v{a.values[0], a.values[1], a.values[2]};
				ok = std::isfinite(v.X) && std::isfinite(v.Y) && std::isfinite(v.Z) && params.SetRaw(p.name, &v, sizeof v);
				break;
			}
			default: break;
			}
			if (!ok) return "Invalid argument: " + p.name;
		}
		std::string error;
		if (!mirage::call::Call(object, params, &error)) return error;
		for (const auto& p : metadata.parameters) {
			if (!(p.flags & 0x400)) continue;
			const auto* member = reflect::Find(fn, p.name);
			std::vector<Row> result;
			if (member && LayoutFits(*member, game::PropertySizeOf(fn)))
				AddValue(result, *member, params.Data() + member->offset, p.name, p.name, kMaxDepth, {});
			return result.empty() ? "Called; return value unavailable" : "Returned " + result.front().value;
		}
		return "Function completed";
	}

	std::string FunctionSnippet(const View& view, const Callable& fn, const std::vector<Argument>& args, inspector::Language language)
	{
		using inspector::Language;
		std::string text = inspector::Snippet(view.target, language, view.fullName, "Name", "std::string", view.classPath, view.stableTag);
		text.resize(text.find('\n') + 1);
		const std::string quoted = inspector::Quote(fn.name);
		std::vector<std::pair<std::string, std::string>> inputs;
		for (std::size_t i = 0; i < fn.parameters.size(); ++i) {
			const auto& param = fn.parameters[i];
			if (param.flags & 0x400) continue;
			const Argument& arg = args[i];
			if (param.kind == Kind::Struct) {
				if (language == Language::Lua) inputs.emplace_back(param.name, fmt::format("mirage.vec({:g}, {:g}, {:g})", arg.values[0], arg.values[1], arg.values[2]));
				else for (std::size_t axis = 0; axis < 3; ++axis)
					inputs.emplace_back(param.name + "." + "XYZ"[axis], fmt::format("{:#g}f", arg.values[axis]));
				continue;
			}
			std::string value;
			if (param.kind == Kind::Object) {
				const std::string name = inspector::Quote(arg.objectLabel);
				if (language == Language::Lua) value = arg.object.object ? "mirage.find(" + name + ")" : "nil";
				else if (language == Language::CSharp) value = arg.object.object ? "GameObject.Find(" + name + ")" : "default(GameObject)";
				else value = arg.object.object ? "mirage::Object::Find(" + name + ")" : "mirage::Object{}";
			} else if (param.kind == Kind::Bool) value = arg.toggle ? "true" : "false";
			else if (param.kind == Kind::Float) value = language == Language::Lua ? fmt::format("{:g}", arg.values[0]) : fmt::format("{:#g}f", arg.values[0]);
			else value = std::to_string(arg.integer);
			inputs.emplace_back(param.name, value);
		}
		if (language == Language::Lua) {
			text += "local result = object and mirage.call(object, " + quoted + ", {";
			for (const auto& [name, value] : inputs) text += "[" + inspector::Quote(name) + "] = " + value + ", ";
			return text + "})";
		}
		if (language == Language::CSharp) {
			text += "var ok = obj.TryCall(" + quoted + ", out var result";
			for (const auto& [name, value] : inputs) text += ", (" + inspector::Quote(name) + ", Value.From(" + value + "))";
			return text + ");";
		}
		text += "MirageValue result{};\nif (auto* call = mirage::Api().call_begin(object.Handle(), " + quoted + ")) {\n"
			"    mirage::Call args(call);\n    bool ready = true;\n";
		for (const auto& [name, value] : inputs) text += "    ready = args.Set(" + inspector::Quote(name) + ", " + value + ") && ready;\n";
		return text + "    if (ready && mirage::Api().call_invoke(call)) mirage::Api().call_get(call, \"ReturnValue\", &result);\n"
			"    mirage::Api().call_end(call);\n}";
	}

	ClassView ReadClass(const Handle& h)
	{
		ClassView v;
		v.handle = h;
		auto* cls = static_cast<Classes::UClass*>(Resolve(h));
		if (!(v.alive = cls != nullptr)) return v;
		v.path = cls->GetPathName();
		const Classes::UObject* package = cls;
		for (int depth = 0; package->Outer && depth < 64; ++depth) package = package->Outer;
		v.package = package->GetName();
		v.size = cls->PropertySize;
		for (Classes::UStruct* s = game::SuperOf(cls); s && v.supers.size() < 64; s = game::SuperOf(s))
			v.supers.push_back({s->GetName(), HandleOf(s)});
		for (const ClassEntry& e : g_classes)
			if (e.super >= 0 && g_classes[e.super].handle == h) v.subclasses.push_back({e.name, e.handle});
		std::sort(v.subclasses.begin(), v.subclasses.end(), [](const Link& a, const Link& b) { return a.label < b.label; });
		for (Classes::UObject* o : game::ObjectsOf(cls, game::Freshness::Exact)) v.instances += game::IsDefaultObject(o) ? 0 : 1;
		if (Classes::UObject* cdo = game::FindByPath(v.package + ".Default__" + cls->GetName(), game::Freshness::Exact))
			v.defaults = {cdo->GetFullName(), HandleOf(cdo)};

		// Declared here: what its base doesn't have, valued in the default object when there is one
		std::set<std::string> inherited;
		if (cls->SuperField)
			for (const reflect::Member* m : reflect::List(cls->SuperField)) inherited.insert(m->name);
		v.inherited = static_cast<int>(inherited.size());
		for (const reflect::Member* m : Members(cls)) {
			if (inherited.contains(m->name)) continue;
			if (auto* object = Resolve(v.defaults.handle))
				AddRows(v.declared, *m, reinterpret_cast<std::uint8_t*>(object), std::max(0, v.size),
					m->name, "class:" + m->name, 0, "Class defaults are read-only");
			else
				v.declared.push_back({0, m->name, m->name, TypeOf(*m), {}, m->offset});
		}

		int fields = 0;
		for (Classes::UField* f = game::ChildrenOf(cls); f && fields++ < 4096; f = game::NextOf(f)) {
			if (f->IsA(Classes::UFunction::StaticClass()))
				v.functions.push_back({f->GetName(), FunctionFlags(static_cast<Classes::UFunction*>(f)->FunctionFlags)});
			else if (f->IsA(Classes::UState::StaticClass()))
				v.states.push_back(f->GetName());
		}
		std::sort(v.functions.begin(), v.functions.end(), [](const Function& a, const Function& b) { return a.name < b.name; });
		std::sort(v.states.begin(), v.states.end());
		return v;
	}

	// ---- Render thread ----------------------------------------------------------------------------------------------

	bool LinkButton(const Link& link, const char* id)
	{
		ImGui::PushID(id);
		bool clicked = false;
		if (link.handle.object) {
			ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
			clicked = ImGui::Selectable(link.label.c_str(), false, ImGuiSelectableFlags_None, ImGui::CalcTextSize(link.label.c_str()));
			ImGui::PopStyleColor();
		} else {
			ImGui::TextDisabled("%s", link.label.c_str());
		}
		ImGui::PopID();
		return clicked;
	}

	class ObjectInspector final : public Module
	{
	public:
		ObjectInspector() : Module("Object Inspector", "Misc", "The engine's live objects and classes: find one, see every property's value", 5) {}

		void OnEnable() override
		{
			static const bool hooked = [] {
				game::OnLevelLoad([](bool finished) { if (!finished) InvalidateVisuals(); });
				game::OnStateRestored(InvalidateVisuals);
				return true;
			}();
			(void)hooked;
			std::lock_guard lock(g_lock);
			g_search = true;
			g_dirty = true;
		}

		void OnDisable() override
		{
			HideVisuals();
			++g_generation;
			const auto revert = [] {
				mirage::changes::RevertAndForget(kOwner);
				std::lock_guard lock(g_lock);
				g_frozen.clear();
				g_hasFrozen.store(false);
			};
			if (game::IsGameThread()) revert();
			else game::RunOnGameThread(revert);
		}

		void OnTick() override
		{
			if (!g_visible.load() && !g_hasFrozen.load()) return;
			std::lock_guard lock(g_lock);
			if (g_invalidateVisuals.exchange(false)) {
				g_hasOutline = false;
				ClearPreview();
				g_dirty = true;
			}
			std::erase_if(g_frozen, [](const Frozen& entry) { return !Store(entry.target, entry.path, entry.value); });
			g_hasFrozen.store(!g_frozen.empty());
			if (!g_visible.load()) return;
			if (g_search) {
				if (!Guard([&] { Search(g_query, g_skipDefaults, g_results, g_searchStatus); }))
					g_searchStatus = "The object list could not be read";
				g_search = false;
			}
			if (g_pick != QuickPick::None) {
				const auto request = std::exchange(g_pick, QuickPick::None);
				Handle found;
				Guard([&] { found = Pick(request); });
			if (found.object) Select(found);
			else g_status = "No live object found";
			}
			const auto now = std::chrono::steady_clock::now();
			if (g_dirty || now >= nextRefresh_) {
				g_dirty = false;
				nextRefresh_ = now + std::chrono::milliseconds(1000 / std::max(1, refreshRate_));
				if (!Guard([&] { g_view = Read(g_selected); })) {
					g_view = {};
					g_view.selected = g_selected;
				}
				if (g_view.alive && (g_outline || g_readPreview)) UpdateVisuals();
				else {
					ClearOutline();
					if (!g_view.alive) ClearPreview();
				}
				if (g_view.alive && (g_history.empty() || g_history.back().handle != g_view.selected)) {
					g_history.push_back({g_view.fullName, g_view.selected});
					if (g_history.size() > 24) g_history.erase(g_history.begin());
				}
				if (g_sampleObject != g_view.selected || !g_view.alive) {
					g_samples.clear();
					g_sampleObject = g_view.selected;
				}
				for (const Row& row : g_view.watched) {
					if (row.scalar.type != MIRAGE_VALUE_FLOAT && row.scalar.type != MIRAGE_VALUE_INT) continue;
					const float value = row.scalar.type == MIRAGE_VALUE_FLOAT ? row.scalar.f : static_cast<float>(row.scalar.i);
					if (!std::isfinite(value)) continue;
					auto& samples = g_samples[row.key];
					if (samples.size() == 60) samples.pop_front();
					samples.push_back(value);
				}
			}
			if (g_loadClasses) {
				if (!Guard([&] { LoadClasses(g_classes, g_classStatus); })) g_classStatus = "Classes could not be read";
				g_loadClasses = false;
				g_classView = {};
			}
			if (g_class.object && (g_classView.handle != g_class || (g_classView.alive && !Resolve(g_class)))) {
				if (!Guard([&] { g_classView = ReadClass(g_class); })) { g_classView = {}; g_classView.handle = g_class; }
			}
			if (g_readFunctions && g_functionTarget != g_selected) {
				g_functionTarget = g_selected;
				g_functions.clear();
				Guard([&] { g_functions = ReadFunctions(g_selected); });
			}
		}

		void OnRender() override
		{
			if (!gui::visible) {
				if (g_visible.load()) HideVisuals();
				return;
			}
			g_visible.store(true);
			theme::Begin();
			ImGui::SetNextWindowPos({300.f, 100.f}, ImGuiCond_FirstUseEver);
			ImGui::SetNextWindowSize({1000.f, 620.f}, ImGuiCond_FirstUseEver);
			ImGui::SetNextWindowSizeConstraints({560.f, 280.f}, {FLT_MAX, FLT_MAX});
			bool open = true;
			if (ImGui::Begin("Object Inspector", &open, ImGuiWindowFlags_NoCollapse)) Draw();
			ImGui::End();
			theme::End();
			if (!open) SetEnabled(false);
		}

	private:
		ctl::SliderInt refresh_{this, "Refresh rate", 10, 1, 30, "%d Hz"};
		ctl::Checkbox outline_{this, "Outline selection", true, "Highlight the inspected actor or component in the world"};
		inspector::PreviewCanvas previewCanvas_;
		std::chrono::steady_clock::time_point nextRefresh_{};
		int refreshRate_ = 10;
		char query_[256] = {};
		char filter_[128] = {};
		char actorClass_[96]{}, actorTag_[96]{}, actorName_[96]{};
		char classFilter_[128] = {};
		char memberFilter_[128] = {};
		int language_ = 0;
		int switchTo_ = -1;			// A tab to bring forward on the next frame: 0 Objects, 1 Classes

		void HideVisuals()
		{
			std::lock_guard lock(g_lock);
			g_visible.store(false);
			g_readPreview = false;
			ClearOutline();
			ClearPreview();
			g_dirty = true;
		}

		void Draw()
		{
			std::lock_guard lock(g_lock);
			refreshRate_ = refresh_.Get();
			bool outline = outline_.Get();
			if (ImGui::Checkbox("Outline selection", &outline)) outline_.Set(outline);
			if (g_outline != outline) {
				g_outline = outline;
				g_dirty = true;
				if (!outline) ClearOutline();
			}
			if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::GetIO().WantTextInput &&
				ImGui::IsKeyPressed(ImGuiKey_Escape)) Select({});
			if (!ImGui::BeginTabBar("##tabs")) return;
			const int switchTo = std::exchange(switchTo_, -1);
			bool read = false, watch = false, preview = false;
			g_readFunctions = false;
			if (ImGui::BeginTabItem("Picker", nullptr, switchTo == 0 ? ImGuiTabItemFlags_SetSelected : 0)) {
				DrawSearch();
				ImGui::EndTabItem();
			}
			if (ImGui::BeginTabItem("Properties", nullptr, switchTo == 2 ? ImGuiTabItemFlags_SetSelected : 0)) {
				read = true;
				DrawObject();
				ImGui::EndTabItem();
			}
			if (ImGui::BeginTabItem("Watch")) { watch = true; DrawWatch(); ImGui::EndTabItem(); }
			if (ImGui::BeginTabItem("Preview")) { preview = true; DrawPreview(); ImGui::EndTabItem(); }
			if (ImGui::BeginTabItem("Functions")) { g_readFunctions = true; DrawFunctions(); ImGui::EndTabItem(); }
			if (ImGui::BeginTabItem("Changes")) { DrawChanges(); ImGui::EndTabItem(); }
			if (ImGui::BeginTabItem("Classes", nullptr, switchTo == 1 ? ImGuiTabItemFlags_SetSelected : 0)) {
				if (g_classes.empty() && g_classStatus.empty()) g_loadClasses = true;		// The first visit
				if (ImGui::BeginTable("##classes", 2, ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV)) {
					ImGui::TableSetupColumn("Classes", ImGuiTableColumnFlags_WidthStretch, 1.f);
					ImGui::TableSetupColumn("Class", ImGuiTableColumnFlags_WidthStretch, 2.f);
					ImGui::TableNextColumn();
					DrawClassList();
					ImGui::TableNextColumn();
					DrawClass();
					ImGui::EndTable();
				}
				ImGui::EndTabItem();
			}
			ImGui::EndTabBar();
			if (g_readProperties != read) { g_readProperties = read; g_dirty = true; }
			if (g_readWatch != watch) { g_readWatch = watch; g_dirty = true; }
			if (g_readPreview != preview) { g_readPreview = preview; g_dirty = true; }
		}

		void DrawPreview()
		{
			if (g_invalidateVisuals.load() || game::IsLoading()) {
				ImGui::TextDisabled("Waiting for the world...");
				return;
			}
			if (!g_selected.object || g_view.selected != g_selected) {
				ImGui::TextDisabled("Pick a mesh, actor, or mesh component first.");
				return;
			}
			if (!g_view.alive) {
				ImGui::TextDisabled("The object is gone.");
				return;
			}
			if (g_assets.empty()) {
				ImGui::TextDisabled(g_readPreview ? "No previewable mesh on this object." : "Finding meshes...");
				return;
			}
			auto wanted = g_previewAsset.path.empty() ? g_assets.front() : g_previewAsset;
			if (ImGui::BeginCombo("Model", wanted.path.c_str())) {
				for (const auto& asset : g_assets)
					if (ImGui::Selectable(asset.path.c_str(), asset == wanted)) wanted = asset;
				ImGui::EndCombo();
			}
			if (wanted != g_previewAsset) {
				g_preview.Cancel();
				g_previewAsset = wanted;
				previewCanvas_.Reset();
				g_preview = tasks::Run([wanted] { return inspector::LoadPreview(wanted); },
					{tasks::Priority::Low, "Inspector model preview"});
			}
			const auto* model = g_preview.Result();
			if (!model || model->indices.empty() || !model->error.empty()) {
				const char* status = g_preview.Ready() ? "The preview could not be loaded." : "Loading model...";
				if (model && !model->error.empty()) status = model->error.c_str();
				ImGui::TextDisabled("%s", status);
				return;
			}
			ImGui::TextDisabled("%sDrag to orbit | Scroll to zoom | Double-click to reset",
				wanted.skeletal ? "Reference pose | " : "");
			previewCanvas_.Draw(*model);
		}

		void QueueEdit(const Handle& target, const Row& row, const MirageValue& value, bool freeze = false)
		{
			const auto generation = g_generation.load();
			game::RunOnGameThread([target, path = row.key, value, generation, freeze] {
				if (generation != g_generation.load()) return;
				std::lock_guard lock(g_lock);
				if (std::any_of(g_frozen.begin(), g_frozen.end(), [&](const Frozen& item) { return item.target == target && item.path == path; })) return;
				int id = 0;
				const bool edited = (!freeze || g_frozen.size() < 16) && Edit(target, path, value, kOwner, freeze ? &id : nullptr);
				if (edited && freeze) { g_frozen.push_back({target, path, value, id}); g_hasFrozen.store(true); }
				g_status = edited ? (freeze ? "Property frozen" : "Property updated") : "Could not apply this value";
				g_dirty = true;
			});
		}

		void DrawEdit(const View& view, const Row& row)
		{
			if (row.components.size() == 3 && row.readOnly.empty()) { DrawCompositeEdit(view, row); return; }
			if (!row.readOnly.empty() || !row.scalar.type) return;
			ImGui::SameLine();
			const auto frozen = std::find_if(g_frozen.begin(), g_frozen.end(), [&](const Frozen& item) {
				return item.target == view.selected && item.path == row.key;
			});
			if (frozen != g_frozen.end()) {
				if (ImGui::SmallButton("Unfreeze")) game::RunOnGameThread([id = frozen->transaction] { RevertInspector(id); });
				return;
			}
			if (ImGui::SmallButton("Edit")) { editValue_ = row.scalar; ImGui::OpenPopup("##edit"); }
			if (!ImGui::BeginPopup("##edit")) return;
			if (!row.choices.empty()) {
				const char* text = editValue_.i >= 0 && static_cast<std::size_t>(editValue_.i) < row.choices.size() ?
					row.choices[editValue_.i].c_str() : "Unknown value";
				if (ImGui::BeginCombo("Value", text)) {
					for (std::size_t i = 0; i < row.choices.size(); ++i)
						if (ImGui::Selectable(row.choices[i].c_str(), static_cast<int>(i) == editValue_.i)) editValue_.i = static_cast<int>(i);
					ImGui::EndCombo();
				}
			} else if (editValue_.type == MIRAGE_VALUE_BOOL) {
				bool enabled = editValue_.i != 0;
				if (ImGui::Checkbox("Value", &enabled)) editValue_.i = enabled;
			} else if (editValue_.type == MIRAGE_VALUE_FLOAT) {
				ImGui::InputFloat("Value", &editValue_.f);
			} else {
				ImGui::InputInt("Value", &editValue_.i);
			}
			if (row.kind == Kind::Byte && (editValue_.i < 0 || editValue_.i > 255)) ImGui::TextDisabled("Byte values are clamped to 0–255");
			const bool apply = ImGui::Button("Apply");
			ImGui::SameLine();
			const bool freeze = ImGui::Button("Freeze");
			if (apply || freeze) {
				if (row.kind == Kind::Byte) editValue_.i = std::clamp(editValue_.i, 0, 255);
				QueueEdit(view.selected, row, editValue_, freeze);
				ImGui::CloseCurrentPopup();
			}
			ImGui::EndPopup();
		}

		void DrawCompositeEdit(const View& view, const Row& row)
		{
			const bool vector = row.components.front().type == MIRAGE_VALUE_FLOAT;
			ImGui::SameLine();
			if (ImGui::SmallButton("Edit")) { editComponents_ = row.components; ImGui::OpenPopup("##edit-composite"); }
			if (!ImGui::BeginPopup("##edit-composite")) return;
			const char* const vectorNames[]{"X", "Y", "Z"};
			const char* const rotatorNames[]{"Pitch", "Yaw", "Roll"};
			const auto* names = vector ? vectorNames : rotatorNames;
			std::vector<Assignment> edits;
			for (int i = 0; i < 3; ++i) {
				if (vector) ImGui::InputFloat(names[i], &editComponents_[i].f);
				else ImGui::InputInt(names[i], &editComponents_[i].i);
				edits.emplace_back(row.key + "." + names[i], editComponents_[i]);
			}
			if (ImGui::Button("Apply")) {
				game::RunOnGameThread([target = view.selected, path = row.key, edits = std::move(edits), generation = g_generation.load()] {
					if (generation != g_generation.load()) return;
					std::lock_guard lock(g_lock);
					const bool frozen = std::any_of(g_frozen.begin(), g_frozen.end(), [&](const Frozen& item) {
						return item.target == target && std::any_of(edits.begin(), edits.end(), [&](const Assignment& edit) { return edit.first == item.path; });
					});
					const bool applied = !frozen && EditValues(target, edits, path, kOwner, nullptr);
					g_status = applied ? "Property updated" : "The property is frozen, read-only, or the value is invalid";
					g_dirty = true;
				});
				ImGui::CloseCurrentPopup();
			}
			ImGui::EndPopup();
		}

		void DrawWatch()
		{
			if (!g_view.alive || g_view.selected != g_selected) { ImGui::TextDisabled("Select a live object"); return; }
			if (g_view.watched.empty()) ImGui::TextDisabled("Add a watch from a property’s context menu");
			for (const Row& row : g_view.watched) {
				ImGui::PushID(row.key.c_str());
				ImGui::Text("%s = %s", row.key.c_str(), row.value.c_str());
				if (const auto samples = g_samples.find(row.key); samples != g_samples.end() && samples->second.size() > 1) {
					ImGui::SameLine();
					ImGui::PlotLines("##samples", [](void* data, int i) { return (*static_cast<const std::deque<float>*>(data))[i]; },
						&samples->second, static_cast<int>(samples->second.size()), 0, nullptr,
						FLT_MAX, FLT_MAX, {110.f, ImGui::GetTextLineHeight()});
				}
				ImGui::SameLine();
				if (ImGui::SmallButton("Remove")) { g_watch[g_view.classPath].erase(row.key); g_samples.erase(row.key); g_dirty = true; }
				ImGui::PopID();
			}
		}

		void DrawFunctions()
		{
			if (!g_view.alive || g_view.selected != g_selected || g_functionTarget != g_selected) {
				ImGui::TextDisabled("Select a live object");
				return;
			}
			FocusSearch();
			ImGui::InputTextWithHint("##function-filter", "Filter functions", functionFilter_, sizeof functionFilter_);
			const std::string filter = Lower(functionFilter_);
			if (ImGui::BeginChild("##function-list", {0.f, 220.f})) {
				// The matching rows as indices into g_functions: the clipper draws only the visible ones
				g_functionRows.clear();
				for (std::size_t i = 0; i < g_functions.size(); ++i)
					if (filter.empty() || Lower(g_functions[i].signature).find(filter) != std::string::npos)
						g_functionRows.push_back(static_cast<int>(i));
				ImGuiListClipper clipper;
				clipper.Begin(static_cast<int>(g_functionRows.size()));
				while (clipper.Step())
					for (int k = clipper.DisplayStart; k < clipper.DisplayEnd; ++k) {
						const auto& fn = g_functions[g_functionRows[k]];
						ImGui::PushID(static_cast<int>(fn.handle.slot));
						if (ImGui::Selectable(fn.signature.c_str(), fn.handle == function_.handle)) {
							function_ = fn;
							functionObject_ = g_selected;
							arguments_.assign(fn.parameters.size(), {});
						}
						ImGui::PopID();
					}
			}
			ImGui::EndChild();
			if (!function_.handle.object || functionObject_ != g_selected) return;
			if (!function_.unavailable.empty()) { ImGui::TextDisabled("%s", function_.unavailable.c_str()); return; }
			for (std::size_t i = 0; i < arguments_.size(); ++i) {
				const auto& param = function_.parameters[i];
				if (param.flags & 0x400) continue;
				Argument& arg = arguments_[i];
				const char* id = param.name.c_str();
				ImGui::SetNextItemWidth(220.f);
				switch (param.kind) {
				case Kind::Bool: ImGui::Checkbox(id, &arg.toggle); break;
				case Kind::Int: case Kind::Byte: ImGui::InputInt(id, &arg.integer); break;
				case Kind::Float: ImGui::InputFloat(id, arg.values); break;
				case Kind::Struct: ImGui::InputFloat3(id, arg.values); break;
				case Kind::Object:
					if (ImGui::BeginCombo(id, arg.objectLabel.empty() ? "None" : arg.objectLabel.c_str())) {
						if (ImGui::Selectable("None")) arg = {};
						for (const auto& pin : g_pins)
							if (ImGui::Selectable(pin.label.c_str(), arg.object == pin.handle)) {
								arg.object = pin.handle;
								arg.objectLabel = pin.label;
							}
						ImGui::EndCombo();
					}
					break;
				default: break;
				}
			}
			if (ImGui::Button("Call function")) {
				game::RunOnGameThread([target = g_selected, fn = function_, args = arguments_, generation = g_generation.load()] {
					if (generation != g_generation.load()) return;
					std::string result = "The engine rejected this call";
					Guard([&] { result = Invoke(target, fn, args); });
					spdlog::info("Object Inspector: {}: {}", fn.signature, result);
					std::lock_guard lock(g_lock);
					g_status = std::move(result);
					g_dirty = true;
				});
			}
			ImGui::SameLine();
			ImGui::SetNextItemWidth(110.f);
			ImGui::Combo("##function-language", &language_, "Lua\0C#\0C++\0");
			ImGui::SameLine();
			if (ImGui::Button("Copy call as code")) {
				const std::string code = FunctionSnippet(g_view, function_, arguments_, static_cast<inspector::Language>(language_));
				ImGui::SetClipboardText(code.c_str());
			}
			ImGui::TextDisabled("%s", g_status.c_str());
		}

		void QueueDump(const Handle& target)
		{
			game::RunOnGameThread([target, generation = g_generation.load()] {
				if (generation != g_generation.load()) return;
				View snapshot;
				{
					std::lock_guard lock(g_lock);
					if (!Guard([&] { snapshot = Read(target, true); }) || !snapshot.alive) {
						g_status = "Object gone; no dump written";
						return;
					}
				}
				auto task = tasks::Run([snapshot = std::move(snapshot)] {
					jc::json data = jc::new_object();
					data["object"] = snapshot.fullName;
					jc::array classes;
					for (const Link& cls : snapshot.classes) classes.emplace_back(cls.label);
					data["class_chain"] = std::move(classes);
				jc::json rows = jc::new_object();
					for (const Row& row : snapshot.rows) {
						jc::json property = jc::new_object();
						property["type"] = row.type;
						property["declared_in"] = row.declaring;
						property["value"] = row.value;
						property["default"] = row.defaultValue;
					rows[row.key] = std::move(property);
					}
					data["properties"] = std::move(rows);
					const auto dir = paths::Dir() / "dumps";
					std::error_code error;
					std::filesystem::create_directories(dir, error);
					const auto stamp = std::chrono::system_clock::now().time_since_epoch().count();
					const auto filename = dir / fmt::format("object-{}.json", stamp);
					if (error || !(std::ofstream(filename, std::ios::binary) << jc::dump(data, true)))
						return std::string("Could not write the object dump");
					return "Dumped to mirage/dumps/" + filename.filename().string();
				}, {.name = "Dump inspected object"});
				task.Then([](const std::string& status) { std::lock_guard lock(g_lock); g_status = status; }, tasks::On::GameThread);
			});
		}

		void DrawChanges()
		{
			const auto changes = mirage::changes::List(kOwner);
			const auto revert = [](int id) {
				game::RunOnGameThread([id] { RevertInspector(id); });
			};
			if (ImGui::Button("Revert all inspector changes")) revert(-1);
			for (const Frozen& entry : g_frozen) {
				ImGui::PushID(entry.transaction);
				ImGui::Text("Frozen: %s", entry.path.c_str());
				ImGui::SameLine();
				if (ImGui::SmallButton("Unfreeze")) revert(entry.transaction);
				ImGui::PopID();
			}
			ImGui::TextDisabled("%s", g_status.c_str());
			bool newest = true;
			for (auto it = changes.rbegin(); it != changes.rend(); ++it) {
				if (it->reverted || it->paths.empty()) continue;
				ImGui::PushID(it->id);
				ImGui::TextUnformatted(it->name.c_str());
				if (newest) { ImGui::SameLine(); if (ImGui::SmallButton("Undo")) revert(it->id); }
				newest = false;
				ImGui::PopID();
			}
		}

		MirageValue editValue_{};
		std::vector<MirageValue> editComponents_;
		char functionFilter_[128]{};
		Callable function_;
		Handle functionObject_;
		std::vector<Argument> arguments_;

		// ---- The class explorer ----------------------------------------------------------------------------------

		void DrawClassList()
		{
			ImGui::SetNextItemWidth(-40.f);
			ImGui::InputTextWithHint("##classfilter", ICON_FA_MAGNIFYING_GLASS " Search classes", classFilter_, sizeof classFilter_);
			ImGui::SameLine();
			if (ImGui::Button(ICON_FA_ROTATE)) g_loadClasses = true;
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("Read the loaded classes again (a level load brings its own)");
			ImGui::TextDisabled("%s", g_loadClasses ? "reading..." : g_classStatus.c_str());
			if (!ImGui::BeginChild("##classlist")) {
				ImGui::EndChild();
				return;
			}
			const std::string needle = Lower(classFilter_);
			if (needle.empty()) {
				// The tree, from the classes that extend nothing loaded (Object, the intrinsic ones)
				for (int i = 0; i < static_cast<int>(g_classes.size()); ++i)
					if (g_classes[i].super < 0) DrawClassNode(i, true);
			} else {
				std::vector<int> shown;
				for (int i = 0; i < static_cast<int>(g_classes.size()); ++i)
					if (Lower(g_classes[i].path).find(needle) != std::string::npos) shown.push_back(i);
				std::sort(shown.begin(), shown.end(), [](int a, int b) { return g_classes[a].name < g_classes[b].name; });
				ImGuiListClipper clipper;
				clipper.Begin(static_cast<int>(shown.size()));
				while (clipper.Step())
					for (int k = clipper.DisplayStart; k < clipper.DisplayEnd; ++k) {
						const ClassEntry& e = g_classes[shown[k]];
						ImGui::PushID(shown[k]);
						if (ImGui::Selectable(e.name.c_str(), e.handle == g_class)) g_class = e.handle;
						ImGui::SameLine();
						ImGui::TextDisabled("%s", e.path.c_str());
						ImGui::PopID();
					}
			}
			ImGui::EndChild();
		}

		void DrawClassNode(int i, bool root)
		{
			const ClassEntry& e = g_classes[i];
			ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_OpenOnDoubleClick | ImGuiTreeNodeFlags_SpanAvailWidth;
			if (e.children.empty()) flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
			if (e.handle == g_class) flags |= ImGuiTreeNodeFlags_Selected;
			if (root && e.name == "Object") ImGui::SetNextItemOpen(true, ImGuiCond_FirstUseEver);
			ImGui::PushID(i);
			const std::string label = e.children.empty() ? e.name : fmt::format("{}  ({})", e.name, e.children.size());
			const bool open = ImGui::TreeNodeEx("##class", flags, "%s", label.c_str());
			if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) g_class = e.handle;
			if (open && !e.children.empty()) {
				for (int c : e.children) DrawClassNode(c, false);
				ImGui::TreePop();
			}
			ImGui::PopID();
		}

		void DrawClass()
		{
			const ClassView& v = g_classView;
			if (!g_class.object) {
				ImGui::TextDisabled("Pick a class on the left");
				return;
			}
			if (!(v.handle == g_class)) {
				ImGui::TextDisabled("reading...");
				return;
			}
			if (!v.alive) {
				ImGui::TextDisabled("The class is gone (its package was unloaded)");
				return;
			}
			ImGui::TextUnformatted(v.path.c_str());
			if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) ImGui::SetClipboardText(v.path.c_str());
			ImGui::TextDisabled("Package %s, %d bytes, %d live instance(s)", v.package.c_str(), v.size, v.instances);

			Handle pick;	// A class clicked: explore it
			for (std::size_t i = 0; i < v.supers.size(); ++i) {
				if (i) ImGui::SameLine(0.f, 4.f);
				ImGui::TextDisabled(ICON_FA_ANGLE_RIGHT);
				ImGui::SameLine(0.f, 4.f);
				if (LinkButton(v.supers[i], fmt::format("s{}", i).c_str())) pick = v.supers[i].handle;
			}

			if (ImGui::Button(fmt::format(ICON_FA_MAGNIFYING_GLASS " Instances ({})", v.instances).c_str())) {
				std::snprintf(query_, sizeof query_, "%s", v.path.c_str());
				g_query = v.path;
				g_search = true;
				switchTo_ = 0;
			}
			ImGui::SameLine();
			ImGui::BeginDisabled(!v.defaults.handle.object);
			if (ImGui::Button(ICON_FA_CUBE " Default object")) {
				Select(v.defaults.handle);
				switchTo_ = 0;
			}
			ImGui::EndDisabled();
			ImGui::SameLine();
			if (ImGui::Button(ICON_FA_CIRCLE_INFO " Class object")) {
				Select(v.handle);
				switchTo_ = 0;
			}

			if (!v.subclasses.empty() && ImGui::TreeNode("Subclasses", "Subclasses (%zu)", v.subclasses.size())) {
				for (std::size_t i = 0; i < v.subclasses.size(); ++i)
					if (LinkButton(v.subclasses[i], fmt::format("d{}", i).c_str())) pick = v.subclasses[i].handle;
				ImGui::TreePop();
			}
			if (!v.states.empty() && ImGui::TreeNode("States", "States (%zu)", v.states.size())) {
				for (const std::string& s : v.states) ImGui::BulletText("%s", s.c_str());
				ImGui::TreePop();
			}

			ImGui::SetNextItemWidth(220.f);
			ImGui::InputTextWithHint("##members", ICON_FA_FILTER " Filter members", memberFilter_, sizeof memberFilter_);
			const std::string needle = Lower(memberFilter_);
			auto shows = [&](const std::string& name) { return needle.empty() || Lower(name).find(needle) != std::string::npos; };

			ImGui::SetNextItemOpen(true, ImGuiCond_FirstUseEver);
			if (ImGui::CollapsingHeader(fmt::format("Properties: {} declared here, {} inherited###props", v.declared.size(), v.inherited).c_str()) &&
				ImGui::BeginTable("##declared", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV)) {
				ImGui::TableSetupColumn("Offset", ImGuiTableColumnFlags_WidthFixed, 56.f);
				ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthStretch, 1.f);
				ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthStretch, 1.2f);
				ImGui::TableSetupColumn("Default", ImGuiTableColumnFlags_WidthStretch, 1.6f);
				ImGui::TableHeadersRow();
				for (const Row& r : v.declared) {
					if (!shows(r.name)) continue;
					ImGui::TableNextRow();
					ImGui::TableNextColumn();
					ImGui::TextDisabled("0x%04X", r.offset);
					ImGui::TableNextColumn();
					ImGui::TextDisabled("%s", r.type.c_str());
					ImGui::TableNextColumn();
					ImGui::TextUnformatted(r.name.c_str());
					ImGui::TableNextColumn();
					ImGui::TextUnformatted(r.value.c_str());
				}
				ImGui::EndTable();
			}
			if (ImGui::CollapsingHeader(fmt::format("Functions: {} declared here###funcs", v.functions.size()).c_str()) &&
				ImGui::BeginTable("##functions", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV)) {
				ImGui::TableSetupColumn("Function", ImGuiTableColumnFlags_WidthStretch, 1.f);
				ImGui::TableSetupColumn("Flags", ImGuiTableColumnFlags_WidthStretch, 1.f);
				for (const Function& f : v.functions) {
					if (!shows(f.name)) continue;
					ImGui::TableNextRow();
					ImGui::TableNextColumn();
					ImGui::TextUnformatted(f.name.c_str());
					ImGui::TableNextColumn();
					ImGui::TextDisabled("%s", f.flags.c_str());
				}
				ImGui::EndTable();
			}
			if (pick.object) g_class = pick;
		}

		// ---- The objects -----------------------------------------------------------------------------------------

		void DrawSearch()
		{
			for (const auto& [label, pick] : {std::pair{"My pawn", QuickPick::Pawn}, {"My controller", QuickPick::Controller},
				{"World info", QuickPick::World}, {"Look at", QuickPick::Crosshair}}) {
				if (ImGui::Button(label)) { g_pick = pick; switchTo_ = 2; }
				ImGui::SameLine();
			}
			ImGui::NewLine();
			for (const auto& [title, list] : {std::pair{"Pinned objects", &g_pins}, {"Recent selections", &g_history}}) {
				if (!ImGui::TreeNode(title)) continue;
				for (std::size_t i = list->size(); i > 0; --i) {
					const Link& item = (*list)[i - 1];
					if (LinkButton(item, fmt::format("{}{}", title, i).c_str())) { Select(item.handle); switchTo_ = 2; }
				}
				ImGui::TreePop();
			}
			if (ImGui::TreeNode("Actor filters")) {
				bool changed = ImGui::InputText("Class", actorClass_, sizeof actorClass_);
				changed |= ImGui::InputText("Tag", actorTag_, sizeof actorTag_);
				changed |= ImGui::InputText("Name contains", actorName_, sizeof actorName_);
				changed |= ImGui::DragFloat("Max distance (0 = unlimited)", &g_radius, 50.f, 0.f, 1000000.f, "%.0f");
				changed |= ImGui::Checkbox("Include subclasses", &g_subclasses);
				ImGui::SameLine();
				changed |= ImGui::Checkbox("Sort by distance", &g_sortDistance);
				if (changed) { g_actorClass = actorClass_; g_actorTag = actorTag_; g_actorName = actorName_; }
				if (ImGui::Button("List actors")) { query_[0] = '\0'; g_query.clear(); g_search = true; }
				ImGui::TreePop();
			}
			ImGui::SetNextItemWidth(-90.f);
			FocusSearch();
			const bool enter = ImGui::InputTextWithHint("##query", "Class, path or name (empty: actors in play)", query_, sizeof query_,
														ImGuiInputTextFlags_EnterReturnsTrue);
			ImGui::SameLine();
			if (ImGui::Button(ICON_FA_MAGNIFYING_GLASS " Find") || enter) {
				g_query = query_;
				g_search = true;
			}
			if (ImGui::Checkbox("Skip class defaults", &g_skipDefaults)) g_search = true;
			ImGui::TextDisabled("%s", g_search ? "searching..." : g_searchStatus.c_str());
			if (!ImGui::BeginChild("##results")) {
				ImGui::EndChild();
				return;
			}
			ImGuiListClipper clipper;
			clipper.Begin(static_cast<int>(g_results.size()));
			while (clipper.Step())
				for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
					ImGui::PushID(i);
					const Result& result = g_results[i];
					const std::string label = result.distance >= 0 ? fmt::format("{} ({:.0f} uu)", result.name, result.distance) : result.name;
					if (ImGui::Selectable(label.c_str(), result.handle == g_selected)) { Select(result.handle); switchTo_ = 2; }
					ImGui::PopID();
				}
			ImGui::EndChild();
		}

		void DrawObject()
		{
			ImGui::BeginDisabled(g_back.empty());
			if (ImGui::Button(ICON_FA_ARROW_LEFT)) {
				g_selected = g_back.back();
				g_back.pop_back();
				ClearPreview();
				ClearOutline();
				g_open.clear();
				g_pages.clear();
				g_propertyPage = 0;
				g_dirty = true;
			}
			ImGui::EndDisabled();
			ImGui::SameLine();
			const View& v = g_view;
			if (!g_status.empty()) ImGui::TextDisabled("%s", g_status.c_str());
			if (!v.selected.object || !(v.selected == g_selected)) {
				ImGui::TextDisabled("Pick an object on the left");
				return;
			}
			if (!v.alive) {
				ImGui::TextDisabled("The object is gone (destroyed, or its level unloaded)");
				return;
			}
			ImGui::TextUnformatted(v.fullName.c_str());
			if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) ImGui::SetClipboardText(v.fullName.c_str());
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("Right click: copy");
			ImGui::TextDisabled("%s", v.address.c_str());
			ImGui::SetNextItemWidth(110.f);
			ImGui::Combo("Copy as", &language_, "Lua\0C#\0C++\0");
			ImGui::SameLine();
			if (ImGui::Button("Dump object")) QueueDump(v.selected);
			const auto pinned = std::find_if(g_pins.begin(), g_pins.end(), [&](const Link& pin) { return pin.handle == v.selected; });
			if (ImGui::Button(pinned == g_pins.end() ? "Pin object" : "Unpin object")) {
				if (pinned != g_pins.end()) g_pins.erase(pinned);
				else if (g_pins.size() < 64) g_pins.push_back({v.fullName, v.selected});
			}

			Handle go;
			if (ImGui::TreeNode("Outers", "Outers (%zu)", v.outers.size())) {
				for (std::size_t i = 0; i < v.outers.size(); ++i)
					if (LinkButton(v.outers[i], fmt::format("o{}", i).c_str())) go = v.outers[i].handle;
				ImGui::TreePop();
			}
			if (ImGui::TreeNode("Classes", "Class chain (%zu)", v.classes.size())) {
				for (std::size_t i = 0; i < v.classes.size(); ++i) {
					if (i) {
						ImGui::SameLine(0.f, 4.f);
						ImGui::TextDisabled(ICON_FA_ANGLE_RIGHT);
						ImGui::SameLine(0.f, 4.f);
					}
					if (LinkButton(v.classes[i], fmt::format("c{}", i).c_str())) go = v.classes[i].handle;
				}
				ImGui::TreePop();
			}
			if (!v.archetype.label.empty()) {
				ImGui::TextDisabled("Archetype:");
				ImGui::SameLine();
				if (LinkButton(v.archetype, "arch")) go = v.archetype.handle;
			}

			ImGui::SetNextItemWidth(220.f);
			FocusSearch();
			if (ImGui::InputTextWithHint("##filter", ICON_FA_FILTER " Filter properties", filter_, sizeof filter_)) {
				g_filter = Lower(filter_);
				g_propertyPage = 0;
				g_dirty = true;
			}
			ImGui::SameLine();
			if (ImGui::Checkbox("Changed only", &g_changedOnly)) g_dirty = true;
			ImGui::SameLine();
			ImGui::TextDisabled("%zu rows, live", v.rows.size());
			if (v.propertyCount > kPropertyPageSize) {
				ImGui::SameLine();
				ImGui::BeginDisabled(v.propertyPage == 0);
				if (ImGui::SmallButton("Previous properties")) { g_propertyPage = v.propertyPage - 1; g_dirty = true; }
				ImGui::EndDisabled();
				ImGui::SameLine();
				ImGui::BeginDisabled((v.propertyPage + 1) * kPropertyPageSize >= v.propertyCount);
				if (ImGui::SmallButton("Next properties")) { g_propertyPage = v.propertyPage + 1; g_dirty = true; }
				ImGui::EndDisabled();
				ImGui::SameLine();
				ImGui::TextDisabled("Page %zu", v.propertyPage + 1);
			}
			const std::string needle = Lower(filter_);

			if (ImGui::BeginTable("##props", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV)) {
				ImGui::TableSetupScrollFreeze(0, 1);
				ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthStretch, 1.4f);
				ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthStretch, 1.f);
				ImGui::TableSetupColumn("Live value", ImGuiTableColumnFlags_WidthStretch, 2.f);
				ImGui::TableSetupColumn("Default", ImGuiTableColumnFlags_WidthStretch, 1.3f);
				ImGui::TableSetupColumn("Offset", ImGuiTableColumnFlags_WidthFixed, 56.f);
				ImGui::TableHeadersRow();
				std::string_view declaringClass;
				for (std::size_t i = 0; i < v.rows.size(); ++i) {
					const Row& r = v.rows[i];
					// The filter matches top-level properties; what is open under a match stays with it
					if (!needle.empty() && Lower(r.key.substr(0, r.key.find_first_of(".["))).find(needle) == std::string::npos) continue;
					if (r.declaring != declaringClass) {
						declaringClass = r.declaring;
						ImGui::TableNextRow();
						ImGui::TableNextColumn();
						ImGui::TextDisabled("%s", r.declaring.c_str());
					}
					ImGui::PushID(r.key.c_str());
					ImGui::TableNextRow();
					ImGui::TableNextColumn();
					ImGui::Indent(r.depth * 14.f);
					if (r.children) {
						bool open = g_open.contains(r.key);
						if (ImGui::ArrowButton("##open", open ? ImGuiDir_Down : ImGuiDir_Right)) {
							if (open) g_open.erase(r.key);
							else g_open.insert(r.key);
							g_dirty = true;
						}
						ImGui::SameLine();
					}
					ImGui::TextUnformatted(r.name.c_str());
					if (ImGui::BeginPopupContextItem("##property-actions")) {
						const char* type = r.scalar.type == MIRAGE_VALUE_BOOL ? "bool" : r.scalar.type == MIRAGE_VALUE_FLOAT ? "float" :
							r.scalar.type == MIRAGE_VALUE_INT ? "int" : r.kind == Kind::Str || r.kind == Kind::Name ? "std::string" :
							r.kind == Kind::Object || r.kind == Kind::Class || r.kind == Kind::Component ? "mirage::Object" : nullptr;
						if (ImGui::MenuItem("Copy path as code", nullptr, false, type != nullptr)) {
							const std::string snippet = inspector::Snippet(v.target, static_cast<inspector::Language>(language_),
								v.fullName, r.key, type, v.classPath, v.stableTag);
							ImGui::SetClipboardText(snippet.c_str());
						}
						if (ImGui::MenuItem("Watch property", nullptr, false, r.key.find('[') == std::string::npos)) {
							auto& watched = g_watch[v.classPath];
							if (watched.size() < 64) watched.insert(r.key);
						}
						ImGui::EndPopup();
					}
					if (r.hasDefault && r.defaultValue != r.value) { ImGui::SameLine(); ImGui::TextDisabled("*"); }
					ImGui::Unindent(r.depth * 14.f);
					ImGui::TableNextColumn();
					ImGui::TextDisabled("%s", r.type.c_str());
					if (!r.declaring.empty()) { ImGui::SameLine(); ImGui::TextDisabled("(%s)", r.declaring.c_str()); }
					ImGui::TableNextColumn();
					if (r.link.object) {
						if (LinkButton({r.value, r.link}, "v")) go = r.link;
					} else {
						ImGui::TextUnformatted(r.value.c_str());
					}
					if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) ImGui::SetClipboardText(r.value.c_str());
					if (ImGui::IsItemHovered() && (r.hasDefault || !r.readOnly.empty())) {
						ImGui::BeginTooltip();
						if (r.hasDefault) ImGui::Text("Default: %s", r.defaultValue.c_str());
						if (!r.readOnly.empty()) ImGui::TextUnformatted(r.readOnly.c_str());
						ImGui::EndTooltip();
					}
					if (r.count > kPageSize && g_open.contains(r.key)) {
						ImGui::SameLine();
						if (ImGui::SmallButton("Prev")) { g_pages[r.key] = std::max(0, PageStart(r) / kPageSize - 1); g_dirty = true; }
						ImGui::SameLine();
						if (ImGui::SmallButton("Next")) { g_pages[r.key] = std::min((r.count - 1) / kPageSize, PageStart(r) / kPageSize + 1); g_dirty = true; }
					}
					DrawEdit(v, r);
					ImGui::TableNextColumn();
					if (r.hasDefault) ImGui::TextUnformatted(r.defaultValue.empty() ? "\"\"" : r.defaultValue.c_str());
					ImGui::TableNextColumn();
					if (r.depth == 0) ImGui::TextDisabled("0x%04X", r.offset);
					ImGui::PopID();
				}
				ImGui::EndTable();
			}
			if (go.object) Select(go);
		}

		static void FocusSearch()
		{
			if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && ImGui::GetIO().KeyCtrl &&
				ImGui::IsKeyPressed(ImGuiKey_F)) ImGui::SetKeyboardFocusHere();
		}
	};
	MEM_MODULE(ObjectInspector)
}

std::string mirage::inspector::SelfTest()
{
	const auto* controller = game::Controller();
	auto* pawn = game::Pawn();
	const Handle player = HandleOf(pawn);
	if (!player.object || !controller) return "Player pawn or controller unavailable";
	View view;
	{
		std::lock_guard lock(g_lock);
		if (!Guard([&] { view = Read(player, true); })) return "Reading the player snapshot failed";
	}
	const auto find = [&](std::string_view key) -> const Row* {
		const auto it = std::find_if(view.rows.begin(), view.rows.end(), [&](const Row& row) { return row.key == key; });
		return it == view.rows.end() ? nullptr : &*it;
	};
	const Row* speed = find("GroundSpeed");
	const Row* location = find("Location");
	const Row* reference = find("Controller");
	if (!view.alive || !speed || speed->scalar.type != MIRAGE_VALUE_FLOAT || speed->scalar.f != pawn->GroundSpeed)
		return "GroundSpeed was not read from the pawn";
	if (!location || !location->value.starts_with("X=")) return "Location was not decoded as a vector";
	if (!reference || Resolve(reference->link) != controller) return "Controller reference did not resolve";
	const std::string owner = "mirage.object-inspector.selftest";
	const float original = speed->scalar.f;
	MirageValue changed = speed->scalar;
	changed.f += 37.f;
	const bool applied = Edit(player, "GroundSpeed", changed, owner) && pawn->GroundSpeed == changed.f;
	const auto result = mirage::changes::RevertAndForget(owner);
	if (!applied || result.restored != 1 || pawn->GroundSpeed != original) return "Pawn edit or transaction undo failed";
	auto* actor = pawn->Spawn(Classes::ADynamicSMActor_Spawnable::StaticClass(), nullptr, Classes::FName{},
		pawn->Location, pawn->Rotation, nullptr, true);
	const Handle removed = HandleOf(actor);
	if (actor) actor->Destroy();
	if (!removed.object || Resolve(removed)) return "The destroyed probe was not reported gone";
	const std::string lua = Snippet(view.target, Language::Lua, view.fullName, "GroundSpeed") +
		"\nassert(type(value) == 'number' and value == " + fmt::format("{:g}", original) + ")";
	const auto evaluated = mirage::mods::Eval("tech-demo", lua);
	return evaluated.ok ? std::string{} : "Generated Lua snippet failed: " + evaluated.error;
}
