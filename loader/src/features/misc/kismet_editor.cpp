// The Kismet editor and debugger (Mirage step 27; see kismet_editor.h). The model (the open sequence, the edits, the
// breakpoints) lives on the game thread; the window draws a copy of the graph with VisualNodeSystem and queues every
// edit to the game thread.

#include "features/misc/kismet_editor.h"

#include "core/module.h"
#include "game/game.h"
#include "gui.h"
#include "runtime/classes.h"
#include "runtime/world/layer_values.h"
#include "runtime/mods/mod_game.h"
#include "runtime/mods/mods.h"
#include "runtime/engine/reflect.h"
#include "sdk/SDK.hpp"
#include "theme.h"

#include <VisualNodeSystem.h>
#include <fmt/format.h>
#include <imgui.h>
#include <spdlog/spdlog.h>
#include <toml.hpp>

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <tuple>

namespace ki = mirage::kismet;

namespace
{
    // ---- The model (game thread) -------------------------------------------------------------------------------------
    struct Edit
    {
        enum class Kind { Link, Unlink, VarLink, VarUnlink, Op, Remove, Set } kind = Kind::Link;
        Classes::USequence* seq = nullptr;          // The sequence it was made in
        int seqSlot = -1;                           // Its GObjects slot: the edit's objects are alive while it holds it
        Classes::USequenceOp* from = nullptr;       // Link, Unlink, VarLink, VarUnlink
        Classes::USequenceObject* to = nullptr;     // The linked op or variable; Op: the object made; Remove, Set: the target
        int output = 0, input = 0, at = -1;         // VarLink / VarUnlink: output is the slot. at: where an unlink was
        std::string cls;                            // Op: the class as the layer names it ("Engine.SeqAct_Log")
        int x = 0, y = 0;                           // Op
        std::shared_ptr<ki::Removed> removed;       // Remove
        std::string property, value;                // Set: the property and its value as TOML text
        std::vector<std::uint8_t> old;              // Set: the bytes it had
        std::uint8_t* address = nullptr;
    };

    Classes::USequence* g_seq = nullptr;
    int g_slot = -1;                                // Its GObjects slot: alive while the slot still holds it
    std::vector<Edit> g_edits;

    struct Breakpoint
    {
        Classes::USequenceOp* op = nullptr;
        int slot = -1;
        int last = 0;                               // Its activations when last looked at
        std::string path;
    };
    std::vector<Breakpoint> g_breaks;
    std::string g_brokeAt;

    std::mutex g_lock;                              // The copies the window draws
    ki::Sequence g_graph;
    std::vector<ki::Sequence> g_list;               // Every sequence, names only
    std::vector<std::string> g_classes;             // Placeable classes
    std::vector<std::string> g_editList;            // Edits(), as text
    std::string g_selected;                         // The window's selected object: its properties are read
    std::vector<kismet_editor::Property> g_props;   // ... here, with each refresh
    std::vector<std::string> g_breakList;           // Breakpoints' paths
    std::string g_brokeCopy;
    std::atomic<unsigned long long> g_frames{0};
    std::atomic<std::size_t> g_count{0};            // Edits, for the window
    unsigned long long g_version = 0;               // Under g_lock: counts refreshes, so the window re-syncs its graph

    std::string Lower(std::string s)
    {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    }
    std::string Tail(const std::string& path) { return path.substr(path.rfind('.') + 1); }

    bool Fail(std::string* error, std::string why)
    {
        if (error) *error = std::move(why);
        return false;
    }

    bool SlotHolds(const Classes::UObject* o, int slot)
    {
        const auto& objects = Classes::UObject::GetGlobalObjects();
        return o && slot >= 0 && static_cast<std::size_t>(slot) < objects.Num() && objects.GetByIndex(slot) == o;
    }
    bool Alive() { return SlotHolds(g_seq, g_slot); }
    bool Alive(const Edit& e) { return SlotHolds(e.seq, e.seqSlot); }

    // The engine's pause (WorldInfo.Pauser), as the pause menu sets it. Not the "pause" console command: Mirror's Edge
    // turns that into TdPause, a TimeDilation slow-down that keeps Kismet running. The unbound delegate falls back to
    // GameInfo.CanUnpause, which returns true, so SetPause(false) clears it.
    void SetPaused(bool on)
    {
        if (auto* pc = game::Controller()) pc->SetPause(on, Classes::FScriptDelegate{});
    }

    int Activations(Classes::USequenceOp* op)
    {
        return op->IsA(Classes::USequenceEvent::StaticClass()) ? static_cast<Classes::USequenceEvent *>(op)->TriggerCount
                                                                : op->ActivateCount;
    }

    // An object of the open sequence by its path (objects are named uniquely inside their sequence)
    Classes::USequenceObject* ObjOf(const std::string& path)
    {
        if (!Alive() || path.empty()) return nullptr;
        const std::string name = Tail(path);
        for (std::size_t i = 0; i < g_seq->SequenceObjects.Num(); ++i)
            if (auto* o = g_seq->SequenceObjects[i]; o && o->GetName() == name) return o;
        return nullptr;
    }
    Classes::USequenceOp* OpOf(const std::string& path)
    {
        auto* o = ObjOf(path);
        return o && o->IsA(Classes::USequenceOp::StaticClass()) ? static_cast<Classes::USequenceOp *>(o) : nullptr;
    }

    bool Derives(const Classes::UClass* cls, const Classes::UClass* base)
    {
        for (const Classes::UStruct* s = cls; s; s = s->SuperField)
            if (s == base) return true;
        return false;
    }
    Classes::UClass* ClassNamed(const std::string& name, std::string& full)
    {
        if (name.find('.') != std::string::npos) {
            full = name;
            return Classes::UObject::FindClass("Class " + name);
        }
        for (const char* package : {"Engine.", "GameFramework.", "TdGame."})
            if (auto* c = Classes::UObject::FindClass(std::string("Class ") + package + name)) {
                full = package + name;
                return c;
            }
        return nullptr;
    }

    // How the layer file names an object of the level: its name when that finds it (unique in its level, and in the
    // map's own level or unique everywhere: a layer resolves a name in the map's level first), else its full path
    std::string LevelRef(Classes::USequenceObject* o)
    {
        const std::string name = o->GetName(), level = ki::LevelOf(o);
        int inLevel = 0, anywhere = 0;
        for (auto* x : ki::LevelObjects())
            if (x->GetName() == name) {
                ++anywhere;
                inLevel += ki::LevelOf(x) == level ? 1 : 0;
            }
        if (inLevel <= 1 && (Lower(level) == Lower(game::MapName()) || anywhere <= 1)) return name;
        return o->GetPathName();
    }
    std::string LayerName(const Classes::USequenceObject* made) { return "Ed_" + made->GetName(); }
    bool Made(const Classes::USequenceObject* o)
    {
        return std::any_of(g_edits.begin(), g_edits.end(), [&](const Edit& e) { return e.kind == Edit::Kind::Op && e.to == o; });
    }
    std::string RefOf(Classes::USequenceObject* o) { return Made(o) ? LayerName(o) : LevelRef(o); }
    bool Touches(const Edit& e, const Classes::USequenceObject* o) { return e.to == o || e.from == o; }

    Edit Begin(Edit::Kind kind)
    {
        Edit e;
        e.kind = kind;
        e.seq = g_seq;
        e.seqSlot = g_slot;
        return e;
    }

    void Undo(const Edit& e)
    {
        if (!Alive(e)) return;  // Gone with its level
        auto* toOp = static_cast<Classes::USequenceOp *>(e.to);
        switch (e.kind) {
        case Edit::Kind::Link: ki::RemoveLink(e.from, e.output, toOp, e.input); break;
        case Edit::Kind::Unlink: ki::AddLink(e.from, e.output, toOp, e.input, e.at, nullptr); break;
        case Edit::Kind::VarLink: ki::RemoveVariableLink(e.from, e.output, e.to); break;
        case Edit::Kind::VarUnlink: ki::AddVariableLink(e.from, e.output, e.to, e.at, nullptr); break;
        case Edit::Kind::Op: ki::RemoveOp(e.seq, e.to); break;
        case Edit::Kind::Remove: ki::PutBack(*e.removed); break;
        case Edit::Kind::Set: std::memcpy(e.address, e.old.data(), e.old.size()); break;
        }
    }
    void UndoAll()
    {
        for (auto e = g_edits.rbegin(); e != g_edits.rend(); ++e) Undo(*e);
        g_edits.clear();
    }

    std::string Quoted(const std::string& s) { return toml::format(toml::value(s)); }

    std::string ValueText(const mirage::reflect::Value& v)
    {
        using K = mirage::layout::Kind;
        namespace rf = mirage::reflect;
        switch (v.member->kind) {
        case K::Byte:
        case K::Int: return std::to_string(rf::GetInt(v));
        case K::Bool: return rf::GetInt(v) ? "true" : "false";
        case K::Float: return fmt::format("{}", rf::GetFloat(v));
        case K::Name:
        case K::Str: return Quoted(rf::GetText(v));
        case K::Object:
        case K::Class:
        case K::Component:
        case K::Interface: {
            Classes::UObject* o = rf::GetObj(v);
            return Quoted(o ? o->GetPathName() : std::string("None"));
        }
        default: return {};
        }
    }

    std::vector<kismet_editor::Property> ReadProperties(Classes::USequenceObject* o)
    {
        using K = mirage::layout::Kind;
        std::vector<kismet_editor::Property> out;
        for (const mirage::reflect::Member* m : mirage::reflect::List(o->Class)) {
            if (!(m->flags & 0x1) || m->arrayDim != 1) continue;  // CPF_Edit: what the designers' editor showed
            const mirage::reflect::Value v = mirage::reflect::Resolve(o->Class, o, m->name);
            if (!v) continue;
            const bool editable = m->kind == K::Byte || m->kind == K::Int || m->kind == K::Bool || m->kind == K::Float ||
                                  m->kind == K::Name || m->kind == K::Object || m->kind == K::Class || m->kind == K::Component;
            std::string value = ValueText(v);
            if (value.empty()) value = std::string("(") + mirage::layout::KindName(m->kind) + ")";
            out.push_back({m->name, mirage::layout::KindName(m->kind), std::move(value), editable});
        }
        std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
        return out;
    }

    void Refresh()
    {
        ki::Sequence graph;
        std::vector<kismet_editor::Property> props;
        std::string selected;
        {
            std::lock_guard lock(g_lock);
            selected = g_selected;
        }
        if (Alive()) {
            graph = ki::ReadSequence(g_seq);
            if (auto* o = ObjOf(selected)) props = ReadProperties(o);
        }
        std::vector<std::string> breaks;
        for (const Breakpoint& b : g_breaks) breaks.push_back(b.path);
        std::vector<std::string> edits = kismet_editor::Edits();
        std::lock_guard lock(g_lock);
        g_graph = std::move(graph);
        g_props = std::move(props);
        g_breakList = std::move(breaks);
        g_editList = std::move(edits);
        g_brokeCopy = g_brokeAt;
        g_count = g_edits.size();
        ++g_version;
    }

    // ---- The window (render thread) ----------------------------------------------------------------------------------
    // The graph is a VisualNodeSystem node area kept in step with the copy above: each refresh adds and removes nodes and
    // wires to match it. A wire the user draws or deletes there is an edit queued to the game thread, and the next
    // refresh shows what the level really has (a refused link disappears again).
    namespace vns = VisNodeSys;

    constexpr const char* kFlow = "flow";
    constexpr const char* kVariable = "variable";
    constexpr const char* kNodeType = "MirageKismetOp";

    bool g_syncing = false;     // The window changing the area itself: its socket events are not the user's edits
    // A wire the user drew (true) or deleted: flow (an op's output to an op's input) or variable (an op's slot to a
    // variable), by path and index
    std::function<void(bool link, bool variable, const std::string&, int, const std::string&, int)> g_wire;
    std::string g_menuNode;     // A node's context menu was asked for (render thread)

    std::string Short(const std::string& cls)
    {
        for (const char* p : {"SeqAct_", "SeqEvent_", "SeqCond_", "SeqVar_"})
            if (cls.rfind(p, 0) == 0) return cls.substr(std::strlen(p));
        return cls;
    }

    // An op as a node: its inputs, then its outputs and variable slots as sockets; a variable has one input
    class OpNode final : public vns::Node
    {
    public:
        explicit OpNode(const ki::Op& op) : path_(op.path), shape_(Shape(op)), kind_(op.kind), outputs_(op.outputs.size())
        {
            Type = kNodeType;
            bCouldBeDestroyedByUser = false;    // The window removes objects itself (Delete), the level's own too
            bCouldBeCopiedByUser = false;
            const bool variable = op.kind == ki::Op::Kind::Variable;
            base_ = variable || op.title.empty() ? Short(op.cls) : op.title;
            using Flow = vns::NodeSocket::SocketFlow;
            if (variable) AddSocket(new vns::NodeSocket(this, kVariable, "", Flow::Input));
            for (const auto& in : op.inputs) AddSocket(new vns::NodeSocket(this, kFlow, in, Flow::Input));
            for (const auto& out : op.outputs) AddSocket(new vns::NodeSocket(this, kFlow, out.desc, Flow::Output));
            for (const auto& v : op.variables) AddSocket(new vns::NodeSocket(this, kVariable, v.desc, Flow::Output));
            const std::size_t rows = std::max<std::size_t>({1, op.inputs.size(), op.outputs.size() + op.variables.size()});
            SetSize({variable ? 150.f : 220.f, NODE_TITLE_HEIGHT + NODE_HEIGHT_PER_SOCKET * 0.75f * static_cast<float>(rows)});
            Update(op, false);
        }

        // What the node's sockets are made from: a node whose op changed shape is made again
        static std::string Shape(const ki::Op& op)
        {
            return fmt::format("{}|{}|{}|{}", op.cls, op.inputs.size(), op.outputs.size(), op.variables.size());
        }
        const std::string& Path() const { return path_; }
        const std::string& ShapeKey() const { return shape_; }
        const std::string& Tooltip() const { return tooltip_; }
        ki::Op::Kind Kind() const { return kind_; }
        std::size_t FlowOutputs() const { return outputs_; }

        // The op's state now: activations in the title, the running colour, a breakpoint's mark
        void Update(const ki::Op& op, bool breakpoint)
        {
            std::string title = (breakpoint ? "[B] " : "") + base_;
            if (op.activations > 0) title += fmt::format(" ({})", op.activations);
            SetName(title);
            tooltip_ = fmt::format("{}\n{}{}\nactivated {} time{}{}", op.path, op.cls, op.comment.empty() ? "" : "\n" + op.comment,
                                   op.activations, op.activations == 1 ? "" : "s", breakpoint ? "\nbreakpoint" : "");
            ImColor c = kind_ == ki::Op::Kind::Event       ? ImColor(150, 60, 50)
                      : kind_ == ki::Op::Kind::Condition   ? ImColor(60, 110, 60)
                      : kind_ == ki::Op::Kind::Sequence    ? ImColor(110, 100, 40)
                      : kind_ == ki::Op::Kind::Variable    ? ImColor(70, 55, 95)
                                                           : ImColor(50, 80, 140);
            if (breakpoint) c = ImColor(170, 40, 40);
            if (op.active) c = ImColor(200, 160, 40);   // Running now
            TitleBackgroundColor = c;
            TitleBackgroundColorHovered = ImColor(std::min(1.f, c.Value.x * 1.25f), std::min(1.f, c.Value.y * 1.25f), std::min(1.f, c.Value.z * 1.25f));
        }

    protected:
        bool OpenContextMenu() override
        {
            g_menuNode = path_;     // The window's own menu, not the area's
            return true;
        }

        void SocketEvent(vns::NodeSocket* own, vns::NodeSocket* other, vns::NODE_SOCKET_EVENT event) override
        {
            // Each wire reports twice (both ends): its input end speaks for it
            if (g_syncing || !g_wire || !other || own->GetFlowDirection() != vns::NodeSocket::SocketFlow::Input) return;
            if (event != vns::CONNECTED && event != vns::DISCONNECTED) return;
            if (other->GetParent()->GetType() != kNodeType) return;
            const auto* from = static_cast<const OpNode*>(other->GetParent());
            const bool variable = own->GetAllowedTypes().front() == kVariable;
            const int out = static_cast<int>(from->GetSocketIndexByID(other->GetID()));
            g_wire(event == vns::CONNECTED, variable, from->Path(), variable ? out - static_cast<int>(from->FlowOutputs()) : out,
                   path_, static_cast<int>(GetSocketIndexByID(own->GetID())));
        }

    private:
        std::string path_, shape_, tooltip_, base_;
        ki::Op::Kind kind_;
        std::size_t outputs_;
    };

    class KismetEditor final : public Module
    {
    public:
        KismetEditor() : Module("Kismet Editor", "Misc", "The level's Kismet as a node graph: edit it live, save the edits as a mod's Kismet layer, debug it with breakpoints", 3) {}

        void OnDisable() override
        {
            game::RunOnGameThread([] {
                kismet_editor::Continue();
                g_breaks.clear();
                UndoAll();
                Refresh();
            });
        }
        void OnTick() override
        {
            kismet_editor::Tick();
            if (++ticks_ % 15 == 0 && gui::visible) Refresh();      // About four times a second while it can be seen
        }
        void OnRender() override
        {
            if (!gui::visible) return;
            ++g_frames;
            theme::Begin();
            ImGui::SetNextWindowPos({260.f, 90.f}, ImGuiCond_FirstUseEver);
            ImGui::SetNextWindowSize({1180.f, 640.f}, ImGuiCond_FirstUseEver);
            ImGui::SetNextWindowSizeConstraints({640.f, 320.f}, {FLT_MAX, FLT_MAX});
            bool open = true;
            if (ImGui::Begin("Kismet Editor", &open, ImGuiWindowFlags_NoCollapse)) Draw();
            ImGui::End();
            theme::End();
            if (!open) SetEnabled(false);
        }

    private:
        struct View
        {
            ki::Sequence graph;
            std::vector<ki::Sequence> list;
            std::vector<kismet_editor::Property> props;
            std::vector<std::string> breaks, edits, classes;
            std::string broke, status;
            unsigned long long version = 0;
        };

        void Draw()
        {
            if (!listed_) {
                listed_ = true;
                game::RunOnGameThread([] {
                    std::vector<ki::Sequence> list;
                    for (auto* s : ki::Sequences()) list.push_back(ki::ReadSequence(s, false));
                    std::sort(list.begin(), list.end(), [](const auto& a, const auto& b) { return a.path < b.path; });
                    std::vector<std::string> classes = kismet_editor::Placeable();
                    std::lock_guard lock(g_lock);
                    g_list = std::move(list);
                    g_classes = std::move(classes);
                });
            }
            View v;
            {
                std::lock_guard lock(g_lock);
                v.graph = g_graph;
                v.list = g_list;
                v.props = g_props;
                v.breaks = g_breakList;
                v.edits = g_editList;
                v.classes = g_classes;
                v.broke = g_brokeCopy;
                v.status = status_;
                v.version = g_version;
            }
            DrawToolbar(v);
            ImGui::BeginChild("##sequences", {230.f, 0.f}, ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX);
            if (ImGui::SmallButton("Refresh")) listed_ = false;
            for (const auto& s : v.list) {
                const float indent = static_cast<float>(std::max(0, static_cast<int>(std::count(s.path.begin(), s.path.end(), '.')) - 3)) * 8.f;
                if (indent > 0.f) ImGui::Indent(indent);
                if (ImGui::Selectable((s.name + "##" + s.path).c_str(), s.path == v.graph.path)) OpenOnGame(s.path);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s (%s)", s.path.c_str(), s.level.c_str());
                if (indent > 0.f) ImGui::Unindent(indent);
            }
            ImGui::EndChild();
            ImGui::SameLine();
            const float panel = selected_.empty() ? 0.f : 300.f;
            ImGui::BeginChild("##canvas", {panel > 0.f ? -panel - ImGui::GetStyle().ItemSpacing.x : 0.f, 0.f}, ImGuiChildFlags_Borders,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            if (v.graph.path.empty()) {
                if (area_ && !shown_.empty()) Sync(v, ImGui::GetContentRegionAvail());     // Empty the area
                ImGui::TextDisabled("Pick a sequence on the left");
            } else DrawCanvas(v);
            ImGui::EndChild();
            if (panel > 0.f) {
                ImGui::SameLine();
                ImGui::BeginChild("##properties", {0.f, 0.f}, ImGuiChildFlags_Borders);
                DrawPanel(v);
                ImGui::EndChild();
            }
        }

        void OpenOnGame(const std::string& path)
        {
            Select("");
            game::RunOnGameThread([path] { kismet_editor::Open(path); });
        }

        void Select(const std::string& path)
        {
            if (selected_ == path) return;
            selected_ = path;
            editing_.clear();
            editingName_.clear();
            {
                std::lock_guard lock(g_lock);
                g_selected = path;
                g_props.clear();
            }
            game::RunOnGameThread([] { Refresh(); });
        }

        // Queues `fn` (an editor function: false and `why` when it fails) to the game thread, a failure shown
        void Queue(std::string what, std::function<bool(std::string*)> fn)
        {
            game::RunOnGameThread([this, what = std::move(what), fn = std::move(fn)] {
                std::string why;
                SetStatus(fn(&why) ? std::string() : what + ": " + why);
            });
        }

        void SetStatus(std::string text)
        {
            std::lock_guard lock(g_lock);
            status_ = std::move(text);
        }

        void DrawToolbar(const View& v)
        {
            // The class to add: a filtered list of every placeable class
            ImGui::SetNextItemWidth(240.f);
            if (ImGui::BeginCombo("##class", class_.c_str(), ImGuiComboFlags_HeightLarge)) {
                if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
                ImGui::SetNextItemWidth(-1.f);
                ImGui::InputTextWithHint("##filter", "Filter (Log, SeqVar_Int...)", filter_, sizeof filter_);
                const std::string f = Lower(filter_);
                int shown = 0;
                for (const auto& c : v.classes) {
                    if (!f.empty() && Lower(c).find(f) == std::string::npos) continue;
                    if (++shown > 400) break;
                    if (ImGui::Selectable(c.c_str(), c == class_)) class_ = c;
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            ImGui::BeginDisabled(v.graph.path.empty());
            if (ImGui::Button("Add")) AddAt(area_ ? area_->GetRenderedViewCenter() : ImVec2{0.f, 0.f});
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(v.graph.parent.empty());
            if (ImGui::Button("Up")) OpenOnGame(v.graph.parent);
            ImGui::EndDisabled();
            ImGui::SameLine();
            const int edits = static_cast<int>(g_count.load());
            ImGui::BeginDisabled(edits == 0);
            const bool undoKey = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::GetIO().WantTextInput &&
                                 ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Z);
            if ((ImGui::Button("Undo") || undoKey) && edits > 0) game::RunOnGameThread([] { kismet_editor::UndoLast(); });
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::SetNextItemWidth(160.f);
            if (ImGui::BeginCombo("##mod", mod_.empty() ? "Save into mod..." : mod_.c_str())) {
                for (const auto& m : mirage::mods::List())
                    if (m.loaded && ImGui::Selectable(m.id.c_str(), m.id == mod_)) mod_ = m.id;
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            ImGui::BeginDisabled(mod_.empty() || edits == 0);
            if (ImGui::Button("Save as layer"))
                game::RunOnGameThread([mod = mod_, this] {
                    std::string why;
                    SetStatus(kismet_editor::Save(mod, &why) ? "Saved into " + mod + "'s Kismet layer" : "Save: " + why);
                });
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(edits == 0);
            if (ImGui::Button("Discard")) game::RunOnGameThread([] { kismet_editor::Discard(); });
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::TextDisabled("%d edit%s", edits, edits == 1 ? "" : "s");
            if (ImGui::IsItemHovered() && !v.edits.empty()) {
                ImGui::BeginTooltip();
                for (const auto& e : v.edits) ImGui::TextUnformatted(e.c_str());
                ImGui::EndTooltip();
            }
            if (!v.broke.empty()) {
                ImGui::SameLine();
                ImGui::TextColored({1.f, 0.75f, 0.2f, 1.f}, "Paused at %s", Tail(v.broke).c_str());
                ImGui::SameLine();
                if (ImGui::Button("Continue")) game::RunOnGameThread([] { kismet_editor::Continue(); });
            }
            if (!v.status.empty()) {
                ImGui::SameLine();
                ImGui::TextUnformatted(v.status.c_str());
            }
        }

        // A new object of the toolbar's class at `at` (the area's coordinates, which are the sequence's)
        void AddAt(ImVec2 at)
        {
            const int x = static_cast<int>(at.x), y = static_cast<int>(at.y);
            game::RunOnGameThread([cls = class_, x, y, this] {
                std::string why;
                SetStatus(kismet_editor::Add(cls, x, y, &why).empty() ? "Add: " + why : std::string());
            });
        }

        // The selected object: what it is, its actions, its properties
        void DrawPanel(const View& v)
        {
            const ki::Op* op = nullptr;
            for (const auto& o : v.graph.ops)
                if (o.path == selected_) op = &o;
            if (!op) {
                ImGui::TextDisabled("Nothing selected");
                return;
            }
            ImGui::TextUnformatted(op->name.c_str());
            ImGui::TextDisabled("%s, activated %d time%s", op->cls.c_str(), op->activations, op->activations == 1 ? "" : "s");
            if (!op->comment.empty()) ImGui::TextWrapped("%s", op->comment.c_str());
            NodeActions(*op, v, false);
            ImGui::Separator();
            if (!ImGui::BeginTable("##props", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY)) return;
            ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthStretch, 0.45f);
            ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 0.55f);
            for (const auto& p : v.props) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(p.name.c_str());
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", p.kind.c_str());
                ImGui::TableNextColumn();
                if (!p.editable) {
                    ImGui::TextDisabled("%s", p.value.c_str());
                    continue;
                }
                // The text being typed stays the user's until Enter (or until it loses focus); otherwise it follows the object
                std::string& text = editing_[p.name];
                if (editingName_ != p.name) text = p.value;
                char buffer[512];
                std::snprintf(buffer, sizeof buffer, "%s", text.c_str());
                ImGui::SetNextItemWidth(-1.f);
                const bool enter = ImGui::InputText(("##" + p.name).c_str(), buffer, sizeof buffer, ImGuiInputTextFlags_EnterReturnsTrue);
                if (enter) {
                    Queue("Set " + p.name, [path = op->path, name = p.name, value = std::string(buffer)](std::string* why) {
                        return kismet_editor::Set(path, name, value, why);
                    });
                    editingName_.clear();
                } else if (ImGui::IsItemActive()) {
                    editingName_ = p.name;
                    text = buffer;
                } else if (editingName_ == p.name) editingName_.clear();
            }
            ImGui::EndTable();
        }

        // An object's actions: open (a sequence), fire (an event), breakpoint, remove. As buttons or as menu items.
        void NodeActions(const ki::Op& op, const View& v, bool menu)
        {
            bool first = true;
            const auto item = [&](const char* label) {
                if (menu) return ImGui::MenuItem(label);
                if (!first) ImGui::SameLine();
                first = false;
                return ImGui::SmallButton(label);
            };
            if (op.kind == ki::Op::Kind::Sequence && item("Open")) OpenOnGame(op.path);
            if (op.kind == ki::Op::Kind::Event && item("Fire"))
                Queue("Fire", [path = op.path](std::string* why) { return kismet_editor::Fire(path, "", why); });
            if (op.kind != ki::Op::Kind::Variable && op.kind != ki::Op::Kind::Sequence) {
                const bool on = std::find(v.breaks.begin(), v.breaks.end(), op.path) != v.breaks.end();
                if (item(on ? "Clear breakpoint" : "Breakpoint"))
                    game::RunOnGameThread([path = op.path, on] {
                        kismet_editor::Break(path, !on);
                        Refresh();
                    });
            }
            if (op.kind != ki::Op::Kind::Sequence && item("Remove"))
                Queue("Remove", [path = op.path](std::string* why) { return kismet_editor::Remove(path, why); });
        }

        void CreateArea()
        {
            ImFontAtlas* atlas = ImGui::GetIO().Fonts;
            const int sourcesBefore = atlas->Sources.Size;
            NODE_SYSTEM.Initialize();
            // VisualNodeSystem gives the atlas its font in a buffer from new[], owned by the atlas: ImGui would free it with
            // its own allocator (core/imgui/imgui_heap's private heap), not delete[], when the atlas goes (at unload), and
            // that corrupted the process heap. Kept by us instead: one font, for the rest of the process.
            for (int i = sourcesBefore; i < atlas->Sources.Size; ++i) atlas->Sources[i].FontDataOwnedByAtlas = false;
            NODE_SYSTEM.AssociateSocketTypeToColor(kFlow, ImColor(120, 200, 120));
            NODE_SYSTEM.AssociateSocketTypeToColor(kVariable, ImColor(170, 150, 210));
            area_ = NODE_SYSTEM.CreateNodeArea();
            area_->SetIsFillingWindow(true);
            // Right click on the empty graph: add an object of the toolbar's class where the menu opened
            area_->SetMainContextMenuFunction([this] {
                if (!ImGui::MenuItem(fmt::format("Add {}", class_).c_str(), nullptr, false, !class_.empty())) return;
                const ImVec2 m = ImGui::GetMousePosOnOpeningCurrentPopup();
                const ImVec2 offset = area_->GetRenderOffset();
                const float zoom = area_->GetZoomFactor();
                AddAt({(m.x - canvasPos_.x - offset.x) / zoom, (m.y - canvasPos_.y - offset.y) / zoom});
            });
            g_wire = [this](bool link, bool variable, const std::string& from, int out, const std::string& to, int in) {
                const char* what = variable ? (link ? "Link variable" : "Unlink variable") : (link ? "Link" : "Unlink");
                Queue(what, [=](std::string* why) {
                    if (variable) return link ? kismet_editor::LinkVariable(from, out, to, why) : kismet_editor::UnlinkVariable(from, out, to, why);
                    return link ? kismet_editor::Link(from, out, to, in, why) : kismet_editor::Unlink(from, out, to, in, why);
                });
            };
        }

        void DrawCanvas(const View& v)
        {
            if (!area_) CreateArea();
            canvasPos_ = ImGui::GetWindowPos();
            if (v.version != version_ || v.graph.path != shown_) {
                Sync(v, ImGui::GetContentRegionAvail());
                version_ = v.version;
            }
            g_menuNode.clear();
            area_->Update();
            const vns::Node* hovered = area_->GetHovered();
            const OpNode* hoveredOp = hovered && hovered->GetType() == kNodeType ? static_cast<const OpNode*>(hovered) : nullptr;
            if (hoveredOp) ImGui::SetTooltip("%s", hoveredOp->Tooltip().c_str());

            // The selection: the panel shows the first selected node
            std::string selected;
            for (vns::Node* n : area_->GetSelected())
                if (n->GetType() == kNodeType) {
                    selected = static_cast<OpNode*>(n)->Path();
                    break;
                }
            Select(selected);

            // A sequence opened by a double click
            if (hoveredOp && hoveredOp->Kind() == ki::Op::Kind::Sequence && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                OpenOnGame(hoveredOp->Path());
                return;
            }
            // Delete: the selected nodes removed (the area deletes the selected wires itself, which unlinks them)
            if (ImGui::IsWindowFocused() && !ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Delete, false))
                for (vns::Node* n : area_->GetSelected())
                    if (n->GetType() == kNodeType && static_cast<OpNode*>(n)->Kind() != ki::Op::Kind::Sequence)
                        Queue("Remove", [path = static_cast<OpNode*>(n)->Path()](std::string* why) { return kismet_editor::Remove(path, why); });
            // Moves: a node let go somewhere else keeps its place
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
                for (auto& [path, node] : nodes_) {
                    const ImVec2 p = node->GetPosition();
                    ImVec2& seen = placed_[path];
                    if (static_cast<int>(p.x) == static_cast<int>(seen.x) && static_cast<int>(p.y) == static_cast<int>(seen.y)) continue;
                    seen = p;
                    Queue("Move", [path, x = static_cast<int>(p.x), y = static_cast<int>(p.y)](std::string* why) {
                        return kismet_editor::Move(path, x, y, why);
                    });
                }

            // A node's context menu (the area's own is replaced: its "Convert to sub area" would break the graph)
            if (!g_menuNode.empty()) {
                menuNode_ = g_menuNode;
                ImGui::OpenPopup("##kismet_node");
            }
            if (ImGui::BeginPopup("##kismet_node")) {
                const ki::Op* op = nullptr;
                for (const auto& o : v.graph.ops)
                    if (o.path == menuNode_) op = &o;
                if (op) {
                    ImGui::TextDisabled("%s", op->name.c_str());
                    ImGui::Separator();
                    NodeActions(*op, v, true);
                } else ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
        }

        // The area made to match the graph: nodes added, removed, made again or brought up to date, then wires connected
        // and disconnected. A new sequence starts from an empty area, fitted to the view.
        void Sync(const View& v, ImVec2 view)
        {
            const ki::Sequence& graph = v.graph;
            g_syncing = true;
            const bool fresh = graph.path != shown_;
            if (fresh) {
                area_->Clear();
                nodes_.clear();
                placed_.clear();
                shown_ = graph.path;
            }
            // Cooking dropped the designers' positions when every op is at the origin: a grid instead
            const bool grid = std::all_of(graph.ops.begin(), graph.ops.end(), [](const ki::Op& o) { return o.x == 0 && o.y == 0; });
            std::set<std::string> seen;
            for (std::size_t i = 0; i < graph.ops.size(); ++i) {
                const ki::Op& op = graph.ops[i];
                const bool breakpoint = std::find(v.breaks.begin(), v.breaks.end(), op.path) != v.breaks.end();
                seen.insert(op.path);
                auto it = nodes_.find(op.path);
                if (it != nodes_.end() && it->second->ShapeKey() != OpNode::Shape(op)) {
                    area_->Delete(it->second);
                    nodes_.erase(it);
                    it = nodes_.end();
                }
                const ImVec2 at = grid ? ImVec2{static_cast<float>(i % 8) * 260.f, static_cast<float>(i / 8) * 180.f}
                                       : ImVec2{static_cast<float>(op.x), static_cast<float>(op.y)};
                if (it != nodes_.end()) {
                    it->second->Update(op, breakpoint);
                    // Moved in the level (an undo, a layer): follow it, unless the user is dragging
                    if (!grid && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                        const ImVec2 was = placed_[op.path];
                        if (static_cast<int>(was.x) != op.x || static_cast<int>(was.y) != op.y) {
                            it->second->SetPosition(at);
                            placed_[op.path] = at;
                        }
                    }
                    continue;
                }
                auto* node = new OpNode(op);
                node->Update(op, breakpoint);
                node->SetPosition(at);
                area_->AddNode(node);
                nodes_[op.path] = node;
                placed_[op.path] = at;
            }
            for (auto it = nodes_.begin(); it != nodes_.end();) {
                if (seen.count(it->first)) {
                    ++it;
                    continue;
                }
                area_->Delete(it->second);
                placed_.erase(it->first);
                it = nodes_.erase(it);
            }

            using Wire = std::tuple<OpNode*, std::size_t, OpNode*, std::size_t>;      // Out node, output, in node, input
            std::set<Wire> want, have;
            for (const ki::Op& op : graph.ops) {
                OpNode* from = nodes_[op.path];
                for (std::size_t o = 0; o < op.outputs.size(); ++o)
                    for (const ki::Link& l : op.outputs[o].links)
                        if (const auto t = nodes_.find(l.op); t != nodes_.end() && l.input >= 0 && static_cast<std::size_t>(l.input) < t->second->GetInputSocketCount())
                            want.insert({from, o, t->second, static_cast<std::size_t>(l.input)});
                for (std::size_t s = 0; s < op.variables.size(); ++s)
                    for (const auto& var : op.variables[s].variables)
                        if (const auto t = nodes_.find(var); t != nodes_.end() && t->second->Kind() == ki::Op::Kind::Variable)
                            want.insert({from, op.outputs.size() + s, t->second, 0});
            }
            for (const auto& [path, node] : nodes_)
                for (std::size_t o = 0; o < node->GetOutputSocketCount(); ++o)
                    for (const vns::NodeSocket* s : node->GetSocketByIndex(o, vns::NodeSocket::SocketFlow::Output)->GetConnectedSockets())
                        if (s->GetParent()->GetType() == kNodeType)
                            have.insert({node, o, static_cast<OpNode*>(s->GetParent()), s->GetParent()->GetSocketIndexByID(s->GetID())});
            for (const auto& [a, o, b, in] : have)
                if (!want.count({a, o, b, in})) area_->TryToDisconnect(a, o, b, in);
            for (const auto& [a, o, b, in] : want)
                if (!have.count({a, o, b, in})) area_->TryToConnect(a, o, b, in);  // An op linked to itself can't be shown
            g_syncing = false;

            if (fresh && !nodes_.empty()) {
                ImVec2 min, max;
                area_->GetAllElementsAABB(min, max);
                const ImVec2 size{std::max(1.f, max.x - min.x), std::max(1.f, max.y - min.y)};
                area_->SetZoomFactor(std::clamp(std::min(view.x / (size.x + 80.f), view.y / (size.y + 80.f)), 0.2f, 1.f));
                area_->CenterViewOnAllElements();
            }
        }

        std::uint64_t ticks_ = 0;
        bool listed_ = false;
        std::string shown_, mod_, status_, selected_, menuNode_, editingName_;    // status_ under g_lock
        std::string class_ = "Engine.SeqAct_Log";
        char filter_[128] = "";
        std::map<std::string, std::string> editing_;        // Property texts in the panel
        vns::NodeArea* area_ = nullptr;                     // Render thread only
        std::map<std::string, OpNode*> nodes_;              // Op path -> its node in area_
        std::map<std::string, ImVec2> placed_;              // Op path -> where its node was last put or seen
        unsigned long long version_ = ~0ull;                // The refresh area_ was last synced to
        ImVec2 canvasPos_{0.f, 0.f};
    };
    MEM_MODULE(KismetEditor)
}

// ---- The editor's functions (game thread) ------------------------------------------------------------------------------
namespace kismet_editor
{
    bool Open(const std::string& path)
    {
        g_seq = nullptr;
        g_slot = -1;
        if (!path.empty())
            for (auto* s : ki::Sequences())
                if (ki::ReadSequence(s, false).path == path) {
                    g_seq = s;
                    g_slot = s->ObjectInternalInteger;
                    break;
                }
        Refresh();
        return g_seq != nullptr;
    }

    ki::Sequence Graph()
    {
        std::lock_guard lock(g_lock);
        return g_graph;
    }

    bool Link(const std::string& from, int output, const std::string& to, int input, std::string* error)
    {
        auto* a = OpOf(from);
        auto* b = OpOf(to);
        if (!a || !b) return Fail(error, "both ends must be ops of the open sequence");
        const ki::LinkResult r = ki::AddLink(a, output, b, input, -1, error);
        if (r == ki::LinkResult::Failed) return false;
        if (r == ki::LinkResult::Added) {
            // Linking back what this editor unlinked cancels that edit
            const auto it = std::find_if(g_edits.begin(), g_edits.end(), [&](const Edit& e) {
                return e.kind == Edit::Kind::Unlink && e.from == a && e.to == b && e.output == output && e.input == input;
            });
            if (it != g_edits.end()) g_edits.erase(it);
            else {
                Edit e = Begin(Edit::Kind::Link);
                e.from = a, e.to = b, e.output = output, e.input = input;
                g_edits.push_back(e);
            }
        }
        Refresh();
        return true;
    }

    bool Unlink(const std::string& from, int output, const std::string& to, int input, std::string* error)
    {
        auto* a = OpOf(from);
        auto* b = OpOf(to);
        if (!a || !b) return Fail(error, "both ends must be ops of the open sequence");
        const int at = ki::RemoveLink(a, output, b, input);
        if (at < 0) return Fail(error, "there is no such link");
        const auto it = std::find_if(g_edits.begin(), g_edits.end(), [&](const Edit& e) {
            return e.kind == Edit::Kind::Link && e.from == a && e.to == b && e.output == output && e.input == input;
        });
        if (it != g_edits.end()) g_edits.erase(it);     // Unlinking what this editor linked cancels that edit
        else {
            Edit e = Begin(Edit::Kind::Unlink);
            e.from = a, e.to = b, e.output = output, e.input = input, e.at = at;
            g_edits.push_back(e);
        }
        Refresh();
        return true;
    }

    bool LinkVariable(const std::string& op, int slot, const std::string& variable, std::string* error)
    {
        auto* a = OpOf(op);
        auto* v = ObjOf(variable);
        if (!a || !v) return Fail(error, "an op and a variable of the open sequence are needed");
        const ki::LinkResult r = ki::AddVariableLink(a, slot, v, -1, error);
        if (r == ki::LinkResult::Failed) return false;
        if (r == ki::LinkResult::Added) {
            const auto it = std::find_if(g_edits.begin(), g_edits.end(), [&](const Edit& e) {
                return e.kind == Edit::Kind::VarUnlink && e.from == a && e.to == v && e.output == slot;
            });
            if (it != g_edits.end()) g_edits.erase(it);
            else {
                Edit e = Begin(Edit::Kind::VarLink);
                e.from = a, e.to = v, e.output = slot;
                g_edits.push_back(e);
            }
        }
        Refresh();
        return true;
    }

    bool UnlinkVariable(const std::string& op, int slot, const std::string& variable, std::string* error)
    {
        auto* a = OpOf(op);
        auto* v = ObjOf(variable);
        if (!a || !v) return Fail(error, "an op and a variable of the open sequence are needed");
        const int at = ki::RemoveVariableLink(a, slot, v);
        if (at < 0) return Fail(error, "there is no such variable link");
        const auto it = std::find_if(g_edits.begin(), g_edits.end(), [&](const Edit& e) {
            return e.kind == Edit::Kind::VarLink && e.from == a && e.to == v && e.output == slot;
        });
        if (it != g_edits.end()) g_edits.erase(it);
        else {
            Edit e = Begin(Edit::Kind::VarUnlink);
            e.from = a, e.to = v, e.output = slot, e.at = at;
            g_edits.push_back(e);
        }
        Refresh();
        return true;
    }

    std::string Add(const std::string& cls, int x, int y, std::string* error)
    {
        if (!Alive()) {
            Fail(error, "no sequence open");
            return "";
        }
        std::string full;
        Classes::UClass* c = ClassNamed(cls, full);
        if (!c) {
            Fail(error, "no class " + cls);
            return "";
        }
        if (Derives(c, Classes::USequence::StaticClass())) {
            Fail(error, "sequences can't be added here");
            return "";
        }
        Classes::USequenceObject* o = ki::ConstructObject(g_seq, c, error);
        if (!o) return "";
        o->ObjPosX = x;
        o->ObjPosY = y;
        Edit e = Begin(Edit::Kind::Op);
        e.to = o, e.cls = full, e.x = x, e.y = y;
        g_edits.push_back(e);
        Refresh();
        return ki::ReadSequence(g_seq, false).path + "." + o->GetName();
    }

    bool Remove(const std::string& path, std::string* error)
    {
        Classes::USequenceObject* o = ObjOf(path);
        if (!o) return Fail(error, "no object " + Tail(path) + " in the open sequence");
        if (o->IsA(Classes::USequence::StaticClass())) return Fail(error, "sequences aren't removed");
        std::erase_if(g_breaks, [&](const Breakpoint& b) { return b.op == o; });
        if (Made(o)) {
            // One of this editor's own: it goes with every edit made to it, as if it had never been there
            for (int i = static_cast<int>(g_edits.size()) - 1; i >= 0; --i)
                if (Touches(g_edits[i], o)) {
                    Undo(g_edits[i]);
                    g_edits.erase(g_edits.begin() + i);
                }
            Refresh();
            return true;
        }
        Edit e = Begin(Edit::Kind::Remove);
        e.to = o;
        e.removed = std::make_shared<ki::Removed>();
        if (!ki::TakeOut(g_seq, o, e.removed.get())) return Fail(error, Tail(path) + " isn't in the open sequence");
        g_edits.push_back(e);
        Refresh();
        return true;
    }

    bool Set(const std::string& path, const std::string& property, const std::string& value, std::string* error)
    {
        Classes::USequenceObject* o = ObjOf(path);
        if (!o) return Fail(error, "no object " + Tail(path) + " in the open sequence");
        const mirage::reflect::Value v = mirage::reflect::Resolve(o->Class, o, property);
        if (!v) return Fail(error, v.error);
        // The text as a TOML value; a bare word that isn't one is a name
        std::string text = value;
        toml::value parsed;
        try {
            parsed = toml::parse_str("v = " + text).at("v");
        } catch (const std::exception&) {
            text = Quoted(value);
            parsed = toml::value(value);
        }
        std::vector<std::uint8_t> old(v.address, v.address + v.member->elementSize);
        std::string why;
        if (!mirage::layers::SetValue(o, property, parsed, &why)) return Fail(error, why);
        // A property set again keeps the first value it had, to put back
        const auto it = std::find_if(g_edits.begin(), g_edits.end(), [&](const Edit& e) {
            return e.kind == Edit::Kind::Set && e.to == o && e.property == property;
        });
        if (it != g_edits.end()) it->value = text;
        else {
            Edit e = Begin(Edit::Kind::Set);
            e.to = o, e.property = property, e.value = text, e.old = std::move(old), e.address = v.address;
            g_edits.push_back(e);
        }
        Refresh();
        return true;
    }

    bool Move(const std::string& path, int x, int y, std::string* error)
    {
        Classes::USequenceObject* o = ObjOf(path);
        if (!o) return Fail(error, "no object " + Tail(path) + " in the open sequence");
        if (o->ObjPosX != x && !Set(path, "ObjPosX", std::to_string(x), error)) return false;
        if (o->ObjPosY != y && !Set(path, "ObjPosY", std::to_string(y), error)) return false;
        return true;
    }

    std::vector<Property> Properties(const std::string& path)
    {
        Classes::USequenceObject* o = ObjOf(path);
        return o ? ReadProperties(o) : std::vector<Property>{};
    }

    std::vector<std::string> Placeable()
    {
        std::vector<std::string> out;
        const auto& objects = Classes::UObject::GetGlobalObjects();
        for (std::size_t i = 0; i < objects.Num(); ++i) {
            Classes::UObject* o = objects.GetByIndex(i);
            if (!o || !o->IsA(Classes::UClass::StaticClass())) continue;
            auto* c = static_cast<Classes::UClass*>(o);
            if (!Derives(c, Classes::USequenceObject::StaticClass()) || Derives(c, Classes::USequence::StaticClass())) continue;
            if ((mirage::classes::ClassFlags(c) & 0x1) || !c->Outer) continue;     // Abstract
            out.push_back(c->Outer->GetName() + "." + c->GetName());
        }
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return out;
    }

    std::vector<std::string> Edits()
    {
        std::vector<std::string> out;
        for (const Edit& e : g_edits) {
            if (!Alive(e)) {
                out.push_back("(gone with its level)");
                continue;
            }
            switch (e.kind) {
            case Edit::Kind::Op: out.push_back("add " + LayerName(e.to) + " (" + e.cls + ")"); break;
            case Edit::Kind::Remove: out.push_back("remove " + LevelRef(e.to)); break;
            case Edit::Kind::Set: out.push_back(fmt::format("set {}.{} = {}", RefOf(e.to), e.property, e.value)); break;
            case Edit::Kind::VarLink:
            case Edit::Kind::VarUnlink:
                out.push_back(fmt::format("{} {}[{}] -> {}", e.kind == Edit::Kind::VarLink ? "varlink" : "varunlink", RefOf(e.from),
                                          e.output, RefOf(e.to)));
                break;
            default:
                out.push_back(fmt::format("{} {}[{}] -> {}[{}]", e.kind == Edit::Kind::Link ? "link" : "unlink", RefOf(e.from), e.output,
                                          RefOf(e.to), e.input));
            }
        }
        return out;
    }

    bool UndoLast()
    {
        if (g_edits.empty()) return false;
        Undo(g_edits.back());
        g_edits.pop_back();
        Refresh();
        return true;
    }

    void Discard()
    {
        UndoAll();
        Refresh();
    }

    bool Save(const std::string& modId, std::string* error)
    {
        std::erase_if(g_edits, [](const Edit& e) { return !Alive(e); });     // Edits of a level that is gone
        if (g_edits.empty()) return Fail(error, "no edits to save");
        std::filesystem::path dir;
        for (const auto& m : mirage::mods::List())
            if (m.id == modId && m.loaded) dir = m.dir;
        if (dir.empty()) return Fail(error, "no loaded mod " + modId);
        // The layer's text, in the order the layer applies it
        std::ostringstream text;
        text << "\n# Saved by the Kismet Editor\n";
        const auto each = [&](Edit::Kind kind, const auto& write) {
            for (const Edit& e : g_edits)
                if (e.kind == kind) write(e);
        };
        each(Edit::Kind::Op, [&](const Edit& e) {
            text << "[[op]]\nname = " << Quoted(LayerName(e.to)) << "\nclass = " << Quoted(e.cls) << "\nsequence = "
                 << Quoted(LevelRef(e.seq)) << "\n[op.properties]\nObjPosX = " << e.x << "\nObjPosY = " << e.y << "\n\n";
        });
        for (const auto kind : {Edit::Kind::Unlink, Edit::Kind::Link})
            each(kind, [&](const Edit& e) {
                text << (kind == Edit::Kind::Link ? "[[link]]" : "[[unlink]]") << "\nfrom = " << Quoted(RefOf(e.from)) << "\noutput = " << e.output
                     << "\nto = " << Quoted(RefOf(e.to)) << "\ninput = " << e.input << "\n\n";
            });
        for (const auto kind : {Edit::Kind::VarUnlink, Edit::Kind::VarLink})
            each(kind, [&](const Edit& e) {
                text << (kind == Edit::Kind::VarLink ? "[[varlink]]" : "[[varunlink]]") << "\nfrom = " << Quoted(RefOf(e.from))
                     << "\nvariable = " << e.output << "\nto = " << Quoted(RefOf(e.to)) << "\n\n";
            });
        each(Edit::Kind::Set, [&](const Edit& e) {
            text << "[[set]]\nop = " << Quoted(RefOf(e.to)) << "\n[set.properties]\n" << e.property << " = " << e.value << "\n\n";
        });
        each(Edit::Kind::Remove, [&](const Edit& e) { text << "[[remove]]\nop = " << Quoted(LevelRef(e.to)) << "\n\n"; });

        const std::filesystem::path file = dir / "kismet" / (Lower(game::MapName()) + ".toml");
        std::error_code ec;
        std::filesystem::create_directories(file.parent_path(), ec);
        {
            std::ofstream out(file, std::ios::binary | std::ios::app);
            if (!out) return Fail(error, "can't write " + file.string());
            out << text.str();
        }
        spdlog::info("Kismet Editor: {} edit(s) saved into {}", g_edits.size(), file.string());
        UndoAll();      // The layer applies them from now on
        Refresh();
        return true;
    }

    bool Fire(const std::string& event, const std::string& output, std::string* error)
    {
        Classes::USequenceObject* o = ObjOf(event);
        if (!o || !o->IsA(Classes::USequenceEvent::StaticClass())) return Fail(error, Tail(event) + " isn't an event of the open sequence");
        if (!mirage::mods::game_api::KismetFire(nullptr, reinterpret_cast<MirageObject*>(o), output.empty() ? nullptr : output.c_str(), nullptr))
            return Fail(error, "the event didn't activate (disabled, out of triggers, or retriggered too soon)");
        Refresh();
        return true;
    }

    void Break(const std::string& path, bool on)
    {
        Classes::USequenceOp* op = OpOf(path);
        std::erase_if(g_breaks, [&](const Breakpoint& b) { return b.path == path || (op && b.op == op); });
        if (on && op) g_breaks.push_back({op, op->ObjectInternalInteger, Activations(op), path});
    }

    std::vector<std::string> Breakpoints()
    {
        std::vector<std::string> out;
        for (const Breakpoint& b : g_breaks) out.push_back(b.path);
        return out;
    }

    std::string BrokeAt() { return g_brokeAt; }

    bool Continue()
    {
        if (g_brokeAt.empty()) return false;
        g_brokeAt.clear();
        SetPaused(false);
        for (Breakpoint& b : g_breaks)
            if (SlotHolds(b.op, b.slot)) b.last = Activations(b.op);
        Refresh();
        return true;
    }

    void Tick()
    {
        if (g_breaks.empty()) return;
        std::erase_if(g_breaks, [](const Breakpoint& b) { return !SlotHolds(b.op, b.slot); });     // Gone with their level
        if (!g_brokeAt.empty()) return;
        for (Breakpoint& b : g_breaks) {
            const int now = Activations(b.op);
            if (now <= b.last) {
                b.last = now;
                continue;
            }
            b.last = now;
            g_brokeAt = b.path;
            SetPaused(true);
            spdlog::info("Kismet Editor: breakpoint on {} ({} activation{}): paused", b.path, now, now == 1 ? "" : "s");
            Refresh();
            return;
        }
    }

    unsigned long long Frames() { return g_frames.load(); }
}
