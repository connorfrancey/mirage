// The in-game Level Editor's model: the working copy of a mod's layer actors, the selection, undo history and clipboard.
//
// Every function here is safe to call from any thread. The window (ui.cpp) never edits the model directly: it draws a
// Snapshot, and queues edits to the game thread (util.h: Run), where the layers' actors live.
#pragma once

#include "render/math.h"
#include "runtime/world/layers.h"      // mirage::layers::EditActor, Find, Place, Read, Write, CurrentMap
#include <sdk/SDK.hpp>

#include <cstddef>
#include <string>
#include <vector>

namespace level_editor
{
    using mirage::layers::EditActor;

    // One entry's transform, as written by the gizmo and the inspector (index into Actors())
    struct Edit
    {
        int index = -1;
        float location[3]{};
        int rotation[3]{};
        float scale = 1.f;
    };

    inline Edit MakeEdit(int index, const EditActor& a)
    {
        Edit e;
        e.index = index;
        for (int k = 0; k < 3; ++k) e.location[k] = a.location[k], e.rotation[k] = a.rotation[k];
        e.scale = a.scale;
        return e;
    }


    // Everything the window needs for one frame, read under one lock
    struct Snapshot
    {
        std::string mod;
        std::vector<EditActor> actors;
        std::vector<int> selection; // indices into actors; the last one is the primary
        std::vector<char> locked;	// per actor: editor-only lock (can't be picked or moved)
        bool dirty = false, canUndo = false, canRedo = false;
        std::size_t undoDepth = 0, clipboard = 0;
    };
    Snapshot Snap();                                           

    // --- Loading and saving
    bool Open(const std::string& modId, std::string* error = nullptr);
    bool Save(std::string* error = nullptr);
    std::string Mod();
    std::vector<EditActor> Actors();
    bool Dirty();
    Classes::AActor* Live(int i); // The spawned actor of an entry (nullptr: not spawned)

    // --- Editing (each of these that changes the level is one undo step, except SetMany/Drag)
    int Add(const std::string& cls); // At the camera's view; selects it
    void Set(int i, const EditActor& a);
    void Remove(int i);
    void Duplicate();
    void DeleteSelected();
    void Copy();
    void Paste();
    void SetMany(const std::vector<Edit>& edits); // Transforms only, no undo step: call BeginEdit first
    void Drag(int axis, float value, float grid = 0.f); // The primary's location on one axis

    // --- History
    void BeginEdit();  // Pushes an undo step (call once before a run of SetMany)
    void CancelEdit(); // Drops the last undo step and restores it (an aborted drag)
    void Undo();
    void Redo();

    // --- Selection
    int Selected(); // The primary's index (-1: none)
    void Select(int i); // Only this one (-1: clear)
    void SelectToggle(int i);
    void SelectAdd(int i);
    void SelectSet(const std::vector<int>& indices, bool additive);
    void SelectAll();
    void SetLocked(int i, bool locked);

    // --- The scene graph (scene.h): entries grouped under others
    // Entries `children` put under entry `parent` (-1: the top level), one undo step. Entries that would end up under
    // themselves are skipped. How many moved.
    int SetParent(const std::vector<int>& children, int parent);

    // --- The camera
    bool Project(const rmath::Camera& camera, const float world[3], float w, float h, float& x, float& y);
    int Pick(float x, float y, float w, float h); // Selects the actor nearest the cursor on screen (-1: none)
}