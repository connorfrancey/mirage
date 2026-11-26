// The level editor's model (see level_editor.h): the working copy lives here, behind one lock.

#include "features/misc/level_editor/level_editor.h"
#include "features/misc/level_editor/scene.h"
#include "features/misc/level_editor/util.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <set>
#include <unordered_map>

namespace level_editor
{
	namespace
	{
		struct Frame
		{
			std::vector<EditActor> actors;
			std::vector<std::string> selection;
		};

		constexpr std::size_t kHistory = 128;

		std::mutex g_lock;
		std::string g_mod;
		std::vector<EditActor> g_actors;
		std::vector<std::string> g_sel; // By name, so it survives undo, redo and reordering; the last one is the primary
		std::set<std::string> g_locked;
		std::vector<Frame> g_undo, g_redo;
		std::vector<EditActor> g_clip;
		bool g_dirty = false;

		// All of these expect g_lock to be held
		int IndexOf(const std::string& name)
		{
			for (int i = 0; i < static_cast<int>(g_actors.size()); ++i)
				if (g_actors[i].name == name) return i;
			return -1;
		}

		void PlaceEntry(const EditActor& a)
		{
			if (auto* actor = mirage::layers::Find(g_mod, a.name)) mirage::layers::Place(actor, a.location, a.rotation, a.scale);
		}

		void PlaceAll()
		{
			for (const EditActor& a : g_actors) PlaceEntry(a);
		}

		void Checkpoint()
		{
			g_undo.push_back({g_actors, g_sel});
			if (g_undo.size() > kHistory) g_undo.erase(g_undo.begin());
			g_redo.clear();
		}

		// "Door" -> "Door_1"; "Door_1" -> "Door_2"
		std::string UniqueCopy(std::string stem)
		{
			if (stem.empty()) stem = "Actor";
			const std::size_t p = stem.find_last_not_of("0123456789");
			if (p != std::string::npos && p + 1 < stem.size() && stem[p] == '_') stem.resize(p);
			for (int n = 1;; ++n) {
				std::string candidate = stem + "_" + std::to_string(n);
				if (IndexOf(candidate) < 0) return candidate;
			}
		}

		void Forget(const std::string& name)
		{
			g_sel.erase(std::remove(g_sel.begin(), g_sel.end(), name), g_sel.end());
			g_locked.erase(name);
		}

		// Removing entry `i`: its children move up to its own parent
		void LiftChildren(int i)
		{
			const std::string id = g_actors[i].id, parent = g_actors[i].parent;
			for (EditActor& a : g_actors)
				if (a.parent == id) a.parent = parent;
		}

		void AddCopies(const std::vector<EditActor>& source, float offset)
		{
			// Copies get new ids; a copy whose parent was copied with it goes under that parent's copy
			std::unordered_map<std::string, std::string> newId;
			for (const EditActor& c : source) newId[c.id] = scene::NewId();
			std::vector<std::string> made;
			for (EditActor c : source) {
				c.name = UniqueCopy(c.name);
				c.id = newId[c.id];
				if (const auto it = newId.find(c.parent); it != newId.end()) c.parent = it->second;
				c.location[0] += offset;
				c.location[1] += offset;
				made.push_back(c.name);
				g_actors.push_back(std::move(c));
			}
			g_sel = std::move(made);
			g_dirty = true;
		}
	}

	// --- Loading and saving

	bool Open(const std::string& modId, std::string* error)
	{
		std::vector<EditActor> actors;
		if (!mirage::layers::Read(modId, actors, error)) return false;
		scene::Repair(actors); // Entries from before the scene graph (or hand edits) get ids; the next save keeps them
		std::lock_guard lock(g_lock);
		g_mod = modId;
		g_actors = std::move(actors);
		g_sel.clear();
		g_locked.clear();
		g_undo.clear();
		g_redo.clear();
		g_dirty = false;
		return true;
	}

	bool Save(std::string* error)
	{
		std::lock_guard lock(g_lock);
		if (g_mod.empty()) {
			if (error) *error = "no mod open";
			return false;
		}
		if (!mirage::layers::Write(g_mod, g_actors, error)) return false;
		g_dirty = false;
		return true;
	}

	std::string Mod()
	{
		std::lock_guard lock(g_lock);
		return g_mod;
	}

	std::vector<EditActor> Actors()
	{
		std::lock_guard lock(g_lock);
		return g_actors;
	}

	bool Dirty()
	{
		std::lock_guard lock(g_lock);
		return g_dirty;
	}

	Classes::AActor* Live(int i)
	{
		std::lock_guard lock(g_lock);
		if (i < 0 || i >= static_cast<int>(g_actors.size())) return nullptr;
		return mirage::layers::Find(g_mod, g_actors[i].name);
	}

	Snapshot Snap()
	{
		std::lock_guard lock(g_lock);
		Snapshot s;
		s.mod = g_mod;
		s.actors = g_actors;
		for (const std::string& name : g_sel)
			if (const int i = IndexOf(name); i >= 0) s.selection.push_back(i);
		s.locked.assign(g_actors.size(), 0);
		for (std::size_t i = 0; i < g_actors.size(); ++i) s.locked[i] = g_locked.count(g_actors[i].name) ? 1 : 0;
		s.dirty = g_dirty;
		s.canUndo = !g_undo.empty();
		s.canRedo = !g_redo.empty();
		s.undoDepth = g_undo.size();
		s.clipboard = g_clip.size();
		return s;
	}

	// --- Editing

	int Add(const std::string& cls)
	{
		EditActor a;
		a.cls = cls;
		a.id = scene::NewId();
		if (const rmath::Camera cam = game::GetCamera(); cam.valid) {
			const float k = 2.f * rmath::kPi / 65536.f, p = static_cast<float>(cam.pitch & 0xFFFF) * k,
						y = static_cast<float>(cam.yaw & 0xFFFF) * k;
			a.location[0] = cam.pos.x + std::cos(p) * std::cos(y) * 400.f;
			a.location[1] = cam.pos.y + std::cos(p) * std::sin(y) * 400.f;
			a.location[2] = cam.pos.z + std::sin(p) * 400.f;
			a.rotation[1] = cam.yaw;
		}
		std::lock_guard lock(g_lock);
		Checkpoint();
		for (int n = 1;; ++n) {
			a.name = "Actor" + std::to_string(n);
			if (IndexOf(a.name) < 0) break;
		}
		g_sel = {a.name};
		g_actors.push_back(std::move(a));
		g_dirty = true;
		return static_cast<int>(g_actors.size()) - 1;
	}

	void Set(int i, const EditActor& a)
	{
		std::lock_guard lock(g_lock);
		if (i < 0 || i >= static_cast<int>(g_actors.size())) return;
		EditActor next = a;
		const std::string old = g_actors[i].name;
		const int other = IndexOf(next.name);
		if (next.name.empty() || (other >= 0 && other != i)) next.name = old; // names stay unique
		if (next.name == old)
			PlaceEntry(next);
		else {
			std::replace(g_sel.begin(), g_sel.end(), old, next.name);
			if (g_locked.erase(old)) g_locked.insert(next.name);
		}
		g_actors[i] = std::move(next);
		g_dirty = true;
	}

	void Remove(int i)
	{
		std::lock_guard lock(g_lock);
		if (i < 0 || i >= static_cast<int>(g_actors.size())) return;
		Checkpoint();
		Forget(g_actors[i].name);
		LiftChildren(i);
		g_actors.erase(g_actors.begin() + i);
		g_dirty = true;
	}

	void DeleteSelected()
	{
		std::lock_guard lock(g_lock);
		if (g_sel.empty()) return;
		Checkpoint();
		for (const std::string& name : g_sel)
			if (const int i = IndexOf(name); i >= 0) {
				LiftChildren(i);
				g_actors.erase(g_actors.begin() + i);
			}
		for (const std::string& name : g_sel) g_locked.erase(name);
		g_sel.clear();
		g_dirty = true;
	}

	void Duplicate()
	{
		std::lock_guard lock(g_lock);
		std::vector<EditActor> source;
		for (const std::string& name : g_sel)
			if (const int i = IndexOf(name); i >= 0) source.push_back(g_actors[i]);
		if (source.empty()) return;
		Checkpoint();
		AddCopies(source, 64.f);
	}

	void Copy()
	{
		std::lock_guard lock(g_lock);
		std::vector<EditActor> source;
		for (const std::string& name : g_sel)
			if (const int i = IndexOf(name); i >= 0) source.push_back(g_actors[i]);
		if (!source.empty()) g_clip = std::move(source);
	}

	void Paste()
	{
		std::lock_guard lock(g_lock);
		if (g_clip.empty()) return;
		Checkpoint();
		AddCopies(g_clip, 64.f);
	}

	void SetMany(const std::vector<Edit>& edits)
	{
		std::lock_guard lock(g_lock);
		for (const Edit& e : edits) {
			if (e.index < 0 || e.index >= static_cast<int>(g_actors.size())) continue;
			EditActor& a = g_actors[e.index];
			for (int k = 0; k < 3; ++k) a.location[k] = e.location[k], a.rotation[k] = e.rotation[k];
			a.scale = e.scale;
			PlaceEntry(a);
		}
		g_dirty = true;
	}

	void Drag(int axis, float value, float grid)
	{
		std::lock_guard lock(g_lock);
		if (g_sel.empty() || axis < 0 || axis > 2) return;
		const int i = IndexOf(g_sel.back());
		if (i < 0) return;
		EditActor& a = g_actors[i];
		a.location[axis] = grid > 0.f ? std::round(value / grid) * grid : value;
		PlaceEntry(a);
		g_dirty = true;
	}

	// --- History

	void BeginEdit()
	{
		std::lock_guard lock(g_lock);
		Checkpoint();
	}

	void CancelEdit()
	{
		std::lock_guard lock(g_lock);
		if (g_undo.empty()) return;
		Frame f = std::move(g_undo.back());
		g_undo.pop_back();
		g_actors = std::move(f.actors);
		g_sel = std::move(f.selection);
		PlaceAll();
	}

	void Undo()
	{
		std::lock_guard lock(g_lock);
		if (g_undo.empty()) return;
		g_redo.push_back({g_actors, g_sel});
		Frame f = std::move(g_undo.back());
		g_undo.pop_back();
		g_actors = std::move(f.actors);
		g_sel = std::move(f.selection);
		g_dirty = true;
		PlaceAll();
	}

	void Redo()
	{
		std::lock_guard lock(g_lock);
		if (g_redo.empty()) return;
		g_undo.push_back({g_actors, g_sel});
		Frame f = std::move(g_redo.back());
		g_redo.pop_back();
		g_actors = std::move(f.actors);
		g_sel = std::move(f.selection);
		g_dirty = true;
		PlaceAll();
	}

	// --- Selection

	int Selected()
	{
		std::lock_guard lock(g_lock);
		return g_sel.empty() ? -1 : IndexOf(g_sel.back());
	}

	void Select(int i)
	{
		std::lock_guard lock(g_lock);
		g_sel.clear();
		if (i >= 0 && i < static_cast<int>(g_actors.size())) g_sel.push_back(g_actors[i].name);
	}

	void SelectToggle(int i)
	{
		std::lock_guard lock(g_lock);
		if (i < 0 || i >= static_cast<int>(g_actors.size())) return;
		const std::string& name = g_actors[i].name;
		const auto it = std::find(g_sel.begin(), g_sel.end(), name);
		if (it != g_sel.end())
			g_sel.erase(it);
		else
			g_sel.push_back(name);
	}

	void SelectAdd(int i)
	{
		std::lock_guard lock(g_lock);
		if (i < 0 || i >= static_cast<int>(g_actors.size())) return;
		const std::string& name = g_actors[i].name;
		g_sel.erase(std::remove(g_sel.begin(), g_sel.end(), name), g_sel.end());
		g_sel.push_back(name); // becomes the primary
	}

	void SelectSet(const std::vector<int>& indices, bool additive)
	{
		std::lock_guard lock(g_lock);
		if (!additive) g_sel.clear();
		for (int i : indices) {
			if (i < 0 || i >= static_cast<int>(g_actors.size())) continue;
			const std::string& name = g_actors[i].name;
			if (std::find(g_sel.begin(), g_sel.end(), name) == g_sel.end()) g_sel.push_back(name);
		}
	}

	void SelectAll()
	{
		std::lock_guard lock(g_lock);
		g_sel.clear();
		for (const EditActor& a : g_actors) g_sel.push_back(a.name);
	}

	int SetParent(const std::vector<int>& children, int parent)
	{
		std::lock_guard lock(g_lock);
		const int n = static_cast<int>(g_actors.size());
		if (parent >= n) return 0;
		const std::string parentId = parent >= 0 ? g_actors[parent].id : std::string();
		std::vector<int> moving;
		for (int c : children) {
			if (c < 0 || c >= n || c == parent || g_actors[c].parent == parentId) continue;
			// Under one of its own descendants would make a cycle
			if (parent >= 0 && scene::IsAncestor(g_actors, g_actors[c].id, parentId)) continue;
			moving.push_back(c);
		}
		if (moving.empty()) return 0;
		Checkpoint();
		for (int c : moving) g_actors[c].parent = parentId;
		g_dirty = true;
		return static_cast<int>(moving.size());
	}

	void SetLocked(int i, bool locked)
	{
		std::lock_guard lock(g_lock);
		if (i < 0 || i >= static_cast<int>(g_actors.size())) return;
		if (locked)
			g_locked.insert(g_actors[i].name);
		else
			g_locked.erase(g_actors[i].name);
	}

	// --- The camera

	bool Project(const rmath::Camera& camera, const float world[3], float w, float h, float& x, float& y)
	{
		if (!camera.valid) return false;
		return math::ToScreen(math::ViewOf(camera, w, h), math::Vec3{world[0], world[1], world[2]}, x, y);
	}

	int Pick(float x, float y, float w, float h)
	{
		const rmath::Camera camera = game::GetCamera();
		std::lock_guard lock(g_lock);
		g_sel.clear();
		if (!camera.valid) return -1;
		const math::View v = math::ViewOf(camera, w, h);
		float best = 20.f; // pixels
		int hit = -1;
		for (int i = 0; i < static_cast<int>(g_actors.size()); ++i) {
			if (g_locked.count(g_actors[i].name)) continue;
			float sx, sy;
			const float* l = g_actors[i].location;
			if (!math::ToScreen(v, math::Vec3{l[0], l[1], l[2]}, sx, sy)) continue;
			const float d = std::hypot(sx - x, sy - y);
			if (d < best) best = d, hit = i;
		}
		if (hit >= 0) g_sel.push_back(g_actors[hit].name);
		return hit;
	}
}