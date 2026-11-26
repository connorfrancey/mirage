// imed.h - level-editor widgets for Dear ImGui (header-only, no gizmos)
//
// Built for Mirage in-game level-editor panels, but it only uses the public
// Dear ImGui API (1.87+: ImGuiKey_*, BeginDisabled). If Mirage exposes ImGui
// through its own header, point this at it before including:
//
//     #define IMED_IMGUI_INCLUDE <mirage/imgui.hpp>
//     #include "imed.h"
//
// Everything lives in namespace ImEd. Call from the main/UI thread only.
//
// Contents
//   1. Helpers         InputTextStr, FuzzyScore, ToggleButton, Segmented, HelpMarker, SectionHeader
//   2. Vector widgets  Vec3, Scale3 (uniform lock), Rotator (UE3 int rotators), RotatorDeg
//   3. Property grid   BeginPropertyGrid + PropFloat/Int/Bool/String/Vec3/Rotator/Color/Combo
//   4. Pickers         SearchCombo (fuzzy, clipped; fine for thousands of classes)
//   5. Outliner        filterable, multi-select, visibility/lock icons, clipped rows
//   6. Undo/redo       CommandStack (+ history panel) and EditTracker (one undo entry per drag)
//   7. Snap settings   SnapSettings, SnapBar, SnapValue
//   8. Command palette fuzzy action launcher (Ctrl+Shift+P)
//   9. Feedback        Toast notifications, StatusBar
//  10. Viewport extras Marquee box-select, WorldLabel pills, TagList chips
#pragma once

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ImEd
{
    // ============================================================================
    // Helpers
    // ============================================================================

    // End of the visible part of a label ("Name##id" -> points at "##id).
    inline const char* LabelEnd(const char* label)
    {
        const char* p = std::strstr(label, "##");
        return p ? p : label + std::strlen(label);
    }

    namespace detail
    {
        inline int StrResizeCb(ImGuiInputTextCallbackData* d)
        {
            if (d->EventFlag == ImGuiInputTextFlags_CallbackResize)
                {
                auto* s = static_cast<std::string*>(d->UserData);
                s->resize(static_cast<size_t>(d->BufTextLen));
                d->Buf = s->data();
            }
            return 0;
        }
    }

}