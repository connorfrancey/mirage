// The level editor's transform gizmo (move, rotate, scale), drawn over the game with ImGui's background draw list.
#pragma once

#include "features/misc/level_editor/level_editor.h"
#include "features/misc/level_editor/util.h"

#include <imgui.h>

#include <vector>

namespace level_editor
{
	enum class Tool { Select, Translate, Rotate, Scale };
	enum class Space { World, Local };

	// The editor's view and snapping options (not saved with the level)
	struct Settings
	{
		Tool tool = Tool::Translate;
		Space space = Space::World;
		bool snap = false;
		float grid = 64.f, angle = 15.f, scaleStep = 0.25f;
		float gizmoSize = 110.f; // Pixels
		bool labels = true, markers = true, arrows = true, ground = true;
		float labelRange = 6000.f;

		float Grid() const { return snap ? grid : 0.f; }
		float Angle() const { return snap ? angle : 0.f; }
		float ScaleStep() const { return snap ? scaleStep : 0.f; }
	};

	enum class Handle { None, X, Y, Z, PlaneYZ, PlaneXZ, PlaneXY, Center };

	class Gizmo
	{
	public:
		// Draws the gizmo for the snapshot's selection and runs a drag. Returns true while the mouse belongs to the gizmo
		// (over a handle or dragging one), so the viewport doesn't also treat the click as a pick.
		bool Update(const Snapshot& s, const Settings& st, const rmath::Camera& cam, float w, float h);
		bool Dragging() const { return drag_; }

	private:
		struct Start
		{
			int index;
			float location[3];
			int rotation[3];
			float scale;
		};
		void Reset()
		{
			drag_ = false;
			hover_ = handle_ = Handle::None;
		}

		Handle hover_ = Handle::None, handle_ = Handle::None;
		Tool tool_ = Tool::Translate;
		bool drag_ = false, pushed_ = false, worldAxes_ = true;
		std::vector<Start> start_;			 // The moved entries as they were when the drag began
		math::Vec3 pivot0_{0.f, 0.f, 0.f};	 // The pivot when the drag began (the selection's centre)
		math::Vec3 shift_{0.f, 0.f, 0.f};	 // How far the drag has moved it
		math::Vec3 hit0_{0.f, 0.f, 0.f};	 // Where the mouse's ray met the drag plane at the start
		math::Axes ax_;
		float t0_ = 0.f, len0_ = 1.f;		 // The axis position under the mouse at the start; the handle's length then
		float angLast_ = 0.f, angTotal_ = 0.f;
		ImVec2 mouse0_{0.f, 0.f};
		char readout_[64]{};
	};
}