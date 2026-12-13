#pragma once

// ImGui's allocations come from a private Windows heap, so the menu's churn does not fragment the game's process heap.
// Install() runs before ImGui::CreateContext(); Shutdown() runs after ImGui::DestroyContext(), and ImGui must not
// allocate in between.

namespace mirage::imgui_heap
{
    // Creates the heap and points ImGui's allocator at it. False when the heap cannot be created: ImGui keeps its
    // default allocator.
    bool Install();

    // Returns the heap's free pages to the system. Called when the menu closes.
    void Compact();

    // Restores ImGui's default allocator and destroys the heap. Every ImGui allocation must already be freed.
    void Shutdown();
}
