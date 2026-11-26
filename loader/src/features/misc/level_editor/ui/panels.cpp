// The level editor's side panels: the hierarchy (the layer's entries), the inspector (the selected entry), settings and
// help. Every edit is queued to the game thread (Run), where the working copy lives.

#include "features/misc/level_editor/scene.h"
#include "features/misc/level_editor/ui/ui_internal.h"

#include <algorithm>
#include <cctype>
#include <cstdio>

namespace level_editor
{
	namespace ui_detail
	{
		bool ToggleButton(const char* label, bool on)
		{
			if (on) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
			const bool clicked = ImGui::Button(label);
			if (on) ImGui::PopStyleColor();
			return clicked;
		}
	}

	namespace
	{
		bool Contains(const std::string& text, const char* filter)
		{
			if (!filter[0]) return true;
			const std::string f = filter;
			return std::search(text.begin(), text.end(), f.begin(), f.end(), [](char a, char b) {
					   return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
				   }) != text.end();
		}

		bool Selected(const Snapshot& s, int i) { return std::find(s.selection.begin(), s.selection.end(), i) != s.selection.end(); }
	}

	// The entries as a tree (scene.h): children under their parent, drag one onto another to put it under it, onto the
	// empty space below to move it to the top level. A search shows the matches as a flat list.
	void Ui::Hierarchy(const Snapshot& s)
	{
		static constexpr const char* kPayload = "MIRAGE_LEVEL_ENTRIES";
		ImGui::SetNextItemWidth(-1.f);
		ImGui::InputTextWithHint("##filter", "Search name or class", filter_, sizeof filter_);
		ImGui::BeginChild("##entries");
		const int primary = s.selection.empty() ? -1 : s.selection.back();
		const bool flat = filter_[0] != 0;
		std::vector<int> depth, order;
		if (flat)
			for (int i = 0; i < static_cast<int>(s.actors.size()); ++i) {
				if (Contains(s.actors[i].name, filter_) || Contains(s.actors[i].cls, filter_)) order.push_back(i);
			}
		else
			order = scene::TreeOrder(s.actors, &depth);

		// What a drag carries: the selection when it starts on a selected entry, else that entry
		auto dragged = [&](int i) { return Selected(s, i) ? s.selection : std::vector<int>{i}; };
		auto dropTarget = [&](int parent) {
			if (!ImGui::BeginDragDropTarget()) return;
			if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload(kPayload)) {
				const int* data = static_cast<const int*>(p->Data);
				std::vector<int> children(data, data + p->DataSize / static_cast<int>(sizeof(int)));
				Run([this, children, parent] {
					if (SetParent(children, parent) == 0) Post("Can't put an entry under itself or its own children");
				});
			}
			ImGui::EndDragDropTarget();
		};

		int pushed = 0;			// Tree levels open (TreePush'ed)
		int collapsed = -1;		// The depth of a closed node whose descendants are skipped (-1: none)
		for (std::size_t k = 0; k < order.size(); ++k) {
			const int i = order[k], d = flat ? 0 : depth[k];
			if (collapsed >= 0) {
				if (d > collapsed) continue;
				collapsed = -1;
			}
			while (pushed > d) {
				ImGui::TreePop();
				--pushed;
			}
			const EditActor& a = s.actors[i];
			ImGui::PushID(i);
			const bool locked = i < static_cast<int>(s.locked.size()) && s.locked[i];
			if (ImGui::SmallButton(locked ? "L" : " ")) Run([i, locked] { SetLocked(i, !locked); });
			if (ImGui::IsItemHovered()) ImGui::SetTooltip(locked ? "Locked: can't be picked or moved (click to unlock)" : "Lock");
			ImGui::SameLine();

			const bool spawned = i < static_cast<int>(liveNow_.size()) && liveNow_[i];
			const std::string label = (a.name.empty() ? std::string("(unnamed)") : a.name) + (spawned ? "" : "  (new)");
			const bool hasChildren = !flat && k + 1 < order.size() && depth[k + 1] > d;
			ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_DefaultOpen;
			if (Selected(s, i)) flags |= ImGuiTreeNodeFlags_Selected;
			if (!hasChildren) flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
			const bool open = ImGui::TreeNodeEx("##node", flags, "%s", label.c_str());

			if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) {
				const ImGuiIO& io = ImGui::GetIO();
				if (io.KeyCtrl)
					Run([i] { SelectToggle(i); });
				else if (io.KeyShift && primary >= 0) {
					// A range in the order shown
					const auto at = [&](int e) { return std::find(order.begin(), order.end(), e) - order.begin(); };
					const auto lo = std::min(at(primary), at(i)), hi = std::max(at(primary), at(i));
					std::vector<int> range;
					for (auto p = lo; p <= hi && p < static_cast<std::ptrdiff_t>(order.size()); ++p) range.push_back(order[static_cast<std::size_t>(p)]);
					Run([range] { SelectSet(range, true); });
				} else
					Run([i] { Select(i); });
			}
			if (i == primary && scrollToPrimary_) {
				ImGui::SetScrollHereY();
				scrollToPrimary_ = false;
			}
			if (ImGui::IsItemHovered() && !ImGui::GetDragDropPayload()) ImGui::SetTooltip("%s", a.cls.c_str());
			if (ImGui::BeginDragDropSource()) {
				const std::vector<int> carried = dragged(i);
				ImGui::SetDragDropPayload(kPayload, carried.data(), carried.size() * sizeof(int));
				if (carried.size() == 1)
					ImGui::TextUnformatted(a.name.c_str());
				else
					ImGui::Text("%zu entries", carried.size());
				ImGui::EndDragDropSource();
			}
			dropTarget(i);
			if (ImGui::BeginPopupContextItem("##entry")) {
				if (!Selected(s, i)) Run([i] { Select(i); });
				if (ImGui::MenuItem("Duplicate", "Ctrl+D")) Run([] { Duplicate(); });
				if (ImGui::MenuItem("Copy", "Ctrl+C")) Run([] { Copy(); });
				if (ImGui::MenuItem(locked ? "Unlock" : "Lock")) Run([i, locked] { SetLocked(i, !locked); });
				if (!a.parent.empty() && ImGui::MenuItem("Move to top level")) Run([sel = dragged(i)] { SetParent(sel, -1); });
				ImGui::Separator();
				if (ImGui::MenuItem("Delete", "Del")) Run([] { DeleteSelected(); });
				ImGui::EndPopup();
			}
			ImGui::PopID();
			if (hasChildren) {
				if (open)
					++pushed;
				else
					collapsed = d;
			}
		}
		while (pushed > 0) {
			ImGui::TreePop();
			--pushed;
		}
		if (s.actors.empty()) ImGui::TextDisabled("No actors yet: add one at the view.");
		// The empty space below the tree: a drop here moves entries to the top level
		const ImVec2 rest = ImGui::GetContentRegionAvail();
		if (!flat && rest.y > 4.f) {
			ImGui::InvisibleButton("##toplevel", {std::max(rest.x, 1.f), rest.y});
			dropTarget(-1);
		}
		ImGui::EndChild();
	}

	void Ui::Inspector(const Snapshot& s)
	{
		if (s.selection.empty()) {
			ImGui::TextDisabled("Select an actor in the hierarchy, or click it in the world.");
			return;
		}
		const int i = s.selection.back();
		if (i < 0 || i >= static_cast<int>(s.actors.size())) return;
		EditActor a = s.actors[i];
		if (s.selection.size() > 1) ImGui::TextDisabled("%zu selected: editing %s", s.selection.size(), a.name.c_str());

		// Name and class apply on Enter, as one undo step each
		char name[128], cls[256];
		std::snprintf(name, sizeof name, "%s", a.name.c_str());
		std::snprintf(cls, sizeof cls, "%s", a.cls.c_str());
		if (ImGui::InputText("Name", name, sizeof name, ImGuiInputTextFlags_EnterReturnsTrue)) {
			a.name = name;
			Run([i, a] { BeginEdit(); Set(i, a); });
		}
		if (ImGui::InputText("Class", cls, sizeof cls, ImGuiInputTextFlags_EnterReturnsTrue)) {
			a.cls = cls;
			Run([i, a] { BeginEdit(); Set(i, a); });
		}

		// Transform: dragged live, one undo step per widget use
		const bool locked = i < static_cast<int>(s.locked.size()) && s.locked[i];
		ImGui::BeginDisabled(locked);
		bool changed = false, released = false;
		changed |= ImGui::DragFloat3("Location", a.location, 4.f, 0.f, 0.f, "%.0f");
		released |= ImGui::IsItemDeactivated();
		float degrees[3];
		for (int k = 0; k < 3; ++k) degrees[k] = static_cast<float>(a.rotation[k]) / math::kDegToUnits;
		if (ImGui::DragFloat3("Rotation", degrees, 0.5f, 0.f, 0.f, "%.1f deg")) {
			for (int k = 0; k < 3; ++k) a.rotation[k] = static_cast<int>(std::lround(degrees[k] * math::kDegToUnits));
			changed = true;
		}
		released |= ImGui::IsItemDeactivated();
		changed |= ImGui::DragFloat("Scale", &a.scale, 0.01f, 0.01f, 100.f, "%.2f");
		released |= ImGui::IsItemDeactivated();
		ImGui::EndDisabled();
		if (locked) ImGui::TextDisabled("Locked (unlock it in the hierarchy to move it)");
		if (changed) {
			BeginOnce();
			Run([i, a] { Set(i, a); });
		}
		if (released) editing_ = false;

		if (const int p = scene::IndexOfId(s.actors, a.parent); p >= 0) ImGui::TextDisabled("Under %s (drag it in the hierarchy to change)", s.actors[p].name.c_str());
		if (!a.mesh.empty()) ImGui::TextDisabled("Mesh: %s", a.mesh.c_str());
		if (!a.properties.empty() && ImGui::TreeNode("##props", "Properties (%zu, kept as saved)", a.properties.size())) {
			for (const auto& [path, value] : a.properties) ImGui::TextDisabled("%s = %s", path.c_str(), value.c_str());
			ImGui::TreePop();
		}
		ImGui::Spacing();
		if (ImGui::Button("Delete")) Run([] { DeleteSelected(); });
	}

	void Ui::SettingsTab()
	{
		ImGui::SeparatorText("Snapping");
		ImGui::Checkbox("Snap", &settings_.snap);
		ImGui::DragFloat("Grid (units)", &settings_.grid, 1.f, 0.f, 4096.f, "%.0f");
		ImGui::DragFloat("Angle (degrees)", &settings_.angle, 0.5f, 0.f, 90.f, "%.1f");
		ImGui::DragFloat("Scale step", &settings_.scaleStep, 0.01f, 0.f, 4.f, "%.2f");
		ImGui::SeparatorText("View");
		ImGui::DragFloat("Gizmo size (px)", &settings_.gizmoSize, 1.f, 40.f, 400.f, "%.0f");
		ImGui::DragFloat("Label range", &settings_.labelRange, 50.f, 0.f, 50000.f, "%.0f");
		ImGui::Checkbox("Markers", &settings_.markers);
		ImGui::Checkbox("Names", &settings_.labels);
		ImGui::Checkbox("Orientation arrows", &settings_.arrows);
		ImGui::Checkbox("Ground grid", &settings_.ground);
	}

	void Ui::HelpTab()
	{
		static const char* const kKeys[][2] = {
			{"Q / W / E / R", "Select, move, rotate, scale tool"},
			{"Click", "Pick the actor under the cursor (Ctrl: add or remove)"},
			{"Drag a handle", "Move, turn or scale the selection (Esc or right click cancels)"},
			{"Ctrl+Z / Ctrl+Y", "Undo, redo"},
			{"Ctrl+C / Ctrl+V / Ctrl+D", "Copy, paste, duplicate"},
			{"Del", "Delete the selection"},
			{"Ctrl+A / Esc", "Select all, deselect"},
			{"Ctrl+S", "Save the layer"},
		};
		if (ImGui::BeginTable("##keys", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
			for (const auto& k : kKeys) {
				ImGui::TableNextRow();
				ImGui::TableNextColumn();
				ImGui::TextUnformatted(k[0]);
				ImGui::TableNextColumn();
				ImGui::TextDisabled("%s", k[1]);
			}
			ImGui::EndTable();
		}
		ImGui::TextWrapped("Moving, turning and scaling show at once. Adding, deleting, renaming and changing a class show "
						   "after Save, which writes the mod's levels/<map>.toml and spawns the layer again.");
	}
}
