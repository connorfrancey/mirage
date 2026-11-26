// The level editor's camera (camera.h): a view the player camera's cache is overwritten with after each update.

#include "features/misc/level_editor/camera.h"

#include "game/game.h"
#include "render/math.h"
#include "runtime/engine/fhooks.h"
#include <sdk/SDK.hpp>

#include <algorithm>
#include <cmath>
#include <mutex>

namespace level_editor::camera
{
	namespace
	{
		std::mutex g_lock;
		View g_view;
		int g_hook = 0; // > 0 while on

		// Game thread, after Camera.UpdateCamera: only the local player's camera is taken over
		void OnUpdateCamera(void*, mirage::hooks::Call& call)
		{
			auto* pc = game::Controller();
			if (!pc || !pc->PlayerCamera || call.object != pc->PlayerCamera) return;
			View v;
			{
				std::lock_guard lock(g_lock);
				if (!g_hook) return;
				v = g_view;
			}
			auto& pov = pc->PlayerCamera->CameraCache.POV;
			pov.Location.X = v.location[0];
			pov.Location.Y = v.location[1];
			pov.Location.Z = v.location[2];
			pov.Rotation.Pitch = v.pitch;
			pov.Rotation.Yaw = v.yaw;
			pov.Rotation.Roll = 0;
		}
	}

	bool Start(std::string* error)
	{
		const rmath::Camera cam = game::GetCamera();
		if (!cam.valid) {
			if (error) *error = "no game camera yet";
			return false;
		}
		std::lock_guard lock(g_lock);
		if (g_hook) return true;
		g_view = {{cam.pos.x, cam.pos.y, cam.pos.z}, cam.pitch, cam.yaw};
		g_hook = mirage::hooks::Add("Engine.Camera.UpdateCamera", mirage::hooks::When::After, 0, OnUpdateCamera, nullptr, error);
		return g_hook > 0;
	}

	void Stop()
	{
		int hook;
		{
			std::lock_guard lock(g_lock);
			hook = g_hook;
			g_hook = 0;
		}
		if (hook > 0) mirage::hooks::Remove(hook);
	}

	bool Active()
	{
		std::lock_guard lock(g_lock);
		return g_hook > 0;
	}

	View Get()
	{
		std::lock_guard lock(g_lock);
		return g_view;
	}

	void Set(const View& view)
	{
		std::lock_guard lock(g_lock);
		g_view = view;
		g_view.pitch = std::clamp(g_view.pitch, -16000, 16000); // Just short of straight up or down
		g_view.yaw &= 0xFFFF;
	}

	void Axes(const View& view, float forward[3], float right[3])
	{
		const float k = 2.f * rmath::kPi / 65536.f, p = static_cast<float>(view.pitch) * k, y = static_cast<float>(view.yaw) * k;
		forward[0] = std::cos(p) * std::cos(y);
		forward[1] = std::cos(p) * std::sin(y);
		forward[2] = std::sin(p);
		right[0] = -std::sin(y);
		right[1] = std::cos(y);
		right[2] = 0.f;
	}

	View Frame(View view, const float target[3], float distance)
	{
		float forward[3], right[3];
		Axes(view, forward, right);
		for (int k = 0; k < 3; ++k) view.location[k] = target[k] - forward[k] * distance;
		return view;
	}
}
