#pragma once
// The in-game script editor (Mirage step 27): a loaded mod's Lua files opened in a code editor (ImGuiColorTextEdit,
// goossens' fork: Lua highlighting, line numbers, find and replace), saved back to the mod's folder, where the hot
// reload picks them up (Lua mods reload by default), with the mod's load error marked on its line. "Run selection"
// sends the selected lines (or the current line) to the console's REPL in the mod's state (runtime/mods/mods.h Eval).
//
// The window and the self-test call the same functions below, on the render thread only: the editor lays text out with
// ImGui's fonts (the self-test queues its calls there).
#include <string>
#include <vector>

namespace script_editor
{
    // The .lua files of loaded mod `modId`, relative to its folder ("main.lua", "lib/util.lua")
    std::vector<std::string> Files(const std::string& modId);
    // `file` of `modId` opened. False if it can't be read.
    bool Open(const std::string& modId, const std::string& file);
    std::string Text();
    void SetText(const std::string& text);
    // Selects and scrolls to `line` (1-based) in the open file
    void Goto(int line);
    // True if the buffer has unsaved edits
    bool Dirty();
    // Written back to the file (temp file + rename). False if it can't be written.
    bool Save();
    // The line (1-based) the open mod's load error names in the open file, 0 if none
    int ErrorLine();

    unsigned long long Frames();
}