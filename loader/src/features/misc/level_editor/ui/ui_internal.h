// The level editor's window (ui.cpp: the frame, menu, toolbar and status; panels.cpp: hierarchy, inspector, settings
// and help; viewport.cpp: drawing in the world, picking, the gizmo and keyboard shortcuts). Render thread, except Tick.
#pragma once

#include "features/misc/level_editor/gizmo.h"
#include "features/misc/level_editor/level_editor.h"
#include "features/misc/level_editor/util.h"

#include <imgui.h>

#include <mutex>
#include <string>
#include <vector>

namespace level_editor
{
	namespace ui_detail
	{
		// A button drawn pressed while `on`; true when clicked
		bool ToggleButton(const char* label, bool on);
	}

	class Ui
	{
	public:
		void Tick();					// Game thread: which entries are spawned, and the map, for the window
		bool Render();					// False once the window's close button was pressed
		void Post(std::string message); // Any thread: a line for the status bar

	private:
		// An inspector widget's first change takes one undo step for the whole edit (until the widget is released)
		void BeginOnce();
		void Menu(const Snapshot& s);
		void Toolbar(const Snapshot& s);
		void Status(const Snapshot& s);
		void Hierarchy(const Snapshot& s);
		void Inspector(const Snapshot& s);
		void SettingsTab();
		void HelpTab();
		void Viewport(const Snapshot& s);
		void Fly();					// The editor camera: right mouse held over the world looks, WASD/QE move
		void FrameSelection(const Snapshot& s);
		void Shortcuts(const Snapshot& s);

		// Written by Tick and Post (game thread or any), under view_
		std::mutex view_;
		std::vector<char> live_;
		std::string map_, message_;
		unsigned messageSerial_ = 0;

		// The render thread's own
		std::vector<char> liveNow_;
		std::string mapNow_, messageNow_;
		unsigned seenSerial_ = 0;
		double messageTime_ = -100.0;
		std::string lastPrimary_;
		bool scrollToPrimary_ = false, editing_ = false;
		bool flying_ = false;			// Right mouse held: the camera has the mouse and WASD
		float flySpeed_ = 1200.f;		// Units a second (the wheel while flying changes it)
		float leftWidth_ = 260.f;
		char class_[256] = "Engine.DynamicSMActor_Spawnable";
		char filter_[64] = "";
		std::vector<std::string> recent_;
		Settings settings_;
		Gizmo gizmo_;
	};
}
