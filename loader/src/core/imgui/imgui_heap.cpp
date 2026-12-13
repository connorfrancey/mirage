#include "core/imgui/imgui_heap.h"

#include <windows.h>

#include <imgui.h>

#include <cstdlib>

namespace mirage::imgui_heap
{
    namespace
    {
        HANDLE g_heap = nullptr;

        // ImGui's allocator signatures
        void* HeapAllocFn(std::size_t size, void*) { return HeapAlloc(g_heap, 0, size); }
        void HeapFreeFn(void* memory, void*)
        {
            if (memory) HeapFree(g_heap, 0, memory);
        }
        void* DefaultAllocFn(std::size_t size, void*) { return std::malloc(size); }
        void DefaultFreeFn(void* memory, void*) { std::free(memory); }
    } // namespace

    bool Install()
    {
        if (g_heap) return true;
        g_heap = HeapCreate(0, 0, 0); // Growable, serialised (ImGui's allocations come from the render thread anyway)
        if (!g_heap) return false;
        ImGui::SetAllocatorFunctions(HeapAllocFn, HeapFreeFn, nullptr);
        return true;
    }

    void Compact()
    {
        if (g_heap) HeapCompact(g_heap, 0);
    }

    void Shutdown()
    {
        if (!g_heap) return;
        ImGui::SetAllocatorFunctions(DefaultAllocFn, DefaultFreeFn, nullptr);
        HeapDestroy(g_heap);
        g_heap = nullptr;
    }
} // namespace mirage::imgui_heap
