#pragma once
// Short-lived notifications stacked in a screen corner.
//
//   ui::toast::Info("Settings saved");
//   ui::toast::Error("Failed to load assets.toml", {.title = "Config", .owner = "my_mod"});
//   ui::toast::Warn("Memory is getting low", {.key = "mem"});            // same key: updates the toast, counts repeats
//   ui::toast::Push(ui::toast::Level::Info, "Update available", {
//       .title = "Mirage", .duration = 0,                                 // 0 = stays until clicked
//       .actionLabel = "Open", .action = [] { ... } });
//
//   // once per frame, last thing inside the ImGui frame, on the render thread:
//   ui::toast::Render();
//
// Push/Dismiss/Clear* are safe from any thread (they queue; Render applies them in order). Render and the `action`
// callbacks run on the render thread: hop to the game thread (World::Defer) before touching game state from an action.
// Configure (GetConfig) once at startup, before the first Render.
//
// Click a toast to dismiss it (when `interactive`); hovering pauses its timer. With `interactive = false` toasts ignore the
// mouse (cursor locked to the game), so sticky toasts then only go through Dismiss()/Clear*().