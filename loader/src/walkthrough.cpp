#include "walkthrough.h"
#include "core/module.h"
#include "selftest.h"
#include "theme.h"

#include <imgui_internal.h>

#include <algorithm>
#include <array>
#include <string>
#include <vector>

namespace
{
    using walkthrough::Part;

    struct Note
    {
        Part part;
        const char *module; // Part::Module: the module whose row is shown; left out when this build has no such module
        const char *text;
    };

    constexpr Note kNotes[] = {
        {Part::Window, nullptr, "This is the Mirage menu. Insert shows and hides it. Everything Mirage adds to the game "
                                "is a module listed here."},
        {Part::Search, nullptr, "Search finds any module or setting by name. Ctrl+F jumps here."},
        {Part::Categories, nullptr, "Modules are grouped into categories. Pick one to list its modules."},
        {Part::FirstModule, nullptr, "Each row is a module. Click its name to open its settings and bind it to a key; "
                                     "the switch on the right turns it on."},
        {Part::Module, "Mod Manager", "Mod Manager opens a window with every mod, loaded or not: switch them on and "
                                      "off, and see their details, dependencies, crashes and log."},
        {Part::Module, "Level Editor", "Level Editor places, moves and saves actors in the current level, as a mod's "
                                       "layer."},
        {Part::Module, "Kismet Editor", "Kismet Editor shows the level's Kismet as a node graph: edit it live, save the "
                                        "edits as a mod's layer and debug it with breakpoints."},
        {Part::Module, "Object Inspector", "Object Inspector finds any live object or class of the engine and shows "
                                           "every property's value."},
        {Part::Module, "Console", "Console runs Lua expressions live and makes property edits you can undo."},
        {Part::Module, "TAS Studio", "TAS Studio records and replays inputs frame by frame, and plays mtas demos."},
        {Part::Window, nullptr, "That's the tour. Turn a module on to open its window. Run Walkthrough in Misc to see "
                                "this again."},
    };

    bool g_done = false;
    bool g_forTest = false; // Started by the self-test: shown while it runs
    bool g_onItsPart = false;
    int g_step = 0; // Index into Available() while showing
    std::array<ImVec4, static_cast<size_t>(Part::Count)> g_anchors{}; // x, y, z = max x, w = max y; this frame's
    std::array<bool, static_cast<size_t>(Part::Count)> g_seen{};

    // The notes this build has: a note about a module that isn't here (a feature left out, a mod not loaded) is not
    std::vector<const Note *> Available()
    {
        std::vector<const Note *> out;
        for (const Note &n: kNotes)
            if (!n.module || modules::Find(n.module)) out.push_back(&n);
        return out;
    }

    bool Showing() { return !g_done && (g_forTest || !selftest::Running()); }

    // Beside the part: right of it, else left of it, else inside its top left; kept on screen
    ImVec2 Place(ImVec2 min, ImVec2 max, ImVec2 size)
    {
        const ImGuiViewport *vp = ImGui::GetMainViewport();
        const float right = vp->WorkPos.x + vp->WorkSize.x, bottom = vp->WorkPos.y + vp->WorkSize.y;
        ImVec2 at{max.x + 10.f, min.y};
        if (at.x + size.x > right) at.x = min.x - size.x - 10.f;
        if (at.x < vp->WorkPos.x) at = {min.x + 10.f, min.y + 10.f};
        at.x = std::clamp(at.x, vp->WorkPos.x, std::max(vp->WorkPos.x, right - size.x));
        at.y = std::clamp(at.y, vp->WorkPos.y, std::max(vp->WorkPos.y, bottom - size.y));
        return at;
    }
}

void walkthrough::Anchor(Part part, ImVec2 min, ImVec2 max)
{
    g_anchors[static_cast<size_t>(part)] = {min.x, min.y, max.x, max.y};
    g_seen[static_cast<size_t>(part)] = true;
}

const char *walkthrough::ShownModule()
{
    if (!Showing()) return nullptr;
    const auto notes = Available();
    return g_step < static_cast<int>(notes.size()) ? notes[g_step]->module : nullptr;
}

void walkthrough::Draw()
{
    const auto seen = g_seen;
    g_seen = {}; // Parts report again next frame: one not drawn then (a category with no modules) is not pointed at
    g_onItsPart = false;
    if (!Showing()) return;
    const auto notes = Available();
    if (g_step >= static_cast<int>(notes.size()))
    {
        g_done = true;
        return;
    }
    const Note &note = *notes[g_step];
    // The part, or the menu window when the part was not drawn this frame (scrolled away, the menu just opened)
    size_t part = static_cast<size_t>(note.part);
    g_onItsPart = seen[part];
    if (!seen[part]) part = static_cast<size_t>(Part::Window);
    if (!seen[part]) return; // The menu is closed: the note waits for it
    const ImVec4 a = g_anchors[part];
    const ImVec2 min{a.x, a.y}, max{a.z, a.w};

    const ImU32 accent = ImGui::ColorConvertFloat4ToU32(theme::Menu().accent);
    ImGui::GetForegroundDrawList()->AddRect({min.x - 2.f, min.y - 2.f}, {max.x + 2.f, max.y + 2.f}, accent, 3.f, 0,
                                            2.f);

    static ImVec2 lastSize{360.f, 80.f}; // The note's size last frame, to place it before it is drawn
    ImGui::SetNextWindowPos(Place(min, max, lastSize));
    ImGui::SetNextWindowSizeConstraints({200.f, 0.f}, {380.f, FLT_MAX});
    constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                       ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                                       ImGuiWindowFlags_NoFocusOnAppearing;
    if (ImGui::Begin("##walkthrough", nullptr, flags))
    {
        // Over the menu without taking its focus: the search box keeps the keyboard while a note points at it
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 340.f);
        ImGui::TextUnformatted(note.text);
        ImGui::PopTextWrapPos();
        const std::string label = "Continue (" + std::to_string(g_step + 1) + "/" + std::to_string(notes.size()) + ")";
        if (ImGui::Button(label.c_str())) Continue();
        if (g_step + 1 < static_cast<int>(notes.size()))
        {
            ImGui::SameLine();
            if (ImGui::SmallButton("Skip tour")) Skip();
        }
        const ImVec2 p = ImGui::GetWindowPos();
        lastSize = ImGui::GetWindowSize();
        ImGui::GetForegroundDrawList()->AddRect(p, {p.x + lastSize.x, p.y + lastSize.y}, accent, 0.f, 0, 2.f);
    }
    ImGui::End();
}

void walkthrough::Start(bool duringSelfTest)
{
    g_forTest = duringSelfTest;
    g_step = 0;
    g_done = false;
}

void walkthrough::Skip() { g_done = true; }

void walkthrough::Continue()
{
    if (g_done) return;
    if (++g_step >= static_cast<int>(Available().size())) g_done = true;
}

int walkthrough::Step() { return g_done ? -1 : g_step; }
int walkthrough::Steps() { return static_cast<int>(Available().size()); }
bool walkthrough::OnItsPart() { return g_onItsPart; }
bool walkthrough::Done() { return g_done; }
void walkthrough::SetDone(bool done) { g_done = done; }

namespace
{
    class Walkthrough : public ActionModule
    {
    public:
        Walkthrough() : ActionModule("Walkthrough", "Misc", "A tour of the menu and Mirage's tool windows", 90) {}
        // Not while a self-test runs: its pass over every module runs this one too
        void OnTrigger() override
        {
            if (!selftest::Running()) walkthrough::Start();
        }
    };

    MEM_MODULE(Walkthrough)
}
