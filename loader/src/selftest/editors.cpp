#include "selftest/harness.h"

#if MIRAGE_GAME
#include "core/setting.h"
#include "game/object_query.h"
#include "game/uobject.h"
#include "gui.h"
#include "paths.h"
#include "runtime/kismet/kismet.h"
#include "runtime/kismet/kismet_layers.h"
#include "runtime/mods/mod_game.h"
#include "runtime/mods/mod_world.h"
#include "runtime/mods/mods.h"
#include "util/glz_compat.h"
#if MIRAGE_FEATURE_KISMET_EDITOR
#include "features/misc/kismet_editor.h"
#endif
#if MIRAGE_FEATURE_SCRIPT_EDITOR
#include "features/misc/script_editor.h"
#include "font.h"
#endif
#if MIRAGE_FEATURE_LEVEL_EDITOR
#include "features/misc/level_editor/camera.h"
#include "features/misc/level_editor/level_editor.h"
#include "features/misc/level_editor/scene.h"
#endif
#if MIRAGE_FEATURE_OBJECT_INSPECTOR
#include "features/misc/object_inspector.h"
#endif

#include <imgui.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace selftest::detail
{
    namespace
    {
        using jc::json;

        // Collision View is a native first-party mod (mods/mirage-collision): what it sees comes from what it shares (JSON).
        json CollisionShared(const char *key)
        {
            std::string v(1 << 16, '\0');
            const uint32_t n = mirage::mods::game_api::ShareGet("mirage-collision", key, v.data(),
                                                                static_cast<uint32_t>(v.size()));
            v.resize(std::min<std::size_t>(n, v.size() - 1));
            const json j = jc::parse(v);
            return j.is_object() ? j : jc::new_object();
        }

        // Turns the player's view toward a point (what the panel's Nearby click does)
        void FaceTowards(float x, float y, float z)
        {
            OnGameThread([x, y, z]
            {
                auto *pc = game::Controller();
                const rmath::Camera cam = game::GetCamera();
                if (!pc || !cam.valid) return;
                const float dx = x - cam.pos.x, dy = y - cam.pos.y, dz = z - cam.pos.z;
                const float flat = std::sqrt(dx * dx + dy * dy);
                constexpr float kUnits = 65536.f / (2.f * 3.14159265f);
                pc->Rotation.Yaw = static_cast<int>(std::atan2(dy, dx) * kUnits) & 0xFFFF;
                pc->Rotation.Pitch = static_cast<int>(std::atan2(dz, flat) * kUnits) & 0xFFFF;
            });
        }
    } // namespace

    void TestCollisionInspect()
    {
        Step &s = Begin("Collision view inspect");
        Probe p(s);
        Module *view = modules::Find("Collision View");
        auto *inspect = view ? dynamic_cast<ctl::Checkbox *>(view->FindSetting("Inspect")) : nullptr;
        if (!view || !inspect)
        {
            if (!ModLoaded("mirage-collision")) s.notes.push_back(
                "left out: mirage-collision isn't loaded (switched off in the mod manager?)");
            else p.Problem("the Collision View module or its Inspect section was not found");
            End(s);
            return;
        }
        auto *labels = dynamic_cast<ctl::Checkbox *>(view->FindSetting("Labels")); // Drawn meanwhile (on screen)
        const bool labelsWas = labels && labels->Get();
        const bool enabledWas = view->Enabled(), expandedWas = view->expanded, inspectWas = inspect->Get();
        unsigned yawWas = 0, pitchWas = 0;
        OnGameThread([&]
        {
            if (auto *pc = game::Controller())
            {
                yawWas = pc->Rotation.Yaw;
                pitchWas = pc->Rotation.Pitch;
            }
        });
        game::SetCameraTracking(true);
        OnRenderThread([&]
        {
            view->expanded = true;
            inspect->Set(true);
            if (labels) labels->Set(true);
            if (!view->Enabled()) view->SetEnabled(true);
        });

        json nearby = jc::new_array();
        WaitFor(10.0, [&]
        {
            nearby = jc::value(CollisionShared("inspect"), "nearby", jc::new_array());
            return !nearby.empty();
        });
        if (nearby.empty()) p.Problem("no volumes listed near the player");
        int tried = 0, matched = 0;
        for (const auto &n: jc::items(nearby))
        {
            if (tried >= 5 || g_aborted) break;
            const std::string name = jc::value(n, "name", std::string());
            const float distance = jc::value(n, "distance", 0.f);
            if (distance <= 0.f || name.empty()) continue; // Inside it: the view ray starts in it
            ++tried;
            FaceTowards(jc::value(n, "x", 0.f), jc::value(n, "y", 0.f), jc::value(n, "z", 0.f));
            WaitTicks(45); // The mod shares twice a second
            const json look = jc::value(CollisionShared("inspect"), "look", jc::new_object());
            const bool valid = jc::value(look, "valid", false);
            const std::string lookName = jc::value(look, "name", std::string());
            bool behindIt = false;
            std::string behind;
            for (const auto &b: jc::items(look, "behind"))
            {
                const std::string bn = jc::value(b, "name", std::string());
                behindIt |= valid && bn == name;
                behind += " " + bn + "@" + std::to_string(static_cast<int>(jc::value(b, "at", 0.f)));
            }
            const bool front = valid && lookName == name;
            const bool ok = front || behindIt;
            matched += ok ? 1 : 0;
            const std::string what = front
                                         ? "looked at it"
                                         : behindIt
                                               ? "on the line behind " + lookName
                                               : valid
                                                     ? "looked at " + lookName
                                                     : "looked at nothing";
            char note[200];
            std::snprintf(note, sizeof note, "faced %s (center %.0f away): %s, hit %.0f away", name.c_str(),
                          distance,
                          what.c_str(), jc::value(look, "distance", 0.f));
            s.notes.push_back(note);
            if (!behind.empty()) s.notes.push_back("  also on the line:" + behind);
            if (ok) break;
        }
        s.notes.push_back(std::to_string(nearby.size()) + " volumes listed nearby");
        if (!nearby.empty() && tried == 0) p.Problem(
            "the player is inside every volume listed nearby: nothing to face");
        if (tried > 0 && matched == 0) p.Problem("facing a nearby volume never made the look-at report it");

        OnGameThread([&]
        {
            if (auto *pc = game::Controller())
            {
                pc->Rotation.Yaw = yawWas;
                pc->Rotation.Pitch = pitchWas;
            }
        });
        OnRenderThread([&]
        {
            if (labels) labels->Set(labelsWas);
            inspect->Set(inspectWas);
            view->expanded = expandedWas;
            view->SetEnabled(enabledWas);
        });
        WaitTicks(5);
        p.Check(1, true);
        End(s);
    }

    // Static geometry in the collision view: the level is read (a slice per tick), real collision comes out of it (not only
    // bounding boxes), something is drawn near the player, and the game thread never pays for it in one go.
    void TestCollisionStatic()
    {
        Step &s = Begin("Collision view static geometry");
        Probe p(s);
        Module *view = modules::Find("Collision View");
        auto *on = view ? dynamic_cast<ctl::Checkbox *>(view->FindSetting("Show static geometry")) : nullptr;
        auto *other = view ? dynamic_cast<ctl::Checkbox *>(view->FindSetting("Static: other")) : nullptr;
        if (!view || !on || !other)
        {
            if (!ModLoaded("mirage-collision")) s.notes.push_back(
                "left out: mirage-collision isn't loaded (switched off in the mod manager?)");
            else p.Problem("the Collision View module or its static geometry settings were not found");
            End(s);
            return;
        }
        const bool enabledWas = view->Enabled(), onWas = on->Get(), otherWas = other->Get();
        OnRenderThread([&]
        {
            on->Set(true);
            other->Set(true);
            if (!view->Enabled()) view->SetEnabled(true);
        });

        json info;
        const bool read = WaitFor(30.0, [&]
        {
            info = CollisionShared("static");
            return !jc::value(info, "map", std::string()).empty() && !jc::value(info, "scanning", true) &&
                   jc::value(info, "meshes", 0) > 0;
        });
        WaitFor(5.0, [&]
        {
            info = CollisionShared("static");
            return jc::value(info, "vertices", 0) > 0;
        });
        WaitTicks(120); // The steady state: the level read, the drawing kept up to date
        info = CollisionShared("static");
        std::size_t found = 0, drawn = 0;
        std::string per;
        const json foundList = jc::value(info, "found", jc::new_array()), drawnList = jc::value(
            info, "drawn", jc::new_array());
        for (std::size_t c = 0; c < foundList.size() && c < drawnList.size(); ++c)
        {
            found += foundList[c].as<std::size_t>();
            drawn += drawnList[c].as<std::size_t>();
            per += std::string(per.empty() ? "" : ", ") + std::to_string(drawnList[c].as<std::size_t>()) + "/" +
                    std::to_string(foundList[c].as<std::size_t>());
        }
        const double tickMax = jc::value(info, "tick_max_ms", 0.0), tickAvg = jc::value(info, "tick_ms", 0.0);
        char note[240];
        std::snprintf(note, sizeof note,
                      "%s: %d meshes with simple collision, %zu placed; drawn/found per kind: %s",
                      jc::value(info, "map", std::string()).c_str(), jc::value(info, "meshes", 0), found,
                      per.c_str());
        s.notes.push_back(note);
        std::snprintf(note, sizeof note,
                      "%d k vertices built in %.1f ms (worker); game thread %.3f ms a tick on average, "
                      "slowest %.1f ms%s", jc::value(info, "vertices", 0) / 1000, jc::value(info, "build_ms", 0.0),
                      tickAvg, tickMax,
                      jc::value(info, "budget_hit", false) ? "; vertex limit hit" : "");
        s.notes.push_back(note);
        if (!read) p.Problem("the level was never read");
        else if (jc::value(info, "meshes", 0) == 0) p.Problem(
            "no mesh had simple collision we could read (only bounding boxes)");
        if (read && drawn == 0) p.Problem("nothing drawn near the player");
        if (tickMax > 4.0) p.Problem("a game thread tick took " + std::to_string(tickMax) + " ms");
        if (tickAvg > 0.5) p.Problem("the game thread spends " + std::to_string(tickAvg) + " ms a tick on it");

        OnRenderThread([&]
        {
            on->Set(onWas);
            other->Set(otherWas);
            view->SetEnabled(enabledWas);
        });
        WaitTicks(5);
        p.Check(1, true);
        End(s);
    }

    // Step 27's Kismet node editor (features/misc/kismet_editor.h), driven through the functions its window calls: the
    // Prologue's root sequence opened; an op added, a touch event linked to it and one of the event's links unlinked, all
    // live; saved into tests/mods/kismet-editor-test's Kismet layer, which applies them (the editor's own edits undone);
    // another op added and discarded; an undo of the last edit; a variable made and linked to a new op's slot, unlinked
    // and linked again, the op moved and a property of it set; a level op removed with its links and put back by an
    // undo; all of that saved too (varlink, set, remove in the layer); an event of the editor's fired with a breakpoint
    // on the op it leads to, which pauses the game until Continue; the layer file removed at the end puts it all back.
    void TestKismetEditor()
    {
        Step &s = Begin("Mirage Kismet editor");
        Probe p(s);
#if !MIRAGE_FEATURE_KISMET_EDITOR
        p.Problem("built without the Kismet Editor feature");
#else
        namespace ki = mirage::kismet;
        std::filesystem::path dir;
        for (const auto &m: mirage::mods::List())
            if (m.id == "kismet-editor-test" && m.loaded) dir = m.dir;
        if (dir.empty())
        {
            p.Problem("the kismet-editor-test mod isn't loaded");
            End(s);
            return;
        }
        const std::filesystem::path file = dir / "kismet" / "edge_p.toml";
        std::error_code ec;
        std::filesystem::remove(file, ec);
        if (!modules::Find("Kismet Editor")) p.Problem("the Kismet Editor module is missing");

        // The root sequence, opened
        std::string root;
        OnGameThread([&]
        {
            for (auto *q: ki::Sequences())
            {
                const auto info = ki::ReadSequence(q, false);
                if (info.parent.empty() && info.level == "Edge_p") root = info.path;
            }
        });
        bool opened = false;
        ki::Sequence graph;
        OnGameThread([&]
        {
            opened = kismet_editor::Open(root);
            graph = kismet_editor::Graph();
        });
        if (!opened || graph.ops.empty())
        {
            p.Problem("the Prologue's root sequence didn't open (" + root + ")");
            End(s);
            return;
        }
        int placed = 0;
        for (const auto &op: graph.ops) placed += op.x != 0 || op.y != 0;
        s.notes.push_back(fmt::format("{}: {} objects, {} with the designers' positions kept", root,
                                      graph.ops.size(), placed));

        // A touch event of this sequence with a link out, its name unique in Edge_p itself (how a layer can name it)
        std::map<std::string, int> names;
        OnGameThread([&]
        {
            for (auto *o: ki::LevelObjects()) if (ki::LevelOf(o) == "Edge_p") ++names[o->GetName()];
        });
        const ki::Op *event = nullptr;
        for (const auto &op: graph.ops)
            if (!event && op.cls == "SeqEvent_Touch" && names[op.name] == 1 && !op.outputs.empty() && !op.outputs[0]
                .links.empty()) event = &op;
        if (!event)
        {
            p.Problem("no touch event with a link in the root sequence");
            End(s);
            return;
        }
        const ki::Link old = event->outputs[0].links[0];
        const std::string eventPath = event->path;
        std::string logPath, why;
        std::vector<std::string> edits;
        bool linked = false, unlinked = false;
        OnGameThread([&]
        {
            logPath = kismet_editor::Add("SeqAct_Log", 0, 0, &why);
            linked = !logPath.empty() && kismet_editor::Link(eventPath, 0, logPath, 0, &why);
            unlinked = kismet_editor::Unlink(eventPath, 0, old.op, old.input, &why);
            graph = kismet_editor::Graph();
            edits = kismet_editor::Edits();
        });
        const auto targetsOf = [&](const ki::Sequence &g)
        {
            std::string t;
            for (const auto &op: g.ops)
                if (op.path == eventPath && !op.outputs.empty())
                    for (const auto &l: op.outputs[0].links) t += l.op + ";";
            return t;
        };
        const std::string live = targetsOf(graph);
        s.notes.push_back(fmt::format("live: {} edits ({})", edits.size(), edits.empty() ? "" : edits.front()));
        if (logPath.empty() || !linked || !unlinked) p.Problem("an edit failed: " + why);
        if (live.find(logPath) == std::string::npos || live.find(old.op + ";") != std::string::npos)
            p.Problem("the live graph doesn't show the edits: " + live);
        if (edits.size() != 3) p.Problem(fmt::format("{} edits listed, not 3", edits.size()));

        // Saved: the layer applies them, the editor's own are undone
        bool saved = false;
        OnGameThread([&]
        {
            saved = kismet_editor::Save("kismet-editor-test", &why);
            edits = kismet_editor::Edits();
        });
        if (!saved) p.Problem("Save failed: " + why);
        std::vector<mirage::kismet_layers::Entry> entries;
        const bool applied = WaitFor(10.0, [&]
        {
            entries.clear();
            OnGameThread([&]
            {
                for (auto &e: mirage::kismet_layers::List())
                    if (e.mod == "kismet-editor-test") entries.push_back(e);
            });
            return entries.size() == 3;
        });
        int problems = 0;
        for (const auto &e: entries) problems += !e.problem.empty();
        std::string after;
        OnGameThread([&]
        {
            kismet_editor::Open(root);
            after = targetsOf(kismet_editor::Graph());
        });
        s.notes.push_back(fmt::format("saved: the layer has {} entries, {} skipped; the event now leads to {}",
                                      entries.size(), problems, after));
        if (!applied || problems) p.Problem("the saved layer didn't apply its 3 entries");
        if (!edits.empty()) p.Problem("the editor still lists edits after saving");
        if (after.find("SeqAct_Log") == std::string::npos || after.find(old.op + ";") != std::string::npos)
            p.Problem("after saving, the event doesn't lead to a log op alone: " + after);

        // Discarded: an op added and taken back
        std::size_t before = 0, added = 0, discarded = 0;
        OnGameThread([&]
        {
            before = kismet_editor::Graph().ops.size();
            kismet_editor::Add("Engine.SeqAct_Log", 100, 100, &why);
            added = kismet_editor::Graph().ops.size();
            kismet_editor::Discard();
            discarded = kismet_editor::Graph().ops.size();
        });
        if (added != before + 1 || discarded != before) p.Problem(
            fmt::format("discard: {} ops, {} after adding, {} after discarding", before, added, discarded));

        const auto opOf = [](const ki::Sequence &g, const std::string &path) -> const ki::Op *
        {
            for (const auto &op: g.ops) if (op.path == path) return &op;
            return nullptr;
        };
        const auto inbound = [](const ki::Sequence &g, const std::string &path)
        {
            int n = 0;
            for (const auto &op: g.ops)
                for (const auto &out: op.outputs)
                    for (const auto &l: out.links) n += l.op == path;
            return n;
        };
        const auto tail = [](const std::string &path) { return path.substr(path.rfind('.') + 1); };

        // Undo: the last edit only
        std::size_t undone = 0;
        OnGameThread([&]
        {
            kismet_editor::Add("SeqAct_Log", 10, 10, &why);
            kismet_editor::Add("SeqAct_Log", 20, 20, &why);
            kismet_editor::UndoLast();
            undone = kismet_editor::Edits().size();
            kismet_editor::Discard();
        });
        if (undone != 1) p.Problem(fmt::format("undo: {} edits left of 2, not 1", undone));

        // Variable links, a property, a move: on a new log op and a new object variable
        std::string log2, var, slotDesc;
        int slot = -1;
        bool varLinked = false, varShown = false, varUnlinked = false, moved = false, setOk = false;
        std::string property, before2, after2;
        OnGameThread([&]
        {
            log2 = kismet_editor::Add("Engine.SeqAct_Log", 300, 300, &why);
            var = kismet_editor::Add("Engine.SeqVar_Object", 300, 450, &why);
            const ki::Sequence g = kismet_editor::Graph();
            if (const ki::Op *op = opOf(g, log2))
                for (int i = 0; i < static_cast<int>(op->variables.size()) && slot < 0; ++i)
                    if (kismet_editor::LinkVariable(log2, i, var, &why)) slot = i, slotDesc = op->variables[i].desc;
            varLinked = slot >= 0;
            const ki::Sequence linkedGraph = kismet_editor::Graph(); // Kept: opOf points into it
            if (varLinked)
                if (const ki::Op *op = opOf(linkedGraph, log2); op && slot < static_cast<int>(op->variables.size()))
                    for (const auto &v: op->variables[slot].variables) varShown |= v == var;
            varUnlinked = varLinked && kismet_editor::UnlinkVariable(log2, slot, var, &why) &&
                          kismet_editor::LinkVariable(log2, slot, var, &why);
            moved = kismet_editor::Move(log2, 333, 444, &why);
            const ki::Sequence movedGraph = kismet_editor::Graph();
            if (const ki::Op *op = opOf(movedGraph, log2)) moved &= op->x == 333 && op->y == 444;
            for (const auto &prop: kismet_editor::Properties(log2))
                if (prop.editable && prop.kind == "Bool" && prop.name != "bActive")
                {
                    property = prop.name;
                    before2 = prop.value;
                    break;
                }
            if (!property.empty())
            {
                setOk = kismet_editor::Set(log2, property, before2 == "true" ? "false" : "true", &why);
                for (const auto &prop: kismet_editor::Properties(log2)) if (prop.name == property) after2 = prop.value;
            }
        });
        s.notes.push_back(fmt::format("variables: {} linked to {}'s slot {} ({}); {} set {} -> {}", tail(var), tail(log2), slot,
                                      slotDesc, property, before2, after2));
        if (!varLinked || !varShown) p.Problem("a variable link wasn't made or isn't in the graph: " + why);
        if (!varUnlinked) p.Problem("a variable link didn't unlink and link again: " + why);
        if (!moved) p.Problem("a move didn't take: " + why);
        if (property.empty() || !setOk || after2 == before2) p.Problem("a property set didn't take: " + why);

        // A level op removed with its links, then put back by an undo
        int linksBefore = 0, linksGone = -1, linksBack = -1;
        bool gone = false, back2 = false;
        std::string removed;
        OnGameThread([&]
        {
            const ki::Sequence g = kismet_editor::Graph();
            for (const auto &op: g.ops)
                if (removed.empty() && op.kind == ki::Op::Kind::Action && inbound(g, op.path) > 0 && names[op.name] == 1)
                    removed = op.path;
            linksBefore = inbound(g, removed);
            if (kismet_editor::Remove(removed, &why))
            {
                const ki::Sequence after = kismet_editor::Graph();
                gone = !opOf(after, removed);
                linksGone = inbound(after, removed);
            }
            kismet_editor::UndoLast();
            const ki::Sequence again = kismet_editor::Graph();
            back2 = opOf(again, removed) != nullptr;
            linksBack = inbound(again, removed);
        });
        s.notes.push_back(fmt::format("remove: {} ({} links in) removed and put back with {}", tail(removed), linksBefore, linksBack));
        if (removed.empty() || !gone || linksGone != 0) p.Problem("a level op wasn't removed: " + why);
        if (!back2 || linksBack != linksBefore) p.Problem("undoing a removal didn't put the op and its links back");

        // Saved with the new kinds: variable links, sets, a removal
        std::size_t pending = 0;
        OnGameThread([&]
        {
            kismet_editor::Remove(removed, &why);
            pending = kismet_editor::Edits().size();
            saved = kismet_editor::Save("kismet-editor-test", &why);
        });
        const std::size_t expect = 3 + pending; // The first save's 3, then these
        const bool applied2 = WaitFor(10.0, [&]
        {
            entries.clear();
            OnGameThread([&]
            {
                for (auto &e: mirage::kismet_layers::List())
                    if (e.mod == "kismet-editor-test") entries.push_back(e);
            });
            return entries.size() == expect;
        });
        problems = 0;
        std::string skipped;
        for (const auto &e: entries)
            if (!e.problem.empty()) ++problems, skipped += e.what + ": " + e.problem + "; ";
        bool removedByLayer = false;
        OnGameThread([&]
        {
            kismet_editor::Open(root);
            removedByLayer = !opOf(kismet_editor::Graph(), removed);
        });
        s.notes.push_back(fmt::format("second save: {} edits, the layer has {} entries, {} skipped", pending, entries.size(), problems));
        if (!saved || !applied2 || problems) p.Problem("the second save didn't apply: " + why + " " + skipped);
        if (!removedByLayer) p.Problem("the layer didn't remove " + removed);

        // Debugging: an event of the editor's fired, a breakpoint on the op it leads to pauses the game, Continue resumes
        std::string remote, logged;
        bool fired = false;
        Module *editor = modules::Find("Kismet Editor");
        bool editorWas = false;
        OnRenderThread([&]      // Breakpoints are checked by the module's tick, which runs only while it's enabled
        {
            editorWas = editor && editor->Enabled();
            if (editor && !editorWas) editor->SetEnabled(true);
        });
        OnGameThread([&]
        {
            remote = kismet_editor::Add("Engine.SeqEvent_RemoteEvent", 600, 300, &why);
            logged = kismet_editor::Add("Engine.SeqAct_Log", 800, 300, &why);
            kismet_editor::Link(remote, 0, logged, 0, &why);
            kismet_editor::Break(logged, true);
            fired = kismet_editor::Fire(remote, "", &why);
        });
        std::string broke;
        const bool paused = fired && WaitFor(5.0, [&]
        {
            OnGameThread([&] { broke = kismet_editor::BrokeAt(); });
            return broke == logged;
        });
        bool worldPaused = false, resumed = false;
        OnGameThread([&]
        {
            auto *pawn = game::Pawn();
            worldPaused = pawn && pawn->WorldInfo && pawn->WorldInfo->Pauser;
            resumed = kismet_editor::Continue() && kismet_editor::BrokeAt().empty();
        });
        const bool unpaused = WaitFor(3.0, [&]
        {
            bool still = true;
            OnGameThread([&]
            {
                auto *pawn = game::Pawn();
                still = pawn && pawn->WorldInfo && pawn->WorldInfo->Pauser;
            });
            return !still;
        });
        OnGameThread([&]
        {
            kismet_editor::Break(logged, false);
            kismet_editor::Discard();
        });
        OnRenderThread([&] { if (editor && !editorWas) editor->SetEnabled(false); });
        s.notes.push_back(fmt::format("debugger: fired {}, broke at {}, world paused {}, resumed {}", tail(remote), tail(broke),
                                      worldPaused, unpaused));
        if (!fired) p.Problem("the event didn't fire: " + why);
        if (!paused) p.Problem("the breakpoint didn't stop at the log op");
        if (!worldPaused) p.Problem("the breakpoint didn't pause the game");
        if (!resumed || !unpaused) p.Problem("Continue didn't resume the game");

        // The layer file removed: the graph as the level has it
        std::filesystem::remove(file, ec);
        std::string restored;
        const bool back = WaitFor(10.0, [&]
        {
            OnGameThread([&]
            {
                kismet_editor::Open(root);
                restored = targetsOf(kismet_editor::Graph());
            });
            return restored.find(old.op + ";") != std::string::npos && restored.find("SeqAct_Log") ==
                   std::string::npos;
        });
        if (!back) p.Problem("removing the layer didn't put the event's link back: " + restored);
        bool returned = false;
        OnGameThread([&] { returned = !removed.empty() && opOf(kismet_editor::Graph(), removed) != nullptr; });
        if (!returned) p.Problem("removing the layer didn't put " + removed + " back");
        OnGameThread([&] { kismet_editor::Open(""); });
#endif
        End(s);
    }

    // Step 27's script editor (features/misc/script_editor.h), on profile-lua's main.lua: listed and opened; an edit saved
    // reloads the mod (Lua mods hot reload); a broken line saved makes the load fail with the error marked on that line;
    // the original saved back loads it again.
    void TestScriptEditor()
    {
        Step &s = Begin("Mirage script editor");
        Probe p(s);
#if !MIRAGE_FEATURE_SCRIPT_EDITOR
        p.Problem("built without the Script Editor feature");
#else
        const auto info = []
        {
            for (const auto &m: mirage::mods::List())
                if (m.id == "profile-lua") return m;
            return mirage::mods::Info{};
        };
        // The editor's functions run on the render thread (it lays text out with ImGui's fonts)
        std::vector<std::string> files;
        bool opened = false;
        std::string original;
        OnRenderThread([&]
        {
            files = script_editor::Files("profile-lua");
            opened = script_editor::Open("profile-lua", "main.lua");
            original = script_editor::Text();
        });
        if (std::find(files.begin(), files.end(), "main.lua") == files.end() || !opened)
        {
            p.Problem("profile-lua's main.lua isn't listed or doesn't open");
            End(s);
            return;
        }
        if (original.find("mirage.on(\"tick\"") == std::string::npos) p.Problem(
            "the opened text isn't profile-lua's main.lua");
        // Its font (JetBrains Mono Nerd Font, a resource of the DLL) and the menu's icons (Font Awesome) were loaded
        if (!font::g_editor) p.Problem(
            "the script editor's font (JetBrains Mono Nerd Font, resource 901) wasn't loaded");
        if (!font::Icons()) p.Problem("the icon font (Font Awesome) wasn't merged into the menu font");
        const int reloads = info().reloads;

        bool saved = false;
        OnRenderThread([&]
        {
            script_editor::SetText(original + "\n-- edited in the game by the self-test\n");
            saved = script_editor::Save();
        });
        if (!saved) p.Problem("saving failed");
        if (!WaitFor(15.0, [&]
        {
            const auto m = info();
            return m.reloads > reloads && m.loaded;
        }))
            p.Problem("saving an edit didn't reload the mod");

        OnRenderThread([&]
        {
            script_editor::SetText("local broken = = 1\n" + original);
            script_editor::Save();
        });
        int line = 0;
        if (!WaitFor(15.0, [&]
        {
            line = script_editor::ErrorLine();
            return line > 0;
        }))
            p.Problem("a broken file didn't fail to load with its line marked (problem: " + info().problem + ")");
        else s.notes.push_back(fmt::format("broken: error marked on line {} ({})", line, info().problem));
        if (line != 0 && line != 1) p.Problem(fmt::format("the error is marked on line {}, not 1", line));

        OnRenderThread([&]
        {
            script_editor::SetText(original);
            script_editor::Save();
        });
        if (!WaitFor(15.0, [&] { return info().loaded && script_editor::ErrorLine() == 0; }))
            p.Problem("the original saved back didn't load again: " + info().problem);
        s.notes.push_back(fmt::format("profile-lua reloaded {} times by the step", info().reloads - reloads));
#endif
        End(s);
    }

    // Step 27's Level Editor (features/misc/level_editor/level_editor.h), the level editor's first feature, through the functions its
    // window calls, on profile-lua's layer for the current level (it has none): an actor added at the view and saved
    // spawns; moved, its actor follows at once and the move is in the file once saved; deleted and saved, it is gone. The
    // layer file is removed after.
    void TestLevelEditor()
    {
        Step &s = Begin("Mirage level editor");
        Probe p(s);
#if !MIRAGE_FEATURE_LEVEL_EDITOR
        p.Problem("built without the Level Editor feature");
#else
        namespace fs = std::filesystem;
        WaitPlayerReady(10.0);
        std::string error, map;
        bool opened = false;
        int added = -1;
        OnGameThread([&]
        {
            map = mirage::layers::CurrentMap();
            opened = level_editor::Open("profile-lua", &error);
            added = opened ? level_editor::Add("Engine.DynamicSMActor_Spawnable") : -1;
        });
        fs::path file;
        for (const auto &m: mirage::mods::List())
            if (m.id == "profile-lua") file = m.dir / "levels" / (map + ".toml");
        if (!opened || added != 0 || map.empty() || file.empty())
        {
            p.Problem(fmt::format("couldn't open profile-lua's layer (map '{}', added at {}): {}", map, added,
                                  error));
            End(s);
            return;
        }
        const auto live = []
        {
            bool there = false;
            OnGameThread([&] { there = level_editor::Live(0) != nullptr; });
            return there;
        };
        bool saved = false;
        OnGameThread([&] { saved = level_editor::Save(&error); });
        const bool spawned = saved && WaitFor(3.0, live);
        s.notes.push_back(fmt::format("added {} at the view: {}", level_editor::Actors()[0].name,
                                      spawned ? "spawned" : "not spawned " + error));
        if (!spawned) p.Problem("the added actor didn't spawn after saving: " + error);

        // Picked where it shows on screen (the game's camera, a 1280x720 view: the game may run minimized, and the
        // projection is the same for any size), then dragged 100 units along X by the gizmo's function: the actor follows
        MirageCamera followed{};
        followed.size = sizeof followed;
        mirage::mods::world::CameraGet(&followed); // Starts the camera being followed (valid from the next tick)
        WaitTicks(2);
        const ImVec2 screen{1280.f, 720.f};
        float sx = 0.f, sy = 0.f;
        const bool onScreen = level_editor::Project(game::GetCamera(), level_editor::Actors()[0].location, screen.x,
                                                    screen.y, sx, sy);
        int picked = -1;
        float x0 = 0.f, x1 = 0.f;
        OnGameThread([&]
        {
            picked = level_editor::Pick(sx, sy, screen.x, screen.y);
            if (auto *a = level_editor::Live(0)) x0 = a->Location.X;
            level_editor::Drag(0, level_editor::Actors()[0].location[0] + 100.f);
            if (auto *a = level_editor::Live(0)) x1 = a->Location.X;
        });
        s.notes.push_back(fmt::format(
            "picked at ({:.0f}, {:.0f}) of {:.0f}x{:.0f}: entry {}; dragged 100 along X: moved {:.1f}", sx, sy,
            screen.x, screen.y, picked, x1 - x0));
        if (!onScreen || picked != 0) p.Problem("clicking where the actor shows didn't pick it");
        if (std::abs(x1 - x0 - 100.f) > 1.f) p.Problem("the gizmo's drag didn't move the actor 100 units");

        // Moved: the spawned actor follows at once; saved, the file has the new place
        mirage::layers::EditActor moved = level_editor::Actors()[0];
        moved.location[0] += 200.f;
        Classes::FVector before{}, after{};
        OnGameThread([&]
        {
            if (auto *a = level_editor::Live(0)) before = a->Location;
            level_editor::Set(0, moved);
            if (auto *a = level_editor::Live(0)) after = a->Location;
        });
        s.notes.push_back(fmt::format("moved 200 units: the actor moved {:.1f}, unsaved: {}", after.X - before.X,
                                      level_editor::Dirty()));
        if (std::abs(after.X - before.X - 200.f) > 1.f) p.Problem(
            fmt::format("the actor didn't follow the move ({:.1f} units)", after.X - before.X));
        std::vector<mirage::layers::EditActor> back;
        OnGameThread([&]
        {
            saved = level_editor::Save(&error);
            mirage::layers::Read("profile-lua", back);
        });
        if (!saved || back.size() != 1 || std::abs(back[0].location[0] - moved.location[0]) > 0.5f)
            p.Problem(fmt::format("the move wasn't saved ({} entries in the file) {}", back.size(), error));

        // The scene graph (level_editor/scene.h): a second entry put under the first; both ids and the parent survive
        // a save, the file it replaced is kept as .bak, and deleting the parent lifts the child to the top level
        std::string parentId, childParent, lifted = "(not checked)";
        int reparented = 0;
        OnGameThread([&]
        {
            if (level_editor::Add("Engine.DynamicSMActor_Spawnable") == 1) reparented = level_editor::SetParent({1}, 0);
            if (const auto all = level_editor::Actors(); all.size() == 2) parentId = all[0].id, childParent = all[1].parent;
            saved = level_editor::Save(&error);
            mirage::layers::Read("profile-lua", back);
        });
        fs::path backup = file;
        backup += ".bak";
        const bool persisted = back.size() == 2 && back[0].id == parentId && back[1].parent == parentId;
        s.notes.push_back(fmt::format("child put under parent: {} moved, id {}, saved and read back: {}, backup kept: {}",
                                      reparented, parentId, persisted, fs::is_regular_file(backup)));
        if (reparented != 1 || !level_editor::scene::IsId(parentId) || childParent != parentId)
            p.Problem("putting an entry under another didn't set its parent to the other's id");
        if (!saved || !persisted) p.Problem("the ids and the parent weren't saved in the layer " + error);
        if (!fs::is_regular_file(backup)) p.Problem("saving over the layer didn't keep the old file as .bak");
        OnGameThread([&]
        {
            level_editor::Remove(0);
            if (const auto all = level_editor::Actors(); all.size() == 1) lifted = all[0].parent;
        });
        if (!lifted.empty()) p.Problem("deleting the parent didn't lift its child to the top level (parent '" + lifted + "')");

        // The editor camera (level_editor/camera.h): the game's view moves to where it is put (500 up, turned a quarter
        // to the left) and goes back to Faith's when it stops
        {
            const rmath::Camera start = game::GetCamera();
            level_editor::camera::View put;
            const bool started = level_editor::camera::Start(&error);
            if (started) {
                put = level_editor::camera::Get();
                put.location[2] += 500.f;
                put.yaw = (put.yaw + 16384) & 0xFFFF;
                level_editor::camera::Set(put);
            }
            WaitTicks(3);
            const rmath::Camera flown = game::GetCamera();
            level_editor::camera::Stop();
            WaitTicks(3);
            const rmath::Camera back = game::GetCamera();
            const float rise = flown.pos.z - start.pos.z;
            const float home = std::hypot(back.pos.x - start.pos.x, back.pos.y - start.pos.y, back.pos.z - start.pos.z);
            s.notes.push_back(fmt::format("editor camera: put 500 up, the view rose {:.1f} (yaw {} of {}); stopped, {:.1f} from Faith's view",
                                          rise, flown.yaw & 0xFFFF, put.yaw, home));
            if (!started) p.Problem("the editor camera didn't start: " + error);
            else if (std::abs(rise - 500.f) > 1.f || (flown.yaw & 0xFFFF) != put.yaw)
                p.Problem("the game's view didn't follow the editor camera");
            if (home > 50.f) p.Problem("stopping the editor camera didn't give the view back to Faith");
        }

        // Deleted: gone once saved
        OnGameThread([&]
        {
            level_editor::Remove(0);
            saved = level_editor::Save(&error);
        });
        const bool gone = saved && WaitFor(3.0, [&]
        {
            bool there = true;
            OnGameThread([&] { there = mirage::layers::Find("profile-lua", moved.name) != nullptr; });
            return !there;
        });
        s.notes.push_back(fmt::format("deleted: {}", gone ? "gone" : "still there"));
        if (!gone) p.Problem("the deleted actor is still in the level: " + error);
        std::error_code ec;
        fs::remove(file, ec);
        fs::remove(backup, ec);
        fs::remove(file.parent_path(), ec); // Only if empty
#endif
        End(s);
    }

#if MIRAGE_FEATURE_OBJECT_INSPECTOR
    void TestObjectInspector()
    {
        Step &s = Begin("Mirage inspector");
        Probe p(s);
        if (const std::string why = WaitPlayerReady(10.0); why.empty())
        {
            std::string failure;
            OnGameThread([&] { failure = mirage::inspector::SelfTest(); });
            if (!failure.empty()) p.Problem(failure);
            else p.Check(1, true);
        } else
        {
            p.Problem(why);
        }
        End(s);
    }
#endif
} // namespace selftest::detail
#endif
