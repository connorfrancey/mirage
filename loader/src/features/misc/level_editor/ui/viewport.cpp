// The level editor in the world: markers, names, orientation arrows and a ground grid drawn over the game, picking with
// the mouse, the transform gizmo, and the keyboard shortcuts.

#include "features/misc/level_editor/camera.h"
#include "features/misc/level_editor/ui/ui_internal.h"

#include <algorithm>
#include <cmath>

namespace level_editor
{
	namespace
	{
		constexpr float kPickPixels = 20.f;
		const ImU32 kMarker = IM_COL32(120, 200, 255, 220), kMarkerSelected = IM_COL32(255, 210, 80, 255),
					kMarkerLocked = IM_COL32(150, 150, 150, 160), kGrid = IM_COL32(255, 255, 255, 40);

		// The unlocked entry drawn nearest the cursor within kPickPixels (-1: none)
		int PickAt(const Snapshot& s, const math::View& v, ImVec2 m)
		{
			float best = kPickPixels;
			int hit = -1;
			for (int i = 0; i < static_cast<int>(s.actors.size()); ++i) {
				if (i < static_cast<int>(s.locked.size()) && s.locked[i]) continue;
				const float* l = s.actors[i].location;
				float x, y;
				if (!math::ToScreen(v, math::Vec3{l[0], l[1], l[2]}, x, y)) continue;
				const float d = std::hypot(x - m.x, y - m.y);
				if (d < best) best = d, hit = i;
			}
			return hit;
		}
	}

	void Ui::Fly()
	{
		const ImGuiIO& io = ImGui::GetIO();
		if (!camera::Active()) {
			flying_ = false;
			return;
		}
		if (!io.WantCaptureMouse && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) flying_ = true;
		if (!ImGui::IsMouseDown(ImGuiMouseButton_Right)) flying_ = false;
		if (!flying_) return;
		// shortcut: the cursor stays visible and stops at the screen's edge, so a long turn takes several drags
		constexpr float kUnitsPerPixel = 65536.f / 360.f * 0.15f;
		camera::View v = camera::Get();
		v.yaw += static_cast<int>(io.MouseDelta.x * kUnitsPerPixel);
		v.pitch -= static_cast<int>(io.MouseDelta.y * kUnitsPerPixel);
		if (io.MouseWheel != 0.f) flySpeed_ = std::clamp(flySpeed_ * std::pow(1.25f, io.MouseWheel), 50.f, 20000.f);
		float forward[3], right[3];
		camera::Axes(v, forward, right);
		const auto axis = [](ImGuiKey plus, ImGuiKey minus) {
			return (ImGui::IsKeyDown(plus) ? 1.f : 0.f) - (ImGui::IsKeyDown(minus) ? 1.f : 0.f);
		};
		const float f = axis(ImGuiKey_W, ImGuiKey_S), r = axis(ImGuiKey_D, ImGuiKey_A), u = axis(ImGuiKey_E, ImGuiKey_Q);
		const float step = flySpeed_ * (io.KeyShift ? 4.f : 1.f) * io.DeltaTime;
		for (int k = 0; k < 3; ++k) v.location[k] += (forward[k] * f + right[k] * r + (k == 2 ? u : 0.f)) * step;
		camera::Set(v);
	}

	void Ui::FrameSelection(const Snapshot& s)
	{
		if (s.selection.empty()) return;
		if (!camera::Active()) {
			std::string error;
			if (!camera::Start(&error)) {
				Post("Editor camera: " + error);
				return;
			}
		}
		float center[3]{};
		for (const int i : s.selection)
			for (int k = 0; k < 3; ++k) center[k] += s.actors[i].location[k] / static_cast<float>(s.selection.size());
		camera::Set(camera::Frame(camera::Get(), center, 500.f));
	}

	void Ui::Viewport(const Snapshot& s)
	{
		Fly();
		const ImGuiIO& io = ImGui::GetIO();
		const float w = io.DisplaySize.x, h = io.DisplaySize.y;
		const rmath::Camera cam = game::GetCamera();
		if (!cam.valid) return;
		const math::View v = math::ViewOf(cam, w, h);
		ImDrawList* dl = ImGui::GetBackgroundDrawList();
		const int primary = s.selection.empty() ? -1 : s.selection.back();

		// A ground grid under the primary (else under the view), at its height
		if (settings_.ground && settings_.grid > 0.f) {
			const float step = std::max(settings_.grid, 16.f);
			math::Vec3 c = primary >= 0 ? math::Vec3{s.actors[primary].location[0], s.actors[primary].location[1], s.actors[primary].location[2]}
										: v.at + v.forward * 600.f;
			c.x = math::Snap(c.x, step), c.y = math::Snap(c.y, step);
			constexpr int kHalf = 10;
			for (int n = -kHalf; n <= kHalf; ++n)
				for (int axis = 0; axis < 2; ++axis) {
					const float off = static_cast<float>(n) * step, span = static_cast<float>(kHalf) * step;
					const math::Vec3 a = axis == 0 ? math::Vec3{c.x + off, c.y - span, c.z} : math::Vec3{c.x - span, c.y + off, c.z};
					const math::Vec3 b = axis == 0 ? math::Vec3{c.x + off, c.y + span, c.z} : math::Vec3{c.x + span, c.y + off, c.z};
					ImVec2 pa, pb;
					if (math::ToScreen(v, a, pa.x, pa.y) && math::ToScreen(v, b, pb.x, pb.y)) dl->AddLine(pa, pb, kGrid);
				}
		}

		// Markers, names and orientation arrows
		for (int i = 0; i < static_cast<int>(s.actors.size()); ++i) {
			const EditActor& a = s.actors[i];
			const math::Vec3 p{a.location[0], a.location[1], a.location[2]};
			ImVec2 sp;
			float depth = 0.f;
			if (!math::ToScreen(v, p, sp.x, sp.y, &depth)) continue;
			const bool selected = std::find(s.selection.begin(), s.selection.end(), i) != s.selection.end();
			const bool locked = i < static_cast<int>(s.locked.size()) && s.locked[i];
			const ImU32 c = selected ? kMarkerSelected : locked ? kMarkerLocked : kMarker;
			if (settings_.markers) dl->AddCircle(sp, selected ? 7.f : 5.f, c, 0, 2.f);
			if (settings_.arrows) {
				const math::Vec3 fwd = math::AxesOf(a.rotation).v[0];
				ImVec2 tip;
				if (math::ToScreen(v, p + fwd * 80.f, tip.x, tip.y)) dl->AddLine(sp, tip, c, 1.5f);
			}
			if (settings_.labels && depth < settings_.labelRange) dl->AddText({sp.x + 9.f, sp.y - 7.f}, c, a.name.c_str());
		}

		// The gizmo first: a click on a handle is the gizmo's, not a pick
		const bool gizmoHasMouse = gizmo_.Update(s, settings_, cam, w, h);
		if (!gizmoHasMouse && !io.WantCaptureMouse && ImGui::IsMouseClicked(0)) {
			const int hit = PickAt(s, v, io.MousePos);
			if (io.KeyCtrl) {
				if (hit >= 0) Run([hit] { SelectToggle(hit); });
			} else
				Run([hit] { Select(hit); });
		}
	}

	void Ui::Shortcuts(const Snapshot& s)
	{
		const ImGuiIO& io = ImGui::GetIO();
		if (io.WantTextInput || gizmo_.Dragging() || flying_) return; // Flying: WASD/QE belong to the camera
		const bool any = !s.selection.empty();
		auto chord = [](ImGuiKeyChord c) { return ImGui::IsKeyChordPressed(c); };
		if (chord(ImGuiMod_Ctrl | ImGuiKey_Z)) Run([] { Undo(); });
		else if (chord(ImGuiMod_Ctrl | ImGuiKey_Y) || chord(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z)) Run([] { Redo(); });
		else if (chord(ImGuiMod_Ctrl | ImGuiKey_S) && s.dirty)
			Run([this] {
				std::string error;
				Post(Save(&error) ? "Saved" : "Save failed: " + error);
			});
		else if (chord(ImGuiMod_Ctrl | ImGuiKey_C) && any) Run([] { Copy(); });
		else if (chord(ImGuiMod_Ctrl | ImGuiKey_V) && s.clipboard > 0) Run([] { Paste(); });
		else if (chord(ImGuiMod_Ctrl | ImGuiKey_D) && any) Run([] { Duplicate(); });
		else if (chord(ImGuiMod_Ctrl | ImGuiKey_A)) Run([] { SelectAll(); });
		else if (chord(ImGuiKey_Delete) && any) Run([] { DeleteSelected(); });
		else if (chord(ImGuiKey_Escape) && any) Run([] { Select(-1); });
		else if (!io.KeyCtrl) {
			if (chord(ImGuiKey_Q)) settings_.tool = Tool::Select;
			else if (chord(ImGuiKey_W)) settings_.tool = Tool::Translate;
			else if (chord(ImGuiKey_E)) settings_.tool = Tool::Rotate;
			else if (chord(ImGuiKey_R)) settings_.tool = Tool::Scale;
			else if (chord(ImGuiKey_F) && any) FrameSelection(s);
		}
	}
}
