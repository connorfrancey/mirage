#include "selftest/harness.h"

#if MIRAGE_GAME
#include "core/clock.h"
#include "game/object_cache.h"
#include "game/object_query.h"
#include "game/uobject.h"
#include "paths.h"
#include "runtime/engine/reflect.h"
#include "runtime/kismet/kismet.h"
#include "runtime/kismet/kismet_layers.h"
#include "runtime/kismet/kismet_trace.h"
#include "runtime/mods/mod_game.h"
#include "runtime/mods/mods.h"
#include "util/float_util.h"
#include "util/glz_compat.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace selftest::detail
{
    using jc::json;
    namespace
    {
        std::string KismetEditShared(const char *key)
        {
            char v[512]{};
            mirage::mods::game_api::ShareGet("kismet-edit", key, v, sizeof v);
            return v;
        }

        // The graph's structure as text (each sequence's ops and every link, sorted): what an edit changes and a revert puts back
        std::string KismetGraph(const std::vector<mirage::kismet::Sequence> &seqs)
        {
            std::vector<std::string> lines;
            for (const auto &q: seqs)
                for (const auto &op: q.ops)
                {
                    lines.push_back(q.path + " has " + op.path + " (" + op.cls + ")");
                    for (std::size_t o = 0; o < op.outputs.size(); ++o)
                        for (const auto &l: op.outputs[o].links)
                            lines.push_back(fmt::format("{}[{}] -> {}[{}]", op.path, o, l.op, l.input));
                }
            std::sort(lines.begin(), lines.end());
            std::string out;
            for (const auto &l: lines) out += l + "\n";
            return out;
        }

        // Where `event`'s Touched output leads now ("" if nowhere; "+" between several)
        std::string KismetTouchedTargets(const std::vector<mirage::kismet::Sequence> &seqs, const std::string &event,
                                         std::string *cls)
        {
            std::map<std::string, std::string> classes;
            for (const auto &q: seqs)
                for (const auto &op: q.ops) classes[op.path] = op.cls;
            for (const auto &q: seqs)
                for (const auto &op: q.ops)
                    if (op.path == event && !op.outputs.empty())
                    {
                        std::string out;
                        for (const auto &l: op.outputs[0].links)
                        {
                            out += (out.empty() ? "" : "+") + l.op;
                            if (cls) *cls = classes[l.op];
                        }
                        return out;
                    }
            return {};
        }

        int KismetCount(const std::vector<mirage::kismet::Sequence> &seqs, const std::string &cls)
        {
            int n = 0;
            for (const auto &q: seqs)
                for (const auto &op: q.ops) n += op.cls == cls;
            return n;
        }
    } // namespace

    // Step 5 of the next ten steps (the plan's step 18), the read side and its investigation: the loaded level's Kismet as
    // the engine holds it (runtime/kismet/kismet.h). Every link leads to an op the read found; the read is timed (the target is
    // under 20 ms for a level's whole graph); what cooking kept (the editor's titles) and whether a checkpoint restart keeps
    // the same sequence objects (it decides whether a runtime edit survives one) are noted.
    void TestKismetRead()
    {
        Step &s = Begin("Mirage Kismet (read)");
        Probe p(s);
        namespace ki = mirage::kismet;
        std::vector<ki::Sequence> seqs;
        double ms = 0.0;
        OnGameThread([&]
        {
            const auto start = clk::Now();
            seqs = ki::Read();
            ms = clk::Seconds(clk::Now() - start) * 1000.0;
        }, 10.0);
        if (seqs.empty())
        {
            p.Problem("no sequence was read in the loaded level");
            End(s);
            return;
        }
        std::set<std::string> ops;
        int kinds[6] = {}, links = 0, titled = 0, touch = 0, roots = 0;
        for (const auto &q: seqs)
        {
            roots += q.parent.empty();
            for (const auto &op: q.ops)
            {
                ops.insert(op.path);
                ++kinds[static_cast<int>(op.kind)];
                titled += !op.title.empty();
                touch += op.cls == "SeqEvent_Touch";
                for (const auto &o: op.outputs) links += static_cast<int>(o.links.size());
            }
        }
        int dangling = 0;
        std::string firstDangling;
        for (const auto &q: seqs)
            for (const auto &op: q.ops)
                for (const auto &o: op.outputs)
                    for (const auto &l: o.links)
                        if (!ops.count(l.op))
                        {
                            if (!dangling++) firstDangling = op.path + " -> " + l.op;
                        }
        if (dangling) p.Problem(fmt::format("{} link(s) lead to ops the read didn't find (the first: {})", dangling,
                                            firstDangling));
        s.notes.push_back(fmt::format(
            "{} sequence(s) ({} root) in {:.2f} ms: {} events, {} actions, {} conditions, {} variables, "
            "{} nested sequences; {} output links; {} of {} objects keep the editor's title; {} touch events",
            seqs.size(), roots, ms, kinds[0], kinds[1], kinds[2], kinds[3], kinds[4], links, titled,
            ops.size(), touch));
#ifdef NDEBUG
        constexpr double kReadBudgetMs = 20.0; // The plan's target, for a release build
#else
        constexpr double kReadBudgetMs = 200.0; // Debug runs everything several times slower
#endif
        if (ms > kReadBudgetMs) p.Problem(fmt::format("reading the graph took {:.1f} ms (budget {:.0f})", ms,
                                                      kReadBudgetMs));
        for (const auto &q: seqs)
            for (const auto &op: q.ops)
                if (op.cls == "SeqEvent_Touch" && !op.outputs.empty() && !op.outputs[0].links.empty())
                {
                    s.notes.push_back(
                        "e.g. " + op.name + " (originator " + op.originator + ") -> " + op.outputs[0].links[0].op);
                    goto sampled;
                }
    sampled:
        // The package file read offline (UnrealLib, on this thread): the same ops and the same links as the engine holds
        {
            const auto start = clk::Now();
            std::string why;
            const std::vector<ki::Op> file = ki::ReadPackage("Edge_p", &why);
            const double fileSeconds = clk::SecondsSince(start);
            const auto lower = [](std::string x)
            {
                std::transform(x.begin(), x.end(), x.begin(), [](unsigned char c)
                {
                    return static_cast<char>(std::tolower(c));
                });
                return x;
            };
            const auto linksOf = [&](const ki::Op &op)
            {
                std::vector<std::string> v;
                for (std::size_t o = 0; o < op.outputs.size(); ++o)
                    for (const auto &l: op.outputs[o].links) v.push_back(
                        fmt::format("{}>{}[{}]", o, lower(l.op), l.input));
                std::sort(v.begin(), v.end());
                return v;
            };
            // Edge_p's own objects in memory: its sequences (the root one is no other's op) and their ops, without the
            // streamed sublevels' root sequences, which the engine nests into the level's root at load
            std::map<std::string, const ki::Op *> inMemory;
            std::vector<ki::Op> rootOps;
            rootOps.reserve(seqs.size());
            int nestedAtLoad = 0;
            for (const auto &q: seqs)
                if (q.level == "Edge_p")
                {
                    if (q.parent.empty())
                    {
                        ki::Op root;
                        root.path = q.path;
                        root.cls = "Sequence";
                        rootOps.push_back(std::move(root));
                        inMemory[lower(q.path)] = &rootOps.back();
                    }
                    for (const auto &op: q.ops)
                    {
                        if (!lower(op.path).starts_with("edge_p."))
                        {
                            ++nestedAtLoad;
                            continue;
                        }
                        inMemory[lower(op.path)] = &op;
                    }
                }
            int same = 0, onlyFile = 0, linksDiffer = 0, fileLinks = 0;
            std::string firstMissing, firstDiff;
            std::set<std::string> seen;
            for (const auto &op: file)
            {
                const std::string key = lower(op.path);
                seen.insert(key);
                const auto l = linksOf(op);
                fileLinks += static_cast<int>(l.size());
                const auto it = inMemory.find(key);
                if (it == inMemory.end())
                {
                    if (!onlyFile++) firstMissing = op.path;
                    spdlog::info("Self-test: Kismet only in the package file: {} ({})", op.path, op.cls);
                    continue;
                }
                ++same;
                if (linksOf(*it->second) != l && !linksDiffer++) firstDiff = op.path;
            }
            // Ops a mod's Kismet layer added at load (mission-test's) are the engine's graph but not the file's: by the object
            // names its applied "op <name> (<class>) = <object>" entries give
            std::set<std::string> layerOps;
            OnGameThread([&]
            {
                for (const auto &e: mirage::kismet_layers::List())
                    if (const auto at = e.what.rfind(" = ");
                        e.problem.empty() && e.what.starts_with("op ") && at != std::string::npos)
                        layerOps.insert(lower(e.what.substr(at + 3)));
            });
            int onlyMemory = 0, fromLayers = 0;
            for (const auto &[key, op]: inMemory)
                if (!seen.count(key) && layerOps.count(key.substr(key.rfind('.') + 1))) ++fromLayers;
                else if (!seen.count(key))
                {
                    ++onlyMemory;
                    spdlog::info("Self-test: Kismet only in memory: {} ({})", op->path, op->cls);
                }
            s.notes.push_back(fmt::format(
                "the package file (UnrealLib, {:.1f} s): {} objects, {} links; {} the same in memory, "
                "{} only in the file{}, {} only in memory (and {} from mods' Kismet layers), {} with other "
                "links{}", fileSeconds, file.size(), fileLinks, same, onlyFile,
                onlyFile ? " (" + firstMissing + ")" : "", onlyMemory, fromLayers, linksDiffer,
                linksDiffer ? " (" + firstDiff + ")" : ""));
            s.notes.push_back(fmt::format(
                "{} streamed sublevels' root sequences are nested in the level's root at load", nestedAtLoad));
            if (file.empty()) p.Problem("UnrealLib read nothing from Edge_p: " + why);
            else if (onlyFile || onlyMemory || linksDiffer) p.Problem(
                "the package file and the engine's graph differ");
        }
        // A checkpoint restart: the same sequence objects (an edit survives it) or new ones (an edit is applied again)?
        const auto rootOf = [](const std::vector<ki::Sequence> &v)
        {
            for (const auto &q: v)
                if (q.parent.empty()) return q.path + " " + std::to_string(q.ops.size());
            return std::string();
        };
        const std::string before = rootOf(seqs);
        void *rootBefore = nullptr;
        OnGameThread([&]
        {
            rootBefore = game::FindObject<Classes::UObject>(("Sequence " + seqs.front().path).c_str());
        });
        if (!RestartAndWait()) p.Problem("no new player came after the checkpoint restart");
        std::vector<ki::Sequence> again;
        void *rootAfter = nullptr;
        OnGameThread([&]
        {
            again = ki::Read();
            rootAfter = game::FindObject<Classes::UObject>(("Sequence " + seqs.front().path).c_str());
        });
        if (!rootBefore) p.Problem("the root sequence wasn't found by its name (object_find) before the restart");
        s.notes.push_back(fmt::format(
            "after a checkpoint restart: {} sequence(s), root \"{}\" -> \"{}\", the same object: {}",
            again.size(), before, rootOf(again), rootBefore && rootBefore == rootAfter ? "yes" : "no"));
        p.Check(1, true);
        End(s);
    }

    void TestKismetEdit()
    {
        Step &s = Begin("Mirage Kismet (edit)");
        Probe p(s);
        namespace ki = mirage::kismet;
        Module *m = modules::Find("Kismet edit (Lua)");
        if (!m)
        {
            p.Problem("the Kismet edit (Lua) module is missing (tests/mods/kismet-edit)");
            End(s);
            return;
        }
        const auto read = []
        {
            std::vector<ki::Sequence> v;
            OnGameThread([&] { v = ki::Read(); }, 10.0);
            return v;
        };
        // A player to walk in (frozen is fine: after the read step's checkpoint restart the Prologue holds it a while)
        WaitFor(15.0, []
        {
            bool there = false;
            OnGameThread([&] { there = game::Pawn() && !game::IsLoading(); }, 1.0);
            return there;
        });
        const std::string original = KismetGraph(read());
        const auto firstDifference = [&](const std::string &now)
        {
            std::istringstream a(original), b(now);
            std::string x, y;
            while (true)
            {
                const bool ha = static_cast<bool>(std::getline(a, x)), hb = static_cast<bool>(std::getline(b, y));
                if (!ha && !hb) return std::string();
                if (x != y || ha != hb) return "was \"" + (ha ? x : "") + "\", now \"" + (hb ? y : "") + "\"";
            }
        };
        const auto finish = [&]
        {
            OnRenderThread([m] { m->SetEnabled(false); });
            WaitTicks(5);
            End(s);
        };

        OnRenderThread([m] { m->SetEnabled(true); });
        WaitFor(20.0, [] { return !KismetEditShared("applied").empty() || !KismetEditShared("problem").empty(); });
        if (const std::string why = KismetEditShared("problem");
            !why.empty() || KismetEditShared("applied").empty())
        {
            p.Problem("the mod didn't edit the graph: " + (why.empty() ? std::string("it never said so") : why));
            finish();
            return;
        }
        const std::string event = KismetEditShared("event");
        std::string cls;
        const std::string ping = KismetTouchedTargets(read(), event, &cls);
        s.notes.push_back(fmt::format("{}: {} link(s) out removed, Touched -> {} ({})", event,
                                      KismetEditShared("unlinked"), ping, cls));
        if (ping.empty() || ping.find('+') != std::string::npos || cls != "MirageSeqAct_Ping")
        {
            p.Problem("the event's Touched doesn't lead to one MirageSeqAct_Ping op");
            finish();
            return;
        }

        // Walking in: the player put at the event's trigger, nudged until it touches
        // (Out of it first: a player already inside the trigger, at a checkpoint in it, gets no new touch moving into it)
        int triggerCount = 0;
        Classes::FVector home{}, target{};
        std::string state = "no event, trigger or player";
        OnGameThread([&]
        {
            auto *ev = game::FindObject<Classes::USequenceEvent>(("SeqEvent_Touch " + event).c_str());
            auto *pawn = game::Pawn();
            if (!ev || !ev->Originator || !pawn)
            {
                state = fmt::format("event {}, its trigger {}, the player {}", ev ? "found" : "not found",
                                    ev && ev->Originator ? "found" : "not found", pawn ? "found" : "not found");
                return;
            }
            triggerCount = ev->TriggerCount;
            home = pawn->Location;
            target = ev->Originator->Location;
            Classes::FVector above = target;
            above.Z += 600.f;
            const bool out = pawn->SetLocation(above);
            state = fmt::format("{} ({}), enabled {}, fired {}/{}, retrigger delay {:.1f}, lifted out: {}",
                                ev->Originator->GetName(),
                                ev->Originator->Class->GetName(), ev->bEnabled ? 1 : 0, ev->TriggerCount,
                                ev->MaxTriggerCount,
                                ev->ReTriggerDelay, out ? "yes" : "no");
        });
        WaitTicks(2);
        OnGameThread([&]
        {
            auto *pawn = game::Pawn();
            if (!pawn) return;
            const bool in = pawn->SetLocation(target);
            const float dx = pawn->Location.X - target.X, dy = pawn->Location.Y - target.Y, dz =
                    pawn->Location.Z - target.Z;
            state += fmt::format(", put in: {} ({:.0f} units from its center)", in ? "yes" : "no",
                                 std::sqrt(dx * dx + dy * dy + dz * dz));
        });
        s.notes.push_back("the trigger: " + state);
        int pings = 0;
        const clk::Ticks walkStart = clk::Now();
        for (int i = 0; pings == 0 && clk::SecondsSince(walkStart) < 6.0; ++i)
        {
            WaitTicks(1);
            pings = static_cast<int>(util::ParseFloatOr(KismetEditShared("pings").c_str(), 0.f));
            if (pings == 0 && i % 4 == 3)
                OnGameThread([&]
                {
                    if (auto *pawn = game::Pawn())
                    {
                        Classes::FVector at = pawn->Location;
                        at.Z += (i % 8 == 3) ? -1.f : 1.f;
                        pawn->SetLocation(at);
                    }
                });
        }
        int opPings = -1, activations = -1, fired = -1;
        OnGameThread([&]
        {
            if (auto *op = game::FindObject<Classes::UObject>(("MirageSeqAct_Ping " + ping).c_str()))
            {
                opPings = mirage::reflect::GetInt(mirage::reflect::Resolve(op->Class, op, "Pings"));
                activations = static_cast<Classes::USequenceOp *>(op)->ActivateCount;
            }
            if (auto *ev = game::FindObject<Classes::USequenceEvent>(("SeqEvent_Touch " + event).c_str()))
                fired = ev->TriggerCount - triggerCount;
            // The event as it was: walking in again must fire it (the reloaded mod picks the same one)
            if (auto *ev = game::FindObject<Classes::USequenceEvent>(("SeqEvent_Touch " + event).c_str()))
                ev->TriggerCount = triggerCount;
            if (auto *pawn = game::Pawn()) pawn->SetLocation(home);
        });
        s.notes.push_back(fmt::format(
            "walking in: the event fired {} time(s), the op activated {} time(s), the Lua Activated ran {} "
            "time(s), the op's Pings is {}", fired, activations, pings, opPings));
        if (pings == 0) p.Problem("walking into the trigger didn't run the mod's Activated");
        else if (opPings != pings) p.Problem(
            fmt::format("the op's Pings is {}, the mod counted {}", opPings, pings));

        // A checkpoint restart: the same sequence objects, so the edit stays
        if (!RestartAndWait()) p.Problem("no new player came after the checkpoint restart");
        const std::string afterRestart = KismetTouchedTargets(read(), event, nullptr);
        s.notes.push_back("after a checkpoint restart, Touched -> " + afterRestart);
        if (afterRestart != ping) p.Problem("a checkpoint restart lost the edit (Touched -> " + afterRestart + ")");

        // A hot reload: the unload puts the graph back, the reloaded mod edits it again with a new op
        std::string reload = "not run";
        OnGameThread([&] { reload = mirage::mods::Reload("kismet-edit"); }, 10.0);
        if (!reload.empty()) p.Problem("the hot reload failed: " + reload);
        std::string again, againCls;
        int pingOps = 0;
        WaitFor(20.0, [&]
        {
            const auto now = read();
            again = KismetTouchedTargets(now, event, &againCls);
            pingOps = KismetCount(now, "MirageSeqAct_Ping");
            return !again.empty() && again != ping && againCls == "MirageSeqAct_Ping";
        });
        s.notes.push_back(fmt::format("after a hot reload, Touched -> {} ({} Ping op(s) in the level)", again,
                                      pingOps));
        if (again == ping || againCls != "MirageSeqAct_Ping") p.Problem(
            "the reloaded mod's edit isn't there (Touched -> " + again + ")");
        if (pingOps != 1) p.Problem(fmt::format(
            "{} Ping ops in the level after the reload: the unload didn't take the old one out", pingOps));

        // Off: mirage.revert() puts everything back
        OnRenderThread([m] { m->SetEnabled(false); });
        std::string diff;
        WaitFor(10.0, [&]
        {
            diff = firstDifference(KismetGraph(read()));
            return diff.empty();
        });
        s.notes.push_back(
            "module off: reverted " + KismetEditShared("reverted") + (
                diff.empty() ? ", the graph is as it was" : ""));
        if (!diff.empty()) p.Problem("the graph isn't as it was after the revert: " + diff);
        p.Check(1, true);
        End(s);
    }

    // Step 5's data side, firing and the trace: tests/mods/kismet-layer (a content mod) gets a Kismet layer written while
    // the game runs, from names read in the Prologue: a new SeqAct_Log op, a touch event's link moved to it, the event's
    // properties set, and one entry naming nothing (skipped and listed). Applied within a couple of seconds (the file
    // changed); kismet_fire fires the event twice (the op activates twice) and the trace sees both; the file removed, the
    // layer is undone and the graph is as it was.
    void TestKismetLayer()
    {
        Step &s = Begin("Mirage Kismet (layer)");
        Probe p(s);
        namespace ki = mirage::kismet;
        namespace kl = mirage::kismet_layers;
        std::filesystem::path dir;
        for (const auto &m: mirage::mods::List())
            if (m.id == "kismet-layer" && m.loaded) dir = m.dir;
        if (dir.empty())
        {
            p.Problem("the kismet-layer mod isn't loaded (tests/mods/kismet-layer)");
            End(s);
            return;
        }
        const std::filesystem::path file = dir / "kismet" / "edge_p.toml";
        std::error_code ec;
        std::filesystem::remove(file, ec); // One left by a run that stopped halfway
        const auto entries = []
        {
            std::vector<kl::Entry> v;
            OnGameThread([&]
            {
                for (auto &e: kl::List())
                    if (e.mod == "kismet-layer") v.push_back(e);
            });
            return v;
        };
        WaitFor(5.0, [&] { return entries().empty(); });
        std::vector<ki::Sequence> seqs;
        OnGameThread([&] { seqs = ki::Read(); }, 10.0);
        const std::string original = KismetGraph(seqs);

        // A touch event with a link out and a name only it has, and where that link goes
        std::map<std::string, int> names; // In Edge_p itself: a layer's name means the map's own level's op first
        for (const auto &q: seqs)
            if (q.level == "Edge_p")
                for (const auto &op: q.ops) ++names[op.name];
        const ki::Op *event = nullptr;
        const ki::Sequence *home = nullptr;
        for (const auto &q: seqs)
            for (const auto &op: q.ops)
                if (!event && q.level == "Edge_p" && op.cls == "SeqEvent_Touch" && names[op.name] == 1 && !op.
                    outputs.empty() && !op.outputs[0].links.empty())
                {
                    event = &op;
                    home = &q;
                }
        if (!event)
        {
            p.Problem("no touch event with a link and a unique name in the Prologue");
            End(s);
            return;
        }
        const ki::Link moved = event->outputs[0].links[0];
        const std::string target = moved.op.substr(moved.op.rfind('.') + 1);
        // The target by the end of its path when its name repeats (the layer's way to say which)
        std::string targetRef = target;
        if (names[target] > 1)
        {
            const std::string parent = moved.op.substr(0, moved.op.rfind('.'));
            targetRef = parent.substr(parent.rfind('.') + 1) + "." + target;
        }
        {
            std::filesystem::create_directories(file.parent_path(), ec);
            std::ofstream out(file, std::ios::binary);
            out << "# Written by the self-test (Mirage Kismet (layer)); removed when it ends\n"
                    << "[[op]]\nname = \"Log\"\nclass = \"Engine.SeqAct_Log\"\nsequence = \"" << home->name <<
                    "\"\n"
                    << "[op.properties]\nbOutputToScreen = false\n\n"
                    << "[[unlink]]\nfrom = \"" << event->name << "\"\noutput = 0\nto = \"" << targetRef <<
                    "\"\ninput = " << moved.input << "\n\n"
                    << "[[link]]\nfrom = \"" << event->name << "\"\noutput = \"" << event->outputs[0].desc <<
                    "\"\nto = \"Log\"\n\n"
                    << "[[link]]\nfrom = \"NoSuchOpAnywhere\"\nto = \"Log\"\n\n"
                    << "[[set]]\nop = \"" << event->name <<
                    "\"\n[set.properties]\nMaxTriggerCount = 0\nReTriggerDelay = 0.0\n";
        }
        std::vector<kl::Entry> applied;
        WaitFor(10.0, [&]
        {
            applied = entries();
            return !applied.empty();
        });
        int ok = 0, skipped = 0;
        std::string skip;
        for (const auto &e: applied)
        {
            if (e.problem.empty()) ++ok;
            else
            {
                ++skipped;
                skip = e.what + ": " + e.problem;
            }
        }
        s.notes.push_back(fmt::format("{} (in {}): {} entries applied, {} skipped ({})", event->name, home->name,
                                      ok, skipped, skip));
        if (ok != 4 || skipped != 1 || skip.find("NoSuchOpAnywhere") == std::string::npos)
            p.Problem(fmt::format("{} entries applied and {} skipped, not 4 and 1 (the missing op)", ok, skipped));
        std::string cls;
        std::vector<ki::Sequence> now;
        OnGameThread([&] { now = ki::Read(); }, 10.0);
        const std::string to = KismetTouchedTargets(now, event->path, &cls);
        s.notes.push_back("Touched -> " + to + " (" + cls + ")");
        if (cls != "SeqAct_Log" || to.find('+') != std::string::npos) p.Problem(
            "the event's first output doesn't lead to the layer's op alone");

        // Fired twice from code; the trace sees the event and the op each time
        int fired = 0, activations = -1, triggerCount = 0;
        double traceUs = 0.0;
        int traced = 0, tracedLog = 0;
        std::string diag;
        OnGameThread([&] { mirage::kismet_trace::Enable("selftest", true); });
        WaitTicks(2);
        for (int i = 0; i < 2; ++i)
        {
            OnGameThread([&]
            {
                auto *ev = game::FindObject<Classes::UObject>(("SeqEvent_Touch " + event->path).c_str());
                if (!i && ev) triggerCount = static_cast<Classes::USequenceEvent *>(ev)->TriggerCount;
                const int before = ev ? static_cast<Classes::USequenceEvent *>(ev)->TriggerCount : 0;
                fired += mirage::mods::game_api::KismetFire(nullptr, reinterpret_cast<MirageObject *>(ev), nullptr,
                                                            nullptr);
                if (auto *e = static_cast<Classes::USequenceEvent *>(ev))
                {
                    int queued = 0;
                    if (auto *seq = e->ParentSequence)
                        for (std::size_t k = 0; k < seq->ActiveSequenceOps.Num(); ++k)
                            queued += seq->ActiveSequenceOps[k] == e;
                    auto *log = game::FindObject<Classes::USequenceOp>(("SeqAct_Log " + to).c_str());
                    diag += fmt::format(
                        "(fire {}: TriggerCount +{}, queued {}, output impulse {}, event active {}, Log impulse {}, "
                        "sequence enabled {}, its active ops {}) ", i, e->TriggerCount - before, queued,
                        e->OutputLinks.Num() ? e->OutputLinks[0].bHasImpulse : 9, e->bActive ? 1 : 0,
                        log && log->InputLinks.Num() ? log->InputLinks[0].bHasImpulse : 9,
                        e->ParentSequence ? e->ParentSequence->bEnabled : 9,
                        e->ParentSequence ? e->ParentSequence->ActiveSequenceOps.Num() : 0);
                }
            });
            WaitTicks(3);
        }
        OnGameThread([&]
        {
            if (auto *op = game::FindObject<Classes::USequenceOp>(("SeqAct_Log " + to).c_str()))
                activations = op->ActivateCount;
            if (auto *ev = game::FindObject<Classes::USequenceEvent>(("SeqEvent_Touch " + event->path).c_str()))
                ev->TriggerCount = triggerCount;
            traceUs = mirage::kismet_trace::Get().lastTickUs;
            std::string text(mirage::kismet_trace::Read("selftest", nullptr, 0) + 1, '\0');
            text.resize(
                mirage::kismet_trace::Read("selftest", text.data(), static_cast<std::uint32_t>(text.size())));
            const json hits = jc::parse(text);
            for (const auto &h: jc::items(hits))
            {
                if (!h.is_object()) continue;
                if (jc::value(h, "op", "") == event->path) traced += jc::value(h, "times", 0);
                if (jc::value(h, "op", "") == to) tracedLog += jc::value(h, "times", 0);
            }
            mirage::kismet_trace::Enable("selftest", false);
        });
        const auto stats = mirage::kismet_trace::Get();
        s.notes.push_back(fmt::format(
            "fired {} of 2; the op activated {} time(s); the trace saw the event {} and the op {} time(s) "
            "({} ops watched, {:.1f} us a tick)", fired, activations, traced, tracedLog, stats.ops, traceUs));
        if (activations != 2) s.notes.push_back(diag);
        if (fired != 2) p.Problem(fmt::format("kismet_fire activated the event {} of 2 times", fired));
        if (activations != 2) p.Problem(fmt::format("the layer's op activated {} times, not 2", activations));
        if (traced != 2 || tracedLog != 2) p.Problem(
            fmt::format("the trace saw the event {} and the op {} times, not 2 each", traced, tracedLog));
#ifdef NDEBUG
        if (traceUs > 200.0) p.Problem(fmt::format("the trace took {:.0f} us of a tick", traceUs));
#endif

        // The file gone: the layer undone
        std::filesystem::remove(file, ec);
        std::string diff = "not compared";
        WaitFor(10.0, [&]
        {
            std::vector<ki::Sequence> v;
            OnGameThread([&] { v = ki::Read(); }, 10.0);
            const std::string g = KismetGraph(v);
            diff = g == original ? "" : "differs";
            return diff.empty() && entries().empty();
        });
        if (!diff.empty()) p.Problem("the graph isn't as it was after the layer's file was removed");
        else s.notes.push_back("the file removed: undone, the graph is as it was");
        p.Check(1, true);
        End(s);
    }
} // namespace selftest::detail
#endif
