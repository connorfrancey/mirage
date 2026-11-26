// The level editor's camera: while it is on, the game is seen from here instead of from Faith (the Scene View is the
// game's own view, taken over).
//
// How: Camera.UpdateCamera (an event the engine calls each frame) fills the player camera's CameraCache.POV, which is
// what PlayerController.GetPlayerViewPoint and GetFOVAngle hand the renderer. A hook after it (runtime/engine/fhooks.h)
// overwrites the location and rotation with this view; the FOV stays the game's. Faith stays where she was: the menu
// already keeps keyboard and mouse from the game while it is open.
#pragma once

#include <string>

namespace level_editor::camera
{
	struct View
	{
		float location[3]{};
		int pitch = 0, yaw = 0; // Unreal rotation units (65536 a turn)
	};

	// Starts at the game's current view (false and `error` without a camera, or when hooks don't work). Any thread.
	bool Start(std::string* error = nullptr);
	void Stop(); // Back to Faith's view. Any thread.
	bool Active();

	View Get();
	void Set(const View& view);

	// The unit vectors of a view (Unreal axes: X forward, Y right, Z up)
	void Axes(const View& view, float forward[3], float right[3]);
	// `view` looking at `target` from `distance` away along its current direction
	View Frame(View view, const float target[3], float distance);
}
