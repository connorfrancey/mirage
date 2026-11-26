#include "features/misc/level_editor/camera.h"
#include "features/misc/level_editor/ui/ui_internal.h"
#include "runtime/mods/mods.h"

#include <algorithm>
#include <cfloat>
#include <mutex>

using namespace level_editor::ui_detail;

namespace level_editor
{
	void Ui::Tick()
	{
		const auto actors = Actors();
		std::vector<char> live(actors.size());
		for (std::size_t i = 0; i < actors.size(); ++i) live[i] = Live(static_cast<int>(i)) != nullptr;
		std::string map = mirage::layers::CurrentMap();
		std::lock_guard lock(view_);
		live_ = std::move(live);
		map_ = std::move(map);
	}

	void Ui::Post(std::string message)
	{
		std::lock_guard lock(view_);
		message_ = std::move(message);
		++messageSerial_;
	}

	void Ui::BeginOnce()
	{
		if (editing_) return;
		editing_ = true;
		Run([] { BeginEdit(); });
	}

	// --- Window

	bool Ui::Render()
	{
		const Snapshot s = Snap();
		{
			std::lock_guard lock(view_);
			liveNow_ = live_;
			mapNow_ = map_;
			if (messageSerial_ != seenSerial_) {
				seenSerial_ = messageSerial_;
				messageNow_ = message_;
				messageTime_ = ImGui::GetTime();
			}
		}
		const std::string primary = s.selection.empty() ? std::string() : s.actors[s.selection.back()].name;
		if (primary != lastPrimary_) {
			lastPrimary_ = primary;
			scrollToPrimary_ = !primary.empty(); // Picked in the world: bring it into view in the hierarchy
		}

		ImGui::SetNextWindowPos({360.f, 140.f}, ImGuiCond_FirstUseEver);
		ImGui::SetNextWindowSize({840.f, 540.f}, ImGuiCond_FirstUseEver);
		ImGui::SetNextWindowSizeConstraints({520.f, 320.f}, {FLT_MAX, FLT_MAX});
		bool open = true;
		if (ImGui::Begin("Level Editor", &open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_MenuBar)) {
			Menu(s);
			if (s.mod.empty()) {
				ImGui::TextDisabled("Choose a mod (File > Open mod) to edit the actors its layer places into the current level.");
			} else {
				Toolbar(s);
				ImGui::Separator();
				const float status = ImGui::GetFrameHeightWithSpacing();
				const float total = ImGui::GetContentRegionAvail().x;
				const float h = std::max(ImGui::GetContentRegionAvail().y - status, 80.f);
				leftWidth_ = std::clamp(leftWidth_, 160.f, std::max(total - 280.f, 160.f));

				ImGui::BeginChild("##hierarchy", {leftWidth_, h}, ImGuiChildFlags_Borders);
				Hierarchy(s);
				ImGui::EndChild();
				ImGui::SameLine(0.f, 0.f);
				ImGui::InvisibleButton("##splitter", {6.f, h});
				if (ImGui::IsItemActive()) leftWidth_ += ImGui::GetIO().MouseDelta.x;
				if (ImGui::IsItemHovered() || ImGui::IsItemActive()) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
				ImGui::SameLine(0.f, 0.f);
				ImGui::BeginChild("##right", {0.f, h}, ImGuiChildFlags_Borders);
				if (ImGui::BeginTabBar("##tabs")) {
					if (ImGui::BeginTabItem("Inspector")) {
						Inspector(s);
						ImGui::EndTabItem();
					}
					if (ImGui::BeginTabItem("Settings")) {
						SettingsTab();
						ImGui::EndTabItem();
					}
					if (ImGui::BeginTabItem("Help")) {
						HelpTab();
						ImGui::EndTabItem();
					}
					ImGui::EndTabBar();
				}
				ImGui::EndChild();
				Status(s);
			}
		}
		ImGui::End();

		if (!s.mod.empty()) {
			Viewport(s);
			Shortcuts(s);
		}
		return open;
	}

	void Ui::Menu(const Snapshot& s)
	{
		if (!ImGui::BeginMenuBar()) return;
		const bool has = !s.mod.empty();
		if (ImGui::BeginMenu("File")) {
			if (ImGui::BeginMenu("Open mod")) {
				for (const auto& m : mirage::mods::List())
					if (m.loaded && ImGui::MenuItem(m.id.c_str(), nullptr, m.id == s.mod))
						Run([this, id = m.id] {
							std::string error;
							if (!Open(id, &error)) Post("Open failed: " + error);
						});
				ImGui::EndMenu();
			}
			if (ImGui::MenuItem("Save", "Ctrl+S", false, has && s.dirty))
				Run([this] {
					std::string error;
					Post(Save(&error) ? "Saved" : "Save failed: " + error);
				});
			if (ImGui::MenuItem("Revert to saved", nullptr, false, has && s.dirty)) Run([mod = s.mod] { Open(mod); });
			ImGui::EndMenu();
		}
		if (ImGui::BeginMenu("Edit", has)) {
			if (ImGui::MenuItem("Undo", "Ctrl+Z", false, s.canUndo)) Run([] { Undo(); });
			if (ImGui::MenuItem("Redo", "Ctrl+Y", false, s.canRedo)) Run([] { Redo(); });
			ImGui::Separator();
			const bool any = !s.selection.empty();
			if (ImGui::MenuItem("Copy", "Ctrl+C", false, any)) Run([] { Copy(); });
			if (ImGui::MenuItem("Paste", "Ctrl+V", false, s.clipboard > 0)) Run([] { Paste(); });
			if (ImGui::MenuItem("Duplicate", "Ctrl+D", false, any)) Run([] { Duplicate(); });
			if (ImGui::MenuItem("Delete", "Del", false, any)) Run([] { DeleteSelected(); });
			ImGui::Separator();
			if (ImGui::MenuItem("Select all", "Ctrl+A")) Run([] { SelectAll(); });
			if (ImGui::MenuItem("Deselect", "Esc", false, any)) Run([] { Select(-1); });
			ImGui::EndMenu();
		}
		if (ImGui::BeginMenu("View")) {
			ImGui::MenuItem("Markers", nullptr, &settings_.markers);
			ImGui::MenuItem("Names", nullptr, &settings_.labels);
			ImGui::MenuItem("Orientation arrows", nullptr, &settings_.arrows);
			ImGui::MenuItem("Ground grid", nullptr, &settings_.ground);
			ImGui::EndMenu();
		}
		ImGui::EndMenuBar();
	}

	void Ui::Toolbar(const Snapshot& s)
	{
		struct ToolButton
		{
			const char *label, *key;
			Tool tool;
		};
		static const ToolButton tools[] = {{"Select", "Q", Tool::Select}, {"Move", "W", Tool::Translate}, {"Rotate", "E", Tool::Rotate}, {"Scale", "R", Tool::Scale}};
		for (int i = 0; i < 4; ++i) {
			if (i) ImGui::SameLine(0.f, 2.f);
			if (ToggleButton(tools[i].label, settings_.tool == tools[i].tool)) settings_.tool = tools[i].tool;
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s tool (%s)", tools[i].label, tools[i].key);
		}
		ImGui::SameLine();
		if (ImGui::Button(settings_.space == Space::World ? "World" : "Local", {56.f, 0.f})) settings_.space = settings_.space == Space::World ? Space::Local : Space::World;
		if (ImGui::IsItemHovered()) ImGui::SetTooltip("Gizmo axes: world or the actor's own (X). Several selected always use the world's.");
		ImGui::SameLine();
		if (ToggleButton("Camera", camera::Active())) {
			std::string error;
			if (camera::Active()) camera::Stop();
			else if (!camera::Start(&error)) Post("Editor camera: " + error);
		}
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip("Editor camera: hold the right mouse button over the world to look, WASD to move, Q/E down and up,\nShift faster, the wheel sets the speed. F frames the selection. Off: back to Faith's view.");
		ImGui::SameLine();
		ImGui::Checkbox("Snap", &settings_.snap);
		ImGui::SameLine();
		ImGui::SetNextItemWidth(56.f);
		ImGui::InputFloat("##grid", &settings_.grid, 0.f, 0.f, "%.0f");
		settings_.grid = std::max(settings_.grid, 0.f);
		if (ImGui::IsItemHovered()) ImGui::SetTooltip("Grid, in units. Rotation and scale snap steps are in Settings.");
		ImGui::SameLine();
		ImGui::BeginDisabled(!s.canUndo);
		if (ImGui::Button("Undo")) Run([] { Undo(); });
		ImGui::EndDisabled();
		ImGui::SameLine(0.f, 2.f);
		ImGui::BeginDisabled(!s.canRedo);
		if (ImGui::Button("Redo")) Run([] { Redo(); });
		ImGui::EndDisabled();
		ImGui::SameLine();
		ImGui::BeginDisabled(!s.dirty);
		if (ImGui::Button("Save"))
			Run([this] {
				std::string error;
				Post(Save(&error) ? "Saved" : "Save failed: " + error);
			});
		ImGui::EndDisabled();

		ImGui::SetNextItemWidth(260.f);
		ImGui::InputText("##class", class_, sizeof class_);
		ImGui::SameLine(0.f, 2.f);
		if (ImGui::BeginCombo("##classes", "", ImGuiComboFlags_NoPreview)) {
			std::vector<std::string> list = recent_;
			for (const EditActor& a : s.actors)
				if (!a.cls.empty() && std::find(list.begin(), list.end(), a.cls) == list.end()) list.push_back(a.cls);
			if (list.empty()) ImGui::TextDisabled("(no classes yet)");
			for (const std::string& c : list)
				if (ImGui::Selectable(c.c_str())) std::snprintf(class_, sizeof class_, "%s", c.c_str());
			ImGui::EndCombo();
		}
		if (ImGui::IsItemHovered()) ImGui::SetTooltip("Classes in this level and added lately");
		ImGui::SameLine();
		if (ImGui::Button("Add at view") && class_[0]) {
			const std::string cls = class_;
			recent_.erase(std::remove(recent_.begin(), recent_.end(), cls), recent_.end());
			recent_.insert(recent_.begin(), cls);
			if (recent_.size() > 8) recent_.pop_back();
			Run([cls] { Add(cls); });
		}
		if (ImGui::IsItemHovered()) ImGui::SetTooltip("Places a new actor of this class in front of the camera");
	}

	void Ui::Status(const Snapshot& s)
	{
		ImGui::TextDisabled("levels/%s.toml", mapNow_.empty() ? "(no level)" : mapNow_.c_str());
		ImGui::SameLine();
		ImGui::TextDisabled("| %zu actors | %zu selected | %zu undo", s.actors.size(), s.selection.size(), s.undoDepth);
		if (s.dirty) {
			ImGui::SameLine();
			ImGui::TextColored({1.f, 0.67f, 0.16f, 1.f}, "| unsaved");
		}
		if (ImGui::GetTime() - messageTime_ < 5.0) {
			ImGui::SameLine();
			ImGui::Text("| %s", messageNow_.c_str());
		}
	}

}
