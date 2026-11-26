#pragma once
// The Kismet editor and debugger (Mirage step 27, the plan's step 19): the loaded levels' sequences drawn as a
// VisualNodeSystem graph (ops and variables as nodes where the level's designers put them, ObjPosX/Y; output links and
// variable links as wires), panned and zoomed. A sequence node opens the sequence inside it (double click), "Up" goes
// back out.
//
// Editing applies to the running level at once: a wire dragged from an output (a variable slot) to an input (a
// variable) links them, a selected wire deleted unlinks, an op or variable of any class is added where the graph's
// context menu opened, a selected node deleted is removed with its links, a node moved keeps its place, and the
// property panel sets the selected object's editable properties. The edits are kept as a list across sequences; "Undo"
// takes back the last, "Discard" all of them, and "Save" turns them into the chosen mod's Kismet layer
// (kismet/<map>.toml, appended: runtime/kismet/kismet_layers.h) after undoing them live, so the layer is what applies them
// from then on, on every load.
//
// Debugging: each node shows how many times it activated and lights up while it runs; an event can be fired, and a
// breakpoint on a node pauses the game the tick it activates ("Continue" resumes).
//
// The window and the self-test call the same functions below. They run on the game thread (the window queues them
// there); the graph the window draws is a copy refreshed from the game thread while it is open.
#include <string>
#include <vector>

#include "runtime/kismet/kismet.h"

namespace kismet_editor
{
    // The sequence `path` opened (one of kismet::Sequences(); "" closes). False if there is none. Edits made in other
    // sequences are kept.
    bool Open(const std::string& path);
    // The open sequence as it is now (empty path: none open)
    mirage::kismet::Sequence Graph();

    // ---- Edits, applied live. Objects of the open sequence are named by path; outputs, inputs and slots are indices.
    bool Link(const std::string& from, int output, const std::string& to, int input, std::string* error = nullptr);
    bool Unlink(const std::string& from, int output, const std::string& to, int input, std::string* error = nullptr);
    // An op's variable slot to a variable (a SeqVar object of the same sequence)
    bool LinkVariable(const std::string& op, int slot, const std::string& variable, std::string* error = nullptr);
    bool UnlinkVariable(const std::string& op, int slot, const std::string& variable, std::string* error = nullptr);
    // A new op or variable of `cls` ("Engine.SeqAct_Log", or a short name found in Engine, GameFramework or TdGame)
    // at (x, y) in the sequence's coordinates; its path, or "" (`error`)
    std::string Add(const std::string& cls, int x, int y, std::string* error = nullptr);
    // The op or variable taken out with every link to it (one this editor added goes with the edits made to it)
    bool Remove(const std::string& path, std::string* error = nullptr);
    // A node's place in the graph (ObjPosX/Y)
    bool Move(const std::string& path, int x, int y, std::string* error = nullptr);
    // A property set from TOML text ("2.5", "true", "'Name'", "None"; a bare word is taken as a name)
    bool Set(const std::string& path, const std::string& property, const std::string& value, std::string* error = nullptr);

    // The editable properties of an object of the open sequence (its class's Edit properties), with their values as
    // TOML text; `editable` false for kinds Set can't write (strings, structs, arrays)
    struct Property
    {
        std::string name, kind, value;
        bool editable = false;
    };
    std::vector<Property> Properties(const std::string& path);

    // Every class an op or variable can be made of ("Engine.SeqAct_Log"), sorted: the classes loaded now
    std::vector<std::string> Placeable();

    // The edits so far, as text ("link SeqEvent_Touch_3[0] -> SeqAct_Log_2[0]")
    std::vector<std::string> Edits();
    // The last edit undone; false if there was none
    bool UndoLast();
    // Every edit undone in the running level
    void Discard();
    // The edits written to `modId`'s kismet/<map>.toml (added to what is there) and undone live, so the mod's layer
    // applies them (within a second). False and `error` if there is nothing to save or no such mod.
    bool Save(const std::string& modId, std::string* error = nullptr);

    // ---- Debugging
    // An event of the open sequence fired as the engine fires it (output "" : its first), the player as instigator
    bool Fire(const std::string& event, const std::string& output, std::string* error = nullptr);
    // A breakpoint on an op of the open sequence set or cleared
    void Break(const std::string& path, bool on);
    std::vector<std::string> Breakpoints();
    // The op whose breakpoint paused the game ("" while running)
    std::string BrokeAt();
    // The game resumed after a breakpoint; false if none had paused it
    bool Continue();
    // Every engine tick (the module's): breakpoints checked
    void Tick();

    // For the self-test: frames the window was drawn
    unsigned long long Frames();
}
