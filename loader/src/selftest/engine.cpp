#include "selftest/harness.h"

#if MIRAGE_GAME
#include "core/cache/cache_evict.h"
#include "core/cache/cache_sched.h"
#include "core/events.h"
#include "core/tasks.h"
#include "crashhandler/symbols.h"
#include "crashhandler/window.h"
#include "diag.h"
#include "game/object_cache.h"
#include "game/object_query.h"
#include "game/uobject.h"
#include "log.h"
#include "paths.h"
#include "runtime/classes.h"
#include "runtime/content/packages.h"
#include "runtime/crash_reporter.h"
#include "runtime/engine/call.h"
#include "runtime/engine/detours.h"
#include "runtime/engine/engine_calls.h"
#include "runtime/engine/fhooks.h"
#include "runtime/engine/reflect.h"
#include "runtime/engine/resolve.h"
#include "runtime/engine/symbols.h"
#include "runtime/lua/lua_vm.h"
#include "runtime/mem/arena.h"
#include "runtime/mem/manager.h"
#include "runtime/mem/pool.h"
#include "runtime/memory.h"
#include "runtime/mods/mods.h"
#include "runtime/world/layout.h"

#include <Windows.h>
#include <spdlog/spdlog.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace selftest::detail
{
    namespace
    {
        Step &BeginEngine(const char *name, Probe *&probe, std::unique_ptr<Probe> &holder)
        {
            Step &s = Begin(name);
            holder = std::make_unique<Probe>(s);
            probe = holder.get();
            return s;
        }

        std::atomic<int> g_tickBefore{0}, g_tickAfter{0};
        std::atomic<bool> g_blockTick{false};

        std::atomic<int> g_deathBefore{0}, g_deathAfter{0};

        // The crash reporter, the event bus and background tasks as wired in the game, and the reflection
        // path cache measured against parsing every path.
        namespace crash_test
        {
            // A real access violation, caught: its exception pointers are copied for the report (the copies outlive the handler)
            EXCEPTION_RECORD g_record;
            CONTEXT g_context;

            int Filter(EXCEPTION_POINTERS *ep)
            {
                g_record = *ep->ExceptionRecord;
                g_context = *ep->ContextRecord;
                return EXCEPTION_EXECUTE_HANDLER;
            }

            // A thread that crashes for real (nothing catches it): the crash window's end-to-end check
            DWORD WINAPI CrashingThread(LPVOID)
            {
                SetThreadDescription(GetCurrentThread(), L"mirage self-test crash");
                volatile int *p = reinterpret_cast<volatile int *>(0x24);
                *p = 1;
                return 0;
            }

            bool Fault()
            {
                __try
                {
                    volatile int *p = reinterpret_cast<volatile int *>(0x10);
                    *p = 1;
                } __except (Filter(GetExceptionInformation()))
                {
                    return true;
                }
                return false;
            }
        }
    } // namespace

    // "set" on the engine object, read back from the object itself.
    // Mirage step 1: UnrealLib reads the game's script packages inside the game, and Lua runs, without stopping the game
    // (the parse runs on this thread while the game keeps ticking and drawing), within a time and memory budget.
    void TestMirageRuntime()
    {
        constexpr double kMaxSeconds = 20.0;
        constexpr std::int64_t kMaxPeakBytes = 512ll << 20;
        // Still allocated after the release, on a second run (the first keeps one-time setup): counted from the menu's own
        // allocations (runtime/memory.h), so only the menu's other threads add a little noise. A leak repeats every run.
        constexpr std::int64_t kMaxRetainedBytes = 1ll << 20;

        Step &s = Begin("Mirage runtime");
        Probe p(s);
        const mirage::packages::Report pk = mirage::packages::Probe();
        if (!pk.ok)
        {
            p.Problem("UnrealLib: " + pk.error);
        } else
        {
            for (const auto &pkg: pk.packages)
                s.notes.push_back(
                    pkg.name + ": " + std::to_string(pkg.exports) + " exports, " + std::to_string(pkg.classes) +
                    " classes, " + std::to_string(pkg.functions) + " functions");
            char line[160];
            std::snprintf(line, sizeof line,
                          "UnrealLib: %zu classes, %zu properties in %.2f s, +%.0f MB loaded, +%.1f MB after",
                          pk.classesRead, pk.properties, pk.seconds, static_cast<double>(pk.peakBytes) / 1048576.0,
                          static_cast<double>(pk.retainedBytes) / 1048576.0);
            s.notes.push_back(line);
            if (pk.seconds > kMaxSeconds)
                p.Problem("reading the script packages took " + std::to_string(pk.seconds) + " s (budget " +
                          std::to_string(kMaxSeconds) + " s)");
            const mirage::packages::Report again = mirage::packages::Probe();
            std::snprintf(line, sizeof line, "second run: %.2f s, +%.0f MB loaded, +%.1f MB after", again.seconds,
                          static_cast<double>(again.peakBytes) / 1048576.0,
                          static_cast<double>(again.retainedBytes) / 1048576.0);
            s.notes.push_back(line);
            const std::int64_t peak = std::max(pk.peakBytes, again.ok ? again.peakBytes : 0);
            if (peak > kMaxPeakBytes)
                p.Problem("reading the script packages used " + std::to_string(peak >> 20) + " MB (budget " +
                          std::to_string(kMaxPeakBytes >> 20) + " MB)");
            if (!again.ok) p.Problem("UnrealLib, second run: " + again.error);
            else if (again.retainedBytes > kMaxRetainedBytes)
                p.Problem("a second run left " + std::to_string(again.retainedBytes >> 10) +
                          " KB more allocated after UnrealLib released everything: a leak");
        }

        const mirage::lua::ProbeReport lua = mirage::lua::Probe();
        for (const std::string &problem: lua.problems) p.Problem("Lua: " + problem);
        if (lua.ok)
            s.notes.push_back(
                std::string(mirage::lua::Version()) + ": " + std::to_string(lua.notes.size()) + " checks passed");

        p.Check(1, true); // The game kept drawing and ticking meanwhile
        End(s);
    }

    void TestMirageLayouts()
    {
        Step &s = Begin("Mirage layouts");
        Probe p(s);
        // Every package the SDK covers. The native-only ones have no .u file: Compute skips what it can't find
        const std::vector<std::string> &packages = mirage::layout::SdkPackages();
        std::vector<std::string> scripts;
        for (const auto &name: packages)
            if (std::filesystem::exists(mirage::packages::CookedDir() / (name + ".u"))) scripts.push_back(name);

        mirage::layout::Layouts live;
        const clk::Ticks t0 = clk::Now();
        if (!OnGameThread([&] { live = mirage::layout::Live(packages); }, 30.0)) p.Problem(
            "reading the live layouts timed out");
        const double liveSeconds = clk::SecondsSince(t0);
        const clk::Ticks t1 = clk::Now();
        const mirage::layout::Computed computed = mirage::layout::Compute(mirage::packages::CookedDir(), scripts);
        const double computeSeconds = clk::SecondsSince(t1);
        if (!computed.error.empty()) p.Problem("UnrealLib: " + computed.error);

        const mirage::layout::Report r = mirage::layout::Compare(live, computed.layouts);
        char line[200];
        std::snprintf(line, sizeof line,
                      "%zu live (%.2f s), %zu computed (%.2f s); %zu compared: %zu match; properties %zu of %zu",
                      live.size(), liveSeconds, computed.layouts.size(), computeSeconds, r.structs,
                      r.structsMatching,
                      r.propertiesMatching, r.properties);
        s.notes.push_back(line);
        if (r.onlyLive || r.onlyComputed)
            s.notes.push_back(
                std::to_string(r.onlyLive) + " only in the engine, " + std::to_string(r.onlyComputed) +
                " only computed");
        for (const auto &[cause, n]: r.byCause) s.notes.push_back("  " + std::to_string(n) + "x " + cause);

        // Everything into a file, to read the differences one by one
        const std::filesystem::path file = paths::Dir() / "mirage-layouts.txt";
        {
            std::ofstream out(file, std::ios::trunc);
            out << line << "\n\n";
            for (const auto &[cause, n]: r.byCause) out << n << "  " << cause << "\n";
            out << "\n";
            for (const auto &m: r.mismatches) out << m.path << ": " << m.what << "\n";
            out << "\nOnly in the engine:\n";
            for (const auto &path: r.onlyLivePaths) out << "  " << path << "\n";
            out << "Only computed:\n";
            for (const auto &path: r.onlyComputedPaths) out << "  " << path << "\n";
            // Both sides of the structs named in MIRAGE_LAYOUT_DETAIL (comma separated paths), property by property
            out << "\n";
            char *detail = nullptr;
            std::size_t len = 0;
            if (_dupenv_s(&detail, &len, "MIRAGE_LAYOUT_DETAIL") == 0 && detail)
            {
                std::string list = detail;
                std::free(detail);
                std::size_t start = 0;
                while (start <= list.size())
                {
                    const std::size_t comma = list.find(',', start);
                    const std::string path = list.substr(
                        start, comma == std::string::npos ? std::string::npos : comma - start);
                    start = comma == std::string::npos ? list.size() + 1 : comma + 1;
                    const mirage::layout::Layouts *const sides[] = {&live, &computed.layouts};
                    for (const auto *side: sides)
                    {
                        const auto it = side->find(path);
                        out << (side == &live ? "live     " : "computed ") << path;
                        if (it == side->end())
                        {
                            out << ": none\n";
                            continue;
                        }
                        char head[96];
                        std::snprintf(head, sizeof head, " (%s, size %#x, align %u, super %s)\n",
                                      it->second.kind.c_str(),
                                      it->second.size, it->second.alignment, it->second.super.c_str());
                        out << head;
                        for (const auto &prop: it->second.properties)
                        {
                            char row[160];
                            std::snprintf(row, sizeof row, "    %#06x %-10s x%u size %-4u mask %#x  %s %s\n",
                                          prop.offset,
                                          mirage::layout::KindName(prop.kind), prop.arrayDim, prop.elementSize,
                                          prop.boolMask,
                                          prop.name.c_str(), prop.type.c_str());
                            out << row;
                        }
                    }
                }
            }
        }
        // What only the engine knows (intrinsic classes, native-only packages): the SDK generator's second input
        {
            mirage::layout::Layouts onlyLive;
            for (const auto &[path, l]: live)
                if (!computed.layouts.count(path)) onlyLive.emplace(path, l);
            std::ofstream(paths::Dir() / "mirage-live-layouts.json", std::ios::trunc) << mirage::layout::ToJson(
                onlyLive);
            s.notes.push_back(
                std::to_string(onlyLive.size()) + " engine-only layouts saved to mirage-live-layouts.json");
        }
        // The generated SDK's checks the compiler can't make (each bool's bit in its dword; offsets and sizes are
        // static_asserts): its bitfields as MSVC packs them, against the masks the engine uses
        {
            std::string first;
            if (const int failures = Classes::detail::CheckLayouts(&first))
                p.Problem(
                    "the SDK has " + std::to_string(failures) + " bool bits where the engine doesn't (first: " +
                    first + ")");
            else
                s.notes.push_back("SDK bitfields match the engine");
        }
        if (!r.mismatches.empty())
            p.Problem(std::to_string(r.mismatches.size()) + " structs differ from the engine (first: " +
                      r.mismatches[0].path + ": " + r.mismatches[0].what + "); all in " + file.string());
        if (r.structs == 0) p.Problem("nothing was compared");

        p.Check(1, true);
        End(s);
    }

    // Mirage step 2: the layouts UnrealLib computes from the script packages are the engine's own, for every class, struct,
    // function and state of Core, Engine and TdGame. Every difference goes to mirage\mirage-layouts.txt.
    // Mirage step 2: calls with the engine's own parameter layout, native functions with a native index included (the SDK's
    // IsInState and SetLocation answered garbage: ProcessEvent refuses those, and its bool parameters were 1 byte).
    void TestMirageCalls()
    {
        Step &s = Begin("Mirage calls");
        Probe p(s);
        std::vector<std::string> problems;
        OnGameThread([&]
        {
            auto *pawn = game::Pawn();
            auto *pc = game::Controller();
            if (!pawn || !pc)
            {
                problems.push_back("no player");
                return;
            }
            std::string why;
            if (!mirage::call::LayoutChecked(&why))
            {
                problems.push_back("UFunction layout: " + why);
                return;
            }
            const auto call = [&](Classes::UObject *o, mirage::call::Params &params, const char *what)
            {
                std::string error;
                if (!params.Valid() || !mirage::call::Call(o, params, &error))
                    problems.push_back(std::string(what) + ": " + (params.Valid() ? error : params.Error()));
            };

            // IsInState (native 281), against the state read from the state frame
            for (const char *state: {"PlayerWalking", "Dead"})
            {
                mirage::call::Params is(pc, "IsInState");
                is.SetName("TestState", state);
                is.Set("bTestStateStack", false);
                call(pc, is, "IsInState");
                const bool want = game::IsInState(pc, state);
                if (is.GetBool("ReturnValue") != want)
                    problems.push_back(
                        std::string("IsInState(") + state + ") answered " + (want ? "false" : "true"));
            }

            // SetLocation (native 267): the player really moves
            const Classes::FVector before = pawn->Location;
            Classes::FVector target = before;
            target.Z += 64.f;
            mirage::call::Params at(pawn, "SetLocation");
            at.SetRaw("NewLocation", &target, sizeof target);
            call(pawn, at, "SetLocation");
            const float moved = pawn->Location.Z - before.Z;
            if (!at.GetBool("ReturnValue")) problems.push_back("SetLocation returned false");
            else if (std::fabs(moved - 64.f) > 1.f)
                problems.push_back(
                    "SetLocation returned true but the player moved " + std::to_string(moved) + " up, not 64");
            pawn->Location = before;

            // SetMove (script, two bools before a bool return value). It returns false for the move the player is already in
            // (`if (NewMove == MovementState) return false;`), true for a change: both answers must come back right.
            const auto setMove = [&](Classes::EMovement m)
            {
                mirage::call::Params move(pawn, "SetMove");
                move.Set("NewMove", std::uint8_t{static_cast<std::uint8_t>(m)});
                move.Set("bViaReplication", false);
                move.Set("bCheckCanDo", false);
                call(pawn, move, "SetMove");
                return move.GetBool("ReturnValue");
            };
            using Classes::EMovement;
            if (pawn->MovementState == EMovement::MOVE_Walking && setMove(EMovement::MOVE_Walking))
                problems.push_back("SetMove(Walking) while walking returned true (the script returns false)");
            if (!setMove(EMovement::MOVE_Crouch)) problems.push_back("SetMove(Crouch) returned false");
            else if (pawn->MovementState != EMovement::MOVE_Crouch) problems.push_back(
                "SetMove(Crouch) did not crouch");
            if (!setMove(EMovement::MOVE_Walking)) problems.push_back(
                "SetMove(Walking) after crouching returned false");
            else if (pawn->MovementState != EMovement::MOVE_Walking) problems.push_back(
                "SetMove(Walking) did not walk");

            // Wrong types are refused, not written
            mirage::call::Params wrong(pc, "IsInState");
            if (wrong.Set("TestState", 1.f)) problems.push_back("a float was accepted for a name parameter");
            if (wrong.Set("NoSuchParameter", true)) problems.push_back("an unknown parameter was accepted");
            if (!problems.empty()) return;
            s.notes.push_back("IsInState, SetLocation (native) and SetMove (script) answered like the engine");
        }, 10.0);
        for (const auto &problem: problems) p.Problem(problem);
        WaitGrounded();
        p.Check(1, true);
        End(s);
    }

    // Mirage step 6: UnrealScript function hooks (runtime/engine/fhooks.h). The offsets they need are found (UFunction::Func,
    // the frame's Locals); a script function called through ProcessEvent (CheckMaxEffectDistance, whose answer depends on
    // its parameters) runs hooks in priority order, sees and changes its parameters, can be replaced; a script function
    // called from script every tick (UpdateMomentumStats) is caught too; removing the hooks puts the function back.
    void TestMirageFunctionHooks()
    {
        Step &s = Begin("Mirage function hooks");
        Probe p(s);
        namespace mh = mirage::hooks;
        struct Seen
        {
            std::vector<std::string> order;
            float cull = -1.f, z = 0.f;
            bool after = false, afterResult = false;
            int momentumCalls = 0;
            float momentumDelta = 0.f;
            Classes::UObject *momentumObject = nullptr;
        } seen;
        const char *kCheck = "Engine.Actor.CheckMaxEffectDistance";
        const auto checkOnce = [&](bool &answer, std::string &error)
        {
            auto *pc = game::Controller();
            auto *pawn = game::Pawn();
            if (!pc || !pawn)
            {
                error = "no player";
                return false;
            }
            mirage::call::Params params(pawn, "CheckMaxEffectDistance");
            params.Set("P", static_cast<Classes::UObject *>(pc));
            Classes::FVector at = pc->ViewTarget ? pc->ViewTarget->Location : pawn->Location;
            params.SetRaw("SpawnLocation", &at, sizeof at);
            params.Set("CullDistance", 0.f);
            if (!mirage::call::Call(pawn, params, &error)) return false;
            answer = params.GetBool("ReturnValue");
            return true;
        };

        std::string why;
        // First-party mods keep hooks of their own (Speedrun Timer, Keep Key Bindings, the kick tools): only ours count
        const auto before = mh::GetStats();
        std::vector<int> ids;
        OnGameThread([&]
        {
            if (!mh::Ready(&why)) return;
            std::string error;
            // Two before hooks: priority 20 first. The second moves the spawn point far away and sets a cull distance, so
            // the function answers false where it would answer true
            ids.push_back(mh::Add(kCheck, mh::When::Before, 10, [](void *u, mh::Call &c)
            {
                auto &sn = *static_cast<Seen *>(u);
                sn.order.push_back("low");
                sn.cull = mirage::reflect::GetFloat(c.Param("CullDistance"));
                const auto z = c.Param("SpawnLocation.Z");
                mirage::reflect::SetFloat(z, mirage::reflect::GetFloat(z) + 100000.f);
                sn.z = mirage::reflect::GetFloat(z);
                mirage::reflect::SetFloat(c.Param("CullDistance"), 1.f);
            }, &seen, &error));
            ids.push_back(mh::Add(kCheck, mh::When::Before, 20, [](void *u, mh::Call &)
                                  {
                                      static_cast<Seen *>(u)->order.push_back("high");
                                  },
                                  &seen, &error));
            ids.push_back(mh::Add(kCheck, mh::When::After, 0, [](void *u, mh::Call &c)
            {
                auto &sn = *static_cast<Seen *>(u);
                sn.after = true;
                sn.afterResult = mirage::reflect::GetInt(c.Param("ReturnValue")) != 0;
            }, &seen, &error));
            ids.push_back(mh::Add("TdGame.TdPlayerController.UpdateMomentumStats", mh::When::Before, 0,
                                  [](void *u, mh::Call &c)
                                  {
                                      auto &sn = *static_cast<Seen *>(u);
                                      ++sn.momentumCalls;
                                      sn.momentumDelta = mirage::reflect::GetFloat(c.Param("DeltaTime"));
                                      sn.momentumObject = c.object;
                                  }, &seen, &error));
            if (!error.empty()) why = error;
        });
        if (!why.empty())
        {
            p.Problem("hooks: " + why);
        } else
        {
            bool plain = false, hooked = true;
            std::string error;
            // Hooked: the before hooks change its parameters, so it answers false
            OnGameThread([&] { checkOnce(hooked, error); });
            if (!error.empty()) p.Problem("CheckMaxEffectDistance: " + error);
            if (seen.order != std::vector<std::string>{"high", "low"}) p.Problem(
                "before hooks didn't run high priority first");
            if (seen.cull != 0.f) p.Problem("the hook read CullDistance " + std::to_string(seen.cull) + ", not 0");
            if (!seen.after) p.Problem("the after hook didn't run");
            if (hooked) p.Problem(
                "changing its parameters didn't change its answer (true with the point 100000 away)");
            if (seen.afterResult != hooked) p.Problem("the after hook saw another return value than the caller");

            // Replace: it answers what the hook says, its own code doesn't run
            int replaceId = 0;
            OnGameThread([&]
            {
                replaceId = mh::Add(kCheck, mh::When::Replace, 30, [](void *, mh::Call &c)
                {
                    mirage::reflect::SetInt(c.Param("ReturnValue"), 1);
                }, nullptr, &error);
            });
            bool replaced = false;
            OnGameThread([&] { checkOnce(replaced, error); });
            if (!replaced) p.Problem("the replace hook's return value didn't reach the caller");

            // Called from script every tick
            WaitTicks(5);
            if (seen.momentumCalls == 0) p.Problem(
                "UpdateMomentumStats (called from script) never reached its hook");
            else if (seen.momentumDelta <= 0.f || seen.momentumObject != game::Controller())
                p.Problem(
                    "UpdateMomentumStats's hook saw DeltaTime " + std::to_string(seen.momentumDelta) +
                    " on the wrong object");

            // Removed: the function as it was
            OnGameThread([&]
            {
                mh::Remove(replaceId);
                for (int id: ids) mh::Remove(id);
            });
            seen.order.clear();
            OnGameThread([&] { checkOnce(plain, error); });
            if (!seen.order.empty()) p.Problem("hooks still ran after they were removed");
            if (!plain) p.Problem("unhooked, CheckMaxEffectDistance at the view target answered false");
            const auto st = mh::GetStats();
            if (st.functions != before.functions || st.hooks != before.hooks)
                p.Problem(std::to_string(st.hooks - before.hooks) + " hooks left after removing them");
            s.notes.push_back(std::to_string(st.calls) + " hooked calls, " +
                              std::to_string(st.calls ? st.microseconds / static_cast<double>(st.calls) : 0.0) +
                              " us each around the original (native hooks); UpdateMomentumStats seen " +
                              std::to_string(seen.momentumCalls) + " times");
        }
        p.Check(1, true);
        End(s);
    }

    // The engine's symbols and hooks by symbol (step 2 of the next ten steps): every pattern of runtime/engine/symbols.toml is
    // found, exactly once; the names the runtime's code works out are there too. tests/mods/hook-symbol detours
    // StaticLoadObject by name and counts the calls; with its Crash setting on, the next call faults in its detour: the load
    // still works (the guard goes on in the real function), the mod is stopped and named, and the game goes on.
    void TestEngineSymbols()
    {
        Step &s = Begin("Mirage engine symbols");
        Probe p(s);
        namespace mm = mirage::mods;
        int fromToml = 0, provided = 0;
        for (const auto &sym: mirage::symbols::List())
        {
            if (sym.provided)
            {
                ++provided;
                continue;
            }
            ++fromToml;
            if (!sym.address) p.Problem(sym.name + " wasn't found: " + sym.problem);
            else if (sym.matches != sym.expected)
                p.Problem(fmt::format("{} matches in {} places, not the {} symbols.toml says", sym.name,
                                      sym.matches, sym.expected));
        }
        for (const char *name: {"FrameTiming", "PreDeath", "PostDeath", "GConfig", "GMalloc"})
            if (!mirage::symbols::Find(name)) p.Problem(std::string("the runtime's code didn't provide ") + name);
        s.notes.push_back(fmt::format("{} symbols from symbols.toml, {} provided by the runtime's code", fromToml,
                                      provided));
        if (const std::uintptr_t n = mirage::symbols::Find("UObject::execNew"))
            s.notes.push_back(fmt::format("UObject::execNew at MirrorsEdge.exe+{:#x}",
                                          n - reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr))));

        Module *m = modules::Find("Hook (symbol)");
        if (!m)
        {
            p.Problem("the Hook (symbol) module is missing (tests/mods/hook-symbol)");
            End(s);
            return;
        }
        const auto calls = [m]
        {
            auto *v = dynamic_cast<ctl::Value<int> *>(m->FindSetting("Calls"));
            return v ? v->Get() : -1;
        };
        const auto load = []
        {
            Classes::UObject *o = nullptr;
            OnGameThread([&] { o = mirage::classes::LoadByName("Engine.Actor", Classes::UClass::StaticClass()); });
            return o;
        };
        OnRenderThread([m] { m->SetEnabled(true); });
        WaitTicks(2);
        void *target = mirage::symbols::Find<void>("StaticLoadObject");
        if (mirage::detours::Chain(target).empty()) p.Problem(
            "hook-symbol's detour of StaticLoadObject isn't on it");
        const int before = calls();
        if (!load()) p.Problem("StaticLoadObject didn't load Engine.Actor through the detour");
        if (calls() <= before) p.Problem("hook-symbol's detour didn't see the call");
        // Its mid-function hook inside StaticLoadObject, where the function reads its Name: it saw "Engine.Actor"
        if (auto *mid = dynamic_cast<ctl::Value<int> *>(m->FindSetting("Mid calls")); !mid || mid->Get() < 1)
            p.Problem("hook-symbol's mid-function hook didn't see the load of Engine.Actor (its registers)");

        // The fault: the load goes on in the real function, the mod is named, its detour is gone
        p.Expect("[mod hook-symbol] CRASHED");
        if (auto *crash = dynamic_cast<ctl::Value<bool> *>(m->FindSetting("Crash"))) OnRenderThread([crash]
        {
            crash->Set(true);
        });
        if (!load()) p.Problem(
            "with the detour faulting, StaticLoadObject didn't load Engine.Actor (the guard didn't go on)");
        const auto named = []
        {
            for (const auto &i: mm::List())
                if (i.id == "hook-symbol") return i.problem;
            return std::string("hook-symbol not found");
        };
        if (!WaitFor(5.0, [&] { return named().find("its detour of StaticLoadObject") != std::string::npos; }))
            p.Problem("the mod wasn't stopped and named for its detour: " + named());
        else s.notes.push_back("hook-symbol: " + named());
        // Named first, then its hooks removed (both on the game thread): the chain empties right after
        if (!WaitFor(5.0, [&] { return mirage::detours::Chain(target).empty(); }))
            p.Problem("the faulted detour is still on StaticLoadObject");
        if (!load()) p.Problem("after the fault, StaticLoadObject doesn't load any more");
        const auto ticks = Ticks();
        WaitTicks(3);
        if (Ticks() == ticks) p.Problem("the game stopped after the detour's fault");
        p.Check(1, true);
        End(s);
    }

    // Before, after and blocking watches on the controller's PlayerTick, an event the engine calls every tick.
    void TestEngineScriptEvents()
    {
        Probe *p;
        std::unique_ptr<Probe> holder;
        Step &s = BeginEngine("Engine script events", p, holder);
        static bool added = false;
        if (!added)
        {
            added = true;
            for (const char *fn: {
                     "Function TdGame.TdPlayerController.PlayerTick", "Function Engine.PlayerController.PlayerTick"
                 })
            {
                game::OnScriptEvent(fn, [](Classes::UObject *, void *) { ++g_tickBefore; });
                game::OnScriptEvent(fn, [](Classes::UObject *, void *) { ++g_tickAfter; }, true);
                game::BlockScriptEvent(fn, [](Classes::UObject *, void *) { return g_blockTick.load(); });
            }
        }
        WaitTicks(10); // Looked up on the next tick
        const int b0 = g_tickBefore, a0 = g_tickAfter;
        WaitTicks(10);
        const int b1 = g_tickBefore, a1 = g_tickAfter;
        if (b1 <= b0) p->Problem("the before-watch on PlayerTick never ran");
        else if (a1 <= a0) p->Problem("the after-watch on PlayerTick never ran");
        else
        {
            g_blockTick = true;
            WaitTicks(2);
            const int b2 = g_tickBefore, a2 = g_tickAfter;
            WaitTicks(5);
            const int b3 = g_tickBefore, a3 = g_tickAfter;
            g_blockTick = false;
            WaitTicks(5);
            const int a4 = g_tickAfter;
            if (b3 <= b2) p->Problem("while blocked, PlayerTick stopped being called at all");
            else if (a3 != a2) p->Problem("blocked, PlayerTick still ran (its after-watch did)");
            else if (a4 <= a3) p->Problem("PlayerTick did not run again after unblocking");
            else s.notes.push_back(
                "before/after/block all work (" + std::to_string(b1 - b0) + " calls in 10 ticks)");
        }
        p->Check(1, false);
        End(s);
    }

    void TestEngineConsole()
    {
        Probe *p;
        std::unique_ptr<Probe> holder;
        Step &s = BeginEngine("Engine console", p, holder);
        Classes::UEngine *engine = nullptr;
        bool was = false, now = false, ran = false;
        OnGameThread([&]
        {
            const auto &objects = Classes::UObject::GetGlobalObjects();
            for (std::size_t i = 0; i < objects.Num() && !engine; ++i)
            {
                auto *o = objects.GetByIndex(i);
                if (o && game::IsA(o, Classes::UGameEngine::StaticClass()) && o->GetName().rfind("Default__", 0) !=
                    0)
                    engine = static_cast<Classes::UEngine *>(o);
            }
            if (!engine) return;
            was = engine->bEnableColorClear != 0;
            ran = game::ConsoleCommand(std::string("set Engine bEnableColorClear ") + (was ? "false" : "true"));
        });
        WaitTicks(2);
        if (engine) OnGameThread([&] { now = engine->bEnableColorClear != 0; });
        if (!engine) p->Problem("no engine object");
        else if (!ran) p->Problem("ConsoleCommand had no controller to run it");
        else if (now == was) p->Problem("\"set Engine bEnableColorClear\" did not change the engine");
        else s.notes.push_back("set changed bEnableColorClear");
        if (engine) OnGameThread([&]
        {
            game::ConsoleCommand(std::string("set Engine bEnableColorClear ") + (was ? "true" : "false"));
        });
        WaitTicks(2);
        p->Check(1, false);
        End(s);
    }

    // Kills the player: the death hooks must see it, and the game must bring the player back (checkpoint restart).
    void TestEngineDeath()
    {
        Probe *p;
        std::unique_ptr<Probe> holder;
        Step &s = BeginEngine("Engine death hook", p, holder);
        static bool added = false;
        if (!added)
        {
            added = true;
            game::OnPlayerDeath([](bool after) { ++(after ? g_deathAfter : g_deathBefore); });
        }
        if (!game::DeathHooked())
        {
            p->Problem("the death functions are not hooked");
            p->Check(1, false);
            End(s);
            return;
        }
        if (Module *god = modules::Find("God Mode")) OnRenderThread([god] { god->SetEnabled(false); });
        WaitTicks(2);
        const int before = g_deathBefore, after = g_deathAfter;
        const void *pawnBefore = nullptr;
        std::string nameBefore;
        // Objects are named uniquely (TdPlayerPawn_N): the new pawn may get the old one's memory
        OnGameThread([&]
        {
            auto *pawn = game::Pawn();
            auto *pc = game::Controller();
            if (!pawn || !pc) return;
            pawnBefore = pawn;
            nameBefore = pawn->GetName();
            Classes::FTraceHitInfo hit{};
            pawn->TakeDamage(pawn->Health + 10000, nullptr, pawn->Location, Classes::FVector{},
                             Classes::UTdDmgType_Fell::StaticClass(), hit, nullptr);
        });
        if (!WaitFor(10.0, [&] { return g_deathBefore > before; }))
        {
            std::string state = "no player";
            OnGameThread([&]
            {
                if (auto *pawn = game::Pawn())
                    state = "health " + std::to_string(pawn->Health) + ", physics " + std::to_string(
                                static_cast<int>(pawn->Physics.GetValue())) +
                            ", move " + std::to_string(static_cast<int>(pawn->MovementState.GetValue())) +
                            (pawn == pawnBefore ? ", same pawn" : ", another pawn");
            }, 2.0);
            p->Problem("no death seen by the hook within 10 s (" + state + ")");
        } else
        {
            if (!WaitFor(10.0, [&] { return g_deathAfter > after; })) p->Problem("the after-death call never came");
            // Back in the game: a new pawn, alive and movable
            const bool back = WaitFor(60.0, [&]
            {
                bool ok = false;
                OnGameThread([&]
                {
                    auto *pw = game::Pawn();
                    ok = pw && pw->GetName() != nameBefore && pw->Health > 0;
                }, 1.0);
                return ok;
            });
            // Walking again, with no cutscene or input hold. Not PlayerNotReady(): the engine leaves the controller's
            // bFrozen (set while dead; it only gates "fire to respawn") after the game's own checkpoint restart.
            bool walking = false, frozen = false;
            if (back)
                walking = WaitFor(30.0, [&]
                {
                    OnGameThread([&]
                    {
                        auto *pc = game::Controller();
                        walking = pc && game::Pawn() && game::IsInState(pc, "PlayerWalking") &&
                                  !pc->bCinematicMode && !pc->bIgnoreMoveInput;
                        frozen = pc && pc->bFrozen;
                    }, 1.0);
                    return walking;
                });
            if (!back) p->Problem("the player did not respawn within 60 s");
            else if (!walking) p->Problem("after respawning, the player is not back in PlayerWalking");
            else
                s.notes.push_back(std::string("death seen before and after, player respawned and walking") +
                                  (frozen ? " (bFrozen left set by the engine)" : ""));
        }
        p->Check(1, false);
        End(s);
    }

    void TestCacheSystem()
    {
        Step &s = Begin("Cache system");
        Probe p(s);
        // A pass made in slices by the cache scheduler (not one a query made at once)
        if (!WaitFor(20.0, []
        {
            const auto st = game::GetQueryStats();
            return st.passes > st.exactPasses;
        }))
            p.Problem("the cache scheduler didn't complete an object index pass in 20 s");
        const auto ms = [](clk::Ticks t) { return clk::Seconds(t) * 1000.0; };
        char line[240];
        OnGameThread([&]
        {
            const auto &objects = Classes::UObject::GetGlobalObjects();
            // ---- By class: every UFunction
            Classes::UClass *fnClass = Classes::UFunction::StaticClass();
            clk::Ticks t0 = clk::Now();
            std::size_t scanned = 0;
            for (std::size_t i = 0; i < objects.Num(); ++i)
                if (auto *o = objects.GetByIndex(i); o && o->Class == fnClass) ++scanned;
            const double scanMs = ms(clk::Now() - t0);
            t0 = clk::Now();
            std::size_t indexed = 0;
            for (auto *o: game::ObjectsOf(fnClass)) indexed += o->Class == fnClass;
            const double indexMs = ms(clk::Now() - t0);
            if (indexed != scanned) p.Problem(
                "ObjectsOf(Function) found " + std::to_string(indexed) + ", a scan " + std::to_string(scanned));
            std::snprintf(line, sizeof line, "by class: %zu functions in %.3f ms (a scan: %.3f ms)", indexed,
                          indexMs, scanMs);
            s.notes.push_back(line);

            // ---- By path: the old fallback built every object's name
            const std::string path = "TdGame.Default__TdPawn";
            t0 = clk::Now();
            Classes::UObject *slow = nullptr;
            for (std::size_t i = 0; i < objects.Num() && !slow; ++i)
                if (auto *o = objects.GetByIndex(i);
                    o && o->GetName() == "Default__TdPawn" && o->GetPathName() == path) slow = o;
            const double slowMs = ms(clk::Now() - t0);
            t0 = clk::Now();
            Classes::UObject *fast = game::FindByPath(path);
            const double fastMs = ms(clk::Now() - t0);
            if (!slow || fast != slow) p.Problem("FindByPath(" + path + ") isn't what a scan finds");
            std::snprintf(line, sizeof line, "by path: %s in %.3f ms (a name scan: %.3f ms, x%.0f)", path.c_str(),
                          fastMs, slowMs,
                          fastMs > 0 ? slowMs / fastMs : 0.0);
            s.notes.push_back(line);

            // ---- Actors: the pawns in play
            Classes::UClass *pawnClass = Classes::APawn::StaticClass();
            t0 = clk::Now();
            std::vector<Classes::UObject *> all;
            for (std::size_t i = 0; i < objects.Num(); ++i)
                if (auto *o = objects.GetByIndex(i);
                    o && game::IsA(o, pawnClass) && o->GetName().rfind("Default__", 0) != 0) all.push_back(o);
            const double pawnScanMs = ms(clk::Now() - t0);
            t0 = clk::Now();
            const auto pawns = game::ActorsOf(pawnClass);
            const double actorsMs = ms(clk::Now() - t0);
            t0 = clk::Now();
            game::ActorsOf(pawnClass);
            const double againMs = ms(clk::Now() - t0);
            const auto st = game::GetQueryStats();
            if (!st.levelListsOk) p.Problem(
                "the levels' actor lists weren't usable (ULevel::Actors at 0x3C, WorldInfo first)");
            if (std::find(pawns.begin(), pawns.end(), static_cast<Classes::AActor *>(game::Pawn())) == pawns.end())
                p.Problem("ActorsOf(Pawn) hasn't the player's pawn");
            for (auto *a: pawns)
            {
                if (!game::IsA(a, pawnClass))
                {
                    p.Problem("ActorsOf(Pawn) returned a " + a->Class->GetName());
                    break;
                }
                if (std::find(all.begin(), all.end(), a) == all.end())
                {
                    p.Problem("ActorsOf(Pawn) returned an object a scan doesn't find");
                    break;
                }
            }
            std::snprintf(line, sizeof line,
                          "actors: %zu pawns of %zu actors in %zu levels in %.3f ms, %.4f ms again this tick (a scan: "
                          "%.3f ms, %zu pawn objects)", pawns.size(), st.actors, st.levels, actorsMs, againMs,
                          pawnScanMs, all.size());
            s.notes.push_back(line);
            std::snprintf(line, sizeof line,
                          "index: %zu slots, %zu classes, %zu names; %llu passes (%llu at once for a query, "
                          "%llu sliced ones restarted), the last %.2f ms of scanning", st.slots, st.classes,
                          st.names,
                          static_cast<unsigned long long>(st.passes),
                          static_cast<unsigned long long>(st.exactPasses),
                          static_cast<unsigned long long>(st.restarts), st.lastPassMs);
            s.notes.push_back(line);

            // ---- The managers
            const auto pass = cache::Evictions().Enforce();
            const auto caches = cache::Evictions().Snapshot();
            if (std::none_of(caches.begin(), caches.end(), [](const auto &v) { return v.name == "Object index"; }))
                p.Problem("the object index isn't under the eviction manager");
            if (pass.after > cache::Evictions().Budget()) p.Problem("over the cache budget after an eviction pass");
            std::snprintf(line, sizeof line, "eviction: %zu caches, %.1f KB of %.0f KB budget", caches.size(),
                          pass.after / 1024.0,
                          cache::Evictions().Budget() / 1024.0);
            s.notes.push_back(line);
        });
        const auto jobs = cache::Maintenance().Snapshot(clk::Seconds(clk::Now()));
        for (const char *name: {"Object index", "Eviction"})
        {
            const auto it = std::find_if(jobs.begin(), jobs.end(), [&](const auto &j) { return j.name == name; });
            if (it == jobs.end() || it->runs == 0) p.Problem(std::string("the cache scheduler never ran ") + name);
            else
            {
                std::snprintf(line, sizeof line, "job %s: %llu runs, %llu done, %.2f ms in total", name,
                              static_cast<unsigned long long>(it->runs),
                              static_cast<unsigned long long>(it->completions), it->totalMs);
                s.notes.push_back(line);
            }
        }
        WaitTicks(5); // The measurements ran in one game-thread call: frames go on meanwhile
        p.Check(1, true);
        End(s);
    }

    // The cache system (core/cache/cache_evict.h, core/cache/cache_sched.h, game/object_query.h): the object index is built in slices by
    // the cache scheduler; its answers are the same as a scan of the whole object list, and faster (timed here against the
    // scans it replaced); the actor cache reads the levels' own actor lists; everything is under the eviction manager.
    // The memory manager (runtime/mem): it measures the process and its address space, finds a leak made on purpose, answers
    // simulated pressure (caches to their floor, handlers called, recovery after) and costs little per step.
    void TestMemoryManager()
    {
        Step &s = Begin("Memory manager");
        Probe p(s);
        namespace mm = mirage::mem;
        char line[240];

        // 1. Measurements: an address space walk finished, the process read
        if (!WaitFor(15.0, [] { return mm::GetStatus().address.complete; })) p.Problem(
            "no address space walk finished in 15 s");
        mm::Status st = mm::GetStatus();
        if (st.process.privateBytes == 0) p.Problem("the process's memory was not read");
        std::snprintf(line, sizeof line,
                      "address space: %.0f MB free, largest block %.0f MB, fragmentation %.2f, %zu regions walked in %.2f ms",
                      st.address.free.totalFree / 1048576.0, st.address.free.largestFree / 1048576.0,
                      st.address.free.Index(), st.address.regions,
                      st.address.walkMs);
        s.notes.push_back(line);
        std::snprintf(line, sizeof line, "pressure %s; menu heap %.1f MB; %zu Lua mods measured",
                      mm::LevelName(st.level),
                      st.heap.live / 1048576.0, st.modLua.size());
        s.notes.push_back(line);

        // 2. A leak made on purpose, found by its stack; what was freed is not reported
        std::vector<char *> leaked;
        mm::sampler::Report leak;
        {
            mm::LeakCheck check;
            for (int i = 0; i < 3; ++i) leaked.push_back(new char[1000]);
            for (int i = 0; i < 50; ++i) delete[] new char[500];
            leak = check.Finish();
        }
        if (leak.liveBytes < 3000) p.Problem(
            "the leak check found " + std::to_string(leak.liveBytes) + " bytes, not the 3,000 left on purpose");
        if (leak.liveBytes > 3000 + 2048) p.Problem(
            "the leak check found " + std::to_string(leak.liveBytes) + " bytes: freed blocks counted too");
        if (leak.sites.empty() || leak.sites[0].frames.empty()) p.Problem("the leak has no call stack");
        else s.notes.push_back("leak found at " + mm::sampler::Describe(leak.sites[0].frames[0]));
        for (char *c: leaked) delete[] c;
        if (mm::sampler::CurrentMode() != mm::Configured().tracking) p.Problem(
            "the leak check didn't put the tracking mode back");

        // 3. Simulated pressure: handlers run, caches go to their floor, then come back
        // ("Ended": any level under High after it; this machine may sit at Elevated on its own, e.g. little commit left)
        struct Seen
        {
            std::atomic<int> high{0}, normal{0};
        } seen;
        const int handler = mm::AddPressureHandler("self-test", 0, [&seen](mm::Level level, bool)
        {
            if (level >= mm::Level::High) ++seen.high;
            else if (seen.high.load() > 0) ++seen.normal;
            return std::size_t{0};
        });
        const mm::Config cfg = mm::Configured();
        const std::size_t budgetBefore = cache::Evictions().Budget();
        if (!cfg.act) s.notes.push_back("the Memory module isn't acting (switched off): pressure checks skipped");
        else
        {
            mm::SimulatePressure(mm::Level::High, 3.0);
            if (!WaitFor(5.0, [&] { return seen.high.load() > 0; })) p.Problem(
                "simulated High pressure never reached the handlers");
            // High halves the budget each second (gradual: no single long frame); 3 s of it takes 16 MB to 2 MB or the floor
            if (!WaitFor(3.5, [&]
            {
                return cache::Evictions().Budget() <= std::max(cfg.cacheMin, budgetBefore / 4);
            }))
                p.Problem("under High pressure the cache budget is still " + std::to_string(
                              cache::Evictions().Budget() >> 20) + " MB");
            if (!WaitFor(10.0, [&] { return seen.normal.load() > 0; }))
                p.Problem(
                    std::string("the handlers were not told the pressure ended (level now ") + mm::LevelName(
                        mm::GetStatus().level) + ": " +
                    mm::GetStatus().reason + ")");
            if (!WaitFor(30.0, [&] { return cache::Evictions().Budget() >= std::min(budgetBefore, cfg.cacheMax); }))
                p.Problem("the cache budget didn't come back after the pressure (" + std::to_string(
                              cache::Evictions().Budget() >> 20) + " MB)");
            st = mm::GetStatus();
            if (st.actions == 0) p.Problem("no pressure action was counted");
        }
        mm::RemovePressureHandler(handler);

        // 4. A trim on request, pools and arenas in the report, the mods' API
        {
            mm::SyncObjectPool<std::array<int, 16> > pool("self-test pool");
            std::vector<std::array<int, 16> *> made;
            for (int i = 0; i < 500; ++i) made.push_back(pool.Create());
            for (auto *m: made) pool.Destroy(m);
            mm::Scratch scratch;
            (void) scratch.Array<int>(4096);
            const std::string report = mm::Report(false);
            for (const char *part: {
                     "Pressure:", "Address space:", "Menu heap:", "Profiler:", "self-test pool", "Caches:"
                 })
                if (report.find(part) == std::string::npos) p.Problem(
                    std::string("the report has no \"") + part + "\"");
            mm::RequestTrim();
            if (!WaitFor(5.0, [&] { return pool.Stats().slabs <= 1; })) p.Problem(
                "a requested trim didn't free the pool's empty slabs");
        }
        MirageMemoryStats ms{};
        ms.size = sizeof ms;
        if (mirage::mods::Api()->memory_stats(nullptr, &ms) != 1 || ms.process_private == 0) p.Problem(
            "memory_stats gave nothing");

        // 5. Its own cost
        st = mm::GetStatus();
        // Steady state first: a few steps with nothing to do after the trim above
        WaitFor(4.0, [] { return false; });
        st = mm::GetStatus();
        std::snprintf(line, sizeof line,
                      "game thread step %.3f ms now, %.3f average, %.3f max (an action: caches enforced, mods told); monitor pass %.2f ms (max %.2f, own thread); malloc %.0f ns average (timed 1 in %u)",
                      st.stepMs, st.avgStepMs, st.maxStepMs, st.monitorMs, st.maxMonitorMs,
                      mm::ReadTiming(true).averageNs, mm::kTimingEvery);
        s.notes.push_back(line);
        s.notes.push_back(
            std::string("pressure ") + mm::LevelName(st.level) + (st.reason.empty() ? "" : ": " + st.reason));
        if (st.stepMs > 1.0) p.Problem(
            "a manager step with nothing to do took " + std::to_string(st.stepMs) +
            " ms on the game thread (budget 1 in debug)");
        if (st.maxStepMs > 10.0) p.Problem(
            "a manager action took " + std::to_string(st.maxStepMs) +
            " ms on the game thread (budget 10 in debug)");
        End(s);
    }

    void TestCrashReporter()
    {
        Step &s = Begin("Crash reporter");
        Probe p(s);
        namespace fs = std::filesystem;

        // 1. A report from a real (caught) exception: written, with what and where, without ending the game
        {
            diag::ExpectedFault expected; // Not a crash for the crash logger (it would flag the run)
            if (!crash_test::Fault()) p.Problem("the test fault didn't fault");
        }
        EXCEPTION_POINTERS ep{&crash_test::g_record, &crash_test::g_context};
        // With a minidump: written by the helper process (loader/crashdump/), from outside the running game. From inside,
        // dbghelp deadlocked here (the report written, the .dmp left at 0 bytes, the game frozen).
        const std::wstring report = mirage::crash::WriteReport(&ep, "self-test (not a real crash)");
        if (report.empty()) p.Problem("no report was written");
        else
        {
            const std::string text = mirage::crash::ReadReport(fs::path(report));
            for (const char *part: {
                     "What: access violation", "Where: Mirage.dll+", "Access: writing 0x00000010", "Call stack",
                     "Modules ("
                 })
                if (text.find(part) == std::string::npos) p.Problem(
                    std::string("the report has no \"") + part + "\"");
            std::error_code ec;
            const auto dumpSize = fs::file_size(fs::path(report).replace_extension(".dmp"), ec);
            if (ec || dumpSize < 64 * 1024) p.Problem(
                "no minidump next to the report (the helper mirage_crashdump.exe)");
            s.notes.push_back(
                "report: " + fs::path(report).filename().string() + ", " + std::to_string(text.size()) +
                " bytes; minidump " + std::to_string(ec ? 0 : dumpSize / 1024) + " KB");
        }

        // 1b. The crash handler's analysis in the report: named frames (Mirage.dll has its PDB next to it), the
        // UnrealScript stack's section, the code at the crash; and the same analysis in the crash window's preview
        if (!report.empty())
        {
            const std::string text = mirage::crash::ReadReport(fs::path(report), 256 * 1024);
            for (const char *part: {
                     "Thread: ", "UnrealScript call stack:", "Code at the crash:", "=> ", "Registers:"
                 })
                if (text.find(part) == std::string::npos) p.Problem(
                    std::string("the report has no \"") + part + "\" (the analysis)");
            crashhandler::Analysis a;
            if (!mirage::crash::LastAnalysis(a)) p.Problem("the reporter kept no analysis");
            else
            {
                const bool pdb = fs::exists(paths::Dir() / "Mirage.pdb");
                // Named from the PDB: crash_test::Fault in a debug build. An optimized one folds identical functions together
                // (/OPT:ICF), so the address may carry another function's name there: a name is what is checked.
#ifdef NDEBUG
                const bool named = !a.frames.empty() && !a.frames.front().symbol.empty();
#else
                const bool named = !a.frames.empty() && a.frames.front().symbol.find("Fault") != std::string::npos;
#endif
                if (pdb && !named)
                    p.Problem("the faulting frame isn't named from the PDB: " + (a.frames.empty()
                                  ? std::string("no frames")
                                  : a.frames.front().Full()));
                if (a.disasm.empty() || std::none_of(a.disasm.begin(), a.disasm.end(),
                                                     [](const crashhandler::DisasmLine &l) { return l.current; }))
                    p.Problem("no disassembly at the fault");
                if (a.findings.empty()) p.Problem(
                    "no possible cause for a write to 0x10 (the null pointer analyzer)");
                s.notes.push_back(
                    "analysis: " + a.where.Full() + ", " + std::to_string(a.frames.size()) + " frames, " +
                    std::to_string(a.findings.size()) + " finding(s)");
                crashhandler::window::Preview(a, report);
                if (!WaitFor(5.0, [] { return crashhandler::window::PreviewFrames() >= 3; }))
                    p.Problem("the crash window's preview didn't draw");
                crashhandler::window::ClosePreview();
            }
            std::error_code ec;
            fs::remove(fs::path(report), ec);
            fs::remove(fs::path(report).replace_extension(".dmp"), ec);
        }

        // 1b'. Names for the game's code: an address a little into a native function is named after it (the table the
        // crash handler builds from the native UFunctions on the game thread)
        {
            std::string expected, got;
            OnGameThread([&]
            {
                crashhandler::symbols::Refresh();
                const int funcOffset = mirage::hooks::FuncOffset();
                auto *fn = game::FindObject<Classes::UFunction>("Function Engine.Actor.Trace");
                if (!fn || funcOffset <= 0) return;
                const std::uint32_t func = *reinterpret_cast<const std::uint32_t *>(
                    reinterpret_cast<const char *>(fn) + funcOffset);
                expected = "Actor.execTrace";
                got = crashhandler::symbols::Describe(func + 0x10).Full();
            });
            if (expected.empty()) p.Problem(
                "Engine.Actor.Trace or UFunction::Func wasn't found (the engine names can't be checked)");
            else if (got.find(expected) == std::string::npos) p.Problem(
                "the game's code isn't named after its native function: " + got);
            else s.notes.push_back("engine names: " + got);
        }

        // 1c. A real crash on a thread of its own: the crash window comes up over the running game, "End this thread" ends
        // that thread, and the game goes on. No minidump for it (it would only slow the run).
        {
            p.Expect("Crash in the menu"); // The crash logger sees the fault first (it is in this DLL)
            p.Expect("the crashed thread"); // The reporter's warning that the thread ended
            mirage::crash::SetFatalDump(false);
            mirage::crash::SetUnattended(false); // This check answers the window itself
            HANDLE t = CreateThread(nullptr, 0, &crash_test::CrashingThread, nullptr, 0, nullptr);
            if (!t) p.Problem("the crashing thread didn't start");
            else
            {
                if (!WaitFor(20.0, []
                {
                    return crashhandler::window::Showing() && crashhandler::window::FramesDrawn() >= 3;
                }))
                    p.Problem("the crash window didn't come up for a crashed thread");
                crashhandler::window::Choose(crashhandler::window::Action::EndThread);
                if (WaitForSingleObject(t, 10000) != WAIT_OBJECT_0) p.Problem("the crashed thread didn't end");
                else
                {
                    DWORD code = 0;
                    GetExitCodeThread(t, &code);
                    if (code != EXCEPTION_ACCESS_VIOLATION) p.Problem(
                        fmt::format("the crashed thread ended with 0x{:X}", code));
                }
                CloseHandle(t);
                if (crashhandler::window::Showing()) p.Problem("the crash window is still up");
                crashhandler::Analysis a;
                if (mirage::crash::LastAnalysis(a))
                {
                    if (a.threadName.find("mirage self-test crash") == std::string::npos)
                        p.Problem("the crashed thread isn't named: " + a.threadName);
                    s.notes.push_back(
                        "crash window: " + std::to_string(crashhandler::window::FramesDrawn()) + " frames, " + a.
                        threadName);
                }
                const auto before = Ticks();
                WaitTicks(5);
                if (Ticks() == before) p.Problem("the game stopped after the crashed thread ended");
            }
            mirage::crash::SetFatalDump(true);
            mirage::crash::SetUnattended(true);
        }

        // 2. The event bus and the background tasks, through the game's dispatchers
        std::atomic<bool> onGame{false};
        const DWORD gameThread = []
        {
            DWORD id = 0;
            OnGameThread([&] { id = GetCurrentThreadId(); });
            return id;
        }();
        struct SelfTestPing
        {
            int n;
        };
        auto sub = events::Bus().Subscribe<SelfTestPing>(
            [&](const SelfTestPing &) { onGame = GetCurrentThreadId() == gameThread; },
            {.where = events::Where::GameThread, .owner = "self-test"});
        events::Bus().Publish(SelfTestPing{1});
        if (!WaitFor(3.0, [&] { return onGame.load(); })) p.Problem(
            "a game-thread event handler didn't run on the game thread");
        auto task = tasks::Run([] { return GetCurrentThreadId(); }, {.name = "self-test"});
        std::atomic<bool> continued{false};
        task.Then([&](const DWORD &) { continued = GetCurrentThreadId() == gameThread; }, tasks::On::GameThread);
        if (!task.Wait(5.0) || !task.Ok()) p.Problem("a background task didn't finish: " + task.Error());
        else if (*task.Result() == gameThread) p.Problem("the background task ran on the game thread");
        if (!WaitFor(3.0, [&] { return continued.load(); })) p.Problem(
            "the task's continuation didn't run on the game thread");
        const auto ts = tasks::Snapshot();
        s.notes.push_back(
            std::to_string(ts.workers) + " task workers, " + std::to_string(ts.completed) + " tasks done");

        // 3. The reflection path cache: the same reads, parsed every time against cached (measured on the game thread)
        double uncachedUs = 0.0, cachedUs = 0.0;
        bool same = true;
        OnGameThread([&]
        {
            auto *pawn = game::Pawn();
            if (!pawn) return;
            const char *paths[] = {"Location.Z", "Velocity.X", "Rotation.Yaw", "Health", "Controller.Location.X"};
            constexpr int kRounds = 2000;
            for (int pass = 0; pass < 2; ++pass)
            {
                mirage::reflect::SetPathCache(pass == 1);
                const auto t0 = clk::Now();
                for (int r = 0; r < kRounds; ++r)
                    for (const char *path: paths)
                    {
                        const auto v = mirage::reflect::Resolve(pawn->Class, pawn, path);
                        if (!v && r == 0) same = false;
                    }
                (pass ? cachedUs : uncachedUs) = clk::Micros(clk::Now() - t0) / (kRounds * 5.0);
            }
            // The same answers both ways
            for (const char *path: paths)
            {
                mirage::reflect::SetPathCache(false);
                const auto a = mirage::reflect::Resolve(pawn->Class, pawn, path);
                mirage::reflect::SetPathCache(true);
                const auto b = mirage::reflect::Resolve(pawn->Class, pawn, path);
                if (a.address != b.address || a.member != b.member) same = false;
            }
            mirage::reflect::SetPathCache(true);
        });
        if (!same) p.Problem("the path cache resolved a path differently from parsing it");
        char line[160];
        std::snprintf(line, sizeof line, "path resolve: %.3f us parsed, %.3f us cached (%.1fx)", uncachedUs,
                      cachedUs,
                      cachedUs > 0 ? uncachedUs / cachedUs : 0.0);
        s.notes.push_back(line);
        if (cachedUs > uncachedUs) p.Problem("the path cache is slower than parsing");
        End(s);
    }
} // namespace selftest::detail
#endif
