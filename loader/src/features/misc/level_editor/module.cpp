// The Level Editor's menu module: the window (ui/) shown while it is on, fed from the game thread each tick.

#include "core/module.h"
#include "features/misc/level_editor/camera.h"
#include "features/misc/level_editor/ui/ui_internal.h"
#include "gui.h"
#include "runtime/mods/mod_world.h"
#include "theme.h"

namespace
{
	class LevelEditor final : public Module
	{
	public:
		LevelEditor() : Module("Level Editor", "Misc", "Places, moves and saves a mod's actors in the current level (its layer)", 2) {}

		// The gizmo and picking project with the game's camera: asking for it once starts it being followed
		void OnEnable() override
		{
			MirageCamera c{};
			c.size = sizeof c;
			mirage::mods::world::CameraGet(&c);
		}

		void OnDisable() override { level_editor::camera::Stop(); } // The view goes back to Faith

		void OnTick() override { ui_.Tick(); }

		void OnRender() override
		{
			if (!gui::visible) return;
			theme::Begin();
			const bool open = ui_.Render();
			theme::End();
			if (!open) SetEnabled(false);
		}

	private:
		level_editor::Ui ui_;
	};
	MEM_MODULE(LevelEditor)
}
