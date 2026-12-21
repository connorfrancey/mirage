#pragma once
// The first-run tour of the menu: one note at a time beside the part of the menu it describes, that part outlined, and
// "Continue (n/N)" to go on (after the Minecraft Axiom editor's walkthrough). Shown once, until finished or skipped; the
// "Walkthrough" action in Misc shows it again. Render thread, except Done/SetDone (config load, before the menu draws).
#include <imgui.h>

namespace walkthrough
{
    // The parts of the menu a note can point at. gui.cpp reports where each was drawn this frame.
    enum class Part { Window, Search, Categories, FirstModule, Module, Count };

    // Drawn this frame at [min, max] (screen space)
    void Anchor(Part part, ImVec2 min, ImVec2 max);
    // The module the current note is about (its category is shown and its row scrolled to), or nullptr
    const char *ShownModule();
    // Draws the current note, after the menu's windows. Does nothing while finished, or during a self-test unless
    // started for it.
    void Draw();

    void Start(bool duringSelfTest = false); // From the first note; `duringSelfTest`: shown while one runs
    void Skip(); // Finished, without the rest of the notes
    void Continue(); // The next note, or finished after the last
    int Step(); // The current note, 0-based among those this build has; -1 when not showing
    int Steps(); // How many notes this build has (a note about a module it does not have is left out)
    // Last frame the current note was drawn beside its own part (not the menu window standing in for it)
    bool OnItsPart();

    bool Done();
    void SetDone(bool done);
}
