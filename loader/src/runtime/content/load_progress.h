#pragma once
// A progress bar on the level loading screen. The engine has no "percent loaded", so the bar is learned: while a level
// loads, the sizes of the package files the game opens are added up, and when it finishes the total is remembered under
// the level's map package. The next load of that map shows opened / remembered. The first load of a map has no
// total yet and shows a moving bar instead.

#include <algorithm>
#include <string>

namespace mirage::load_progress
{
    // Starts watching the game's file opens (after files::Install).
    void Init();

    // A level load began (finished false) or ended. Game thread.
    void OnLevelLoad(bool finished, const std::string& map);

    // The bar, while a level loads. Render thread, inside the ImGui frame.
    void Draw();

    // How far `opened` of `expected` bytes is, kept under 1 until the load really finishes (0 without a total)
    inline float Ratio(unsigned long long opened, unsigned long long expected)
    {
        if (expected == 0) return 0.f;
        return std::min(0.99f, static_cast<float>(static_cast<double>(opened) / static_cast<double>(expected)));
    }
}
