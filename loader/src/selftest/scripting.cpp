#include "selftest/harness.h"

#if MIRAGE_GAME
#include "core/setting.h"
#include "game/object_query.h"
#include "game/player_state.h"
#include "game/uobject.h"
#include "runtime/engine/call.h"
#include "runtime/engine/inject.h"
#include "runtime/engine/natives.h"
#include "runtime/engine/reflect.h"
#include "runtime/engine/script_patch.h"
#include "runtime/lua/repl.h"
#include "runtime/mods/mod_game.h"
#include "runtime/mods/mod_profile.h"
#include "runtime/mods/mods.h"
#include "util/float_util.h"

#include <spdlog/spdlog.h>

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace selftest::detail
{
    void TestMirageScriptPatch()
    {
        Step &s = Begin("Mirage script patch");
        Probe p(s);
        Module *m = modules::Find("Higher Jumps");
        if (!m)
        {
            p.Problem("the Higher Jumps module (examples/mods/higher-jumps) is missing");
            p.Check(1, true);
            End(s);
            return;
        }
        Classes::UStruct *fn = nullptr;
        OnGameThread([&] { fn = mirage::scripts::Find("TdGame.TdMove_Jump.StartMove"); });
        if (!fn)
        {
            p.Problem("TdGame.TdMove_Jump.StartMove wasn't found");
            p.Check(1, true);
            End(s);
            return;
        }
        const auto patched = [&]
        {
            bool on = false;
            OnGameThread([&] { on = mirage::scripts::Patched(fn); });
            return on;
        };
        const auto set = [&](bool on)
        {
            OnRenderThread([m, on] { m->SetEnabled(on); });
            WaitTicks(10); // The mod patches or restores on its next tick
        };
        const auto jump = [] { return StandingJump(); };

        OnGameThread([] { player_state::Save(); });
        set(false);
        if (patched()) p.Problem("off: the function is still patched");
        const float before = jump();
        set(true);
        if (!patched()) p.Problem("on: the function wasn't patched (the mod's log says why)");
        const float on = jump();
        set(false);
        if (patched()) p.Problem("off again: the function is still patched");
        const float after = jump();
        OnGameThread([] { player_state::Load(); });
        WaitGrounded();

        char line[200];
        std::snprintf(line, sizeof line,
                      "standing jump: %.0f units high, %.0f with the patch (x%.2f), %.0f after it",
                      before, on, before > 0 ? on / before : 0.0, after);
        s.notes.push_back(line);
        if (before <= 10.f) p.Problem("the player didn't jump (" + std::to_string(before) + " units)");
        else
        {
            if (on < before * 1.6f) p.Problem(
                "with the patch the jump isn't higher enough: " + std::to_string(on) + " vs " + std::to_string(
                    before));
            if (std::abs(after - before) > before * 0.15f)
                p.Problem(
                    "after the patch the jump is " + std::to_string(after) + ", not the " + std::to_string(before) +
                    " of before");
        }
        set(true); // As the player would have it
        p.Check(1, true);
        End(s);
    }

    // Script injection (step 11), the mechanism: Core.Object.FPctByRange (Value - InMin) / (InMax - InMin) called directly.
    // An injection at its head changes a parameter, one returns early with its own value, two at one place run by priority,
    // and with none left the bytecode is the original again, byte for byte. Then what an injection costs a call, next to a
    // function hook doing the same nothing.
    void TestScriptInjection()
    {
        Step &s = Begin("Mirage script injection");
        Probe p(s);
        namespace inj = mirage::inject;
        std::string why = "not run";
        bool ready = false;
        OnGameThread([&] { ready = inj::Ready(&why); });
        if (!ready)
        {
            p.Problem("injection isn't available: " + why);
            End(s);
            return;
        }
        const char *kFunction = "Core.Object.FPctByRange";
        Classes::UStruct *fn = nullptr;
        const auto bytes = [&]
        {
            std::vector<std::uint8_t> out;
            OnGameThread([&]
            {
                const auto *data = *reinterpret_cast<std::uint8_t * const*>(&fn->Script);
                const std::int32_t count = *reinterpret_cast<const std::int32_t *>(
                    reinterpret_cast<const std::uint8_t *>(&fn->Script) + 4);
                out.assign(data, data + count);
            });
            return out;
        };
        OnGameThread([&]
        {
            fn = mirage::scripts::Find(kFunction);
            // What the Lua milestone works on: its tokens in the log
            if (auto *jumpFn = mirage::scripts::Find("TdGame.TdMove_Jump.StartMove"))
            {
                UnrealLib::Script sc;
                std::string e;
                if (mirage::scripts::Read(jumpFn, sc, &e)) spdlog::info(
                    "Self-test: StartMove:\n{}", mirage::scripts::Dump(sc));
            }
        });
        if (!fn)
        {
            p.Problem(std::string(kFunction) + " wasn't found");
            End(s);
            return;
        }
        const std::vector<std::uint8_t> original = bytes();
        // FPctByRange(v, 0, 10) on any object (it is static): v / 10
        const auto pct = [&](float value)
        {
            float out = -1.f;
            OnGameThread([&]
            {
                auto *pawn = game::Pawn();
                if (!pawn) return;
                mirage::call::Params prm(pawn, "FPctByRange");
                prm.Set("Value", value);
                prm.Set("InMin", 0.f);
                prm.Set("InMax", 10.f);
                if (mirage::call::Call(pawn, prm)) out = prm.GetFloat("ReturnValue");
            });
            return out;
        };
        const float plainResult = pct(5.f);
        if (std::fabs(plainResult - 0.5f) > 1e-4f) p.Problem(
            "FPctByRange(5, 0, 10) isn't 0.5 before any injection: " + std::to_string(plainResult));

        struct Ctx
        {
            std::vector<int> *order;
            int tag;
        };
        static std::vector<int> order;
        static Ctx high{&order, 1}, low{&order, 2}, early{&order, 3};
        const auto setValue = [](void *user, mirage::hooks::Call &call)
        {
            auto *c = static_cast<Ctx *>(user);
            c->order->push_back(c->tag);
            if (auto v = call.Param("Value")) *reinterpret_cast<float *>(v.address) = 9.f;
        };
        const auto record = [](void *user, mirage::hooks::Call &)
        {
            auto *c = static_cast<Ctx *>(user);
            c->order->push_back(c->tag);
        };
        const auto returnEarly = [](void *user, mirage::hooks::Call &call)
        {
            auto *c = static_cast<Ctx *>(user);
            c->order->push_back(c->tag);
            if (auto r = call.Param("ReturnValue")) *reinterpret_cast<float *>(r.address) = 42.f;
            call.skip = true;
        };

        // 1. Two at the head, by priority: the high one changes Value (5 -> 9), the low one runs after it
        int a = 0, b = 0, c = 0;
        std::string err;
        OnGameThread([&]
        {
            b = inj::Add(kFunction, "head", 0, +record, &low, "self-test", &err);
            a = inj::Add(kFunction, "head", 10, +setValue, &high, "self-test", &err);
        });
        if (!a || !b) p.Problem("injecting at the head: " + err);
        order.clear();
        const float changed = pct(5.f);
        if (std::fabs(changed - 0.9f) > 1e-4f) p.Problem(
            "a parameter changed at the head didn't change the result: " + std::to_string(changed));
        if (order != std::vector<int>{1, 2}) p.Problem("the two injections didn't run by priority (high first)");
        // 2. One that returns early with its own value, before every return
        OnGameThread([&] { c = inj::Add(kFunction, "return", 0, +returnEarly, &early, "self-test", &err); });
        if (!c) p.Problem("injecting before the returns: " + err);
        const float returned = pct(5.f);
        if (std::fabs(returned - 42.f) > 1e-4f) p.Problem(
            "an early return didn't return its value: " + std::to_string(returned));
        // 3. A point that matches nothing is refused and changes nothing
        int none = 0;
        OnGameThread([&]
        {
            none = inj::Add(kFunction, "before:NoSuchFunctionAnywhere", 0, +record, &low, "self-test", &err);
        });
        if (none) p.Problem("a point that matches nothing was accepted");
        // 4. All out: the original, byte for byte
        OnGameThread([&]
        {
            inj::Remove(c);
            inj::Remove(a);
            inj::Remove(b);
        });
        if (bytes() != original) p.Problem("with the injections removed the bytecode isn't the original");
        const float again = pct(5.f);
        if (std::fabs(again - 0.5f) > 1e-4f) p.Problem(
            "with the injections removed FPctByRange isn't 0.5 again: " + std::to_string(again));
        s.notes.push_back("FPctByRange: 2 at the head by priority, an early return, all removed: the original " +
                          std::to_string(original.size()) + " bytes");

        // 5. What a call costs: plain, with an injection that does nothing, with a hook that does nothing
        const auto empty = [](void *, mirage::hooks::Call &)
        {
        };
        const auto timeCalls = [&]
        {
            double best = 1e30;
            for (int round = 0; round < 3; ++round)
                OnGameThread([&]
                {
                    auto *pawn = game::Pawn();
                    if (!pawn) return;
                    mirage::call::Params prm(pawn, "FPctByRange");
                    prm.Set("Value", 5.f);
                    prm.Set("InMax", 10.f);
                    const auto t0 = std::chrono::steady_clock::now();
                    for (int i = 0; i < 2000; ++i) mirage::call::Call(pawn, prm);
                    best = std::min(
                        best, std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).
                              count() / 2000.0);
                });
            return best;
        };
        const double plain = timeCalls();
        int ci = 0;
        OnGameThread([&] { ci = inj::Add(kFunction, "head", 0, +empty, nullptr, "self-test", &err); });
        const double injected = timeCalls();
        OnGameThread([&] { inj::Remove(ci); });
        const int hi = mirage::hooks::Add(kFunction, mirage::hooks::When::Before, 0, +empty, nullptr, &err);
        const double hooked = timeCalls();
        mirage::hooks::Remove(hi);
        const double injCost = injected - plain, hookCost = hooked - plain;
        char line[200];
        std::snprintf(line, sizeof line, "a call: %.2f us; an empty injection adds %.2f us, an empty hook %.2f us",
                      plain, injCost, hookCost);
        s.notes.push_back(line);
        if (injCost > std::max(2.0 * hookCost, 0.5)) p.Problem(
            std::string("an injection costs more than twice a hook: ") + line);
        if (bytes() != original) p.Problem("after the cost test the bytecode isn't the original");

        // 6. Mod natives: "float(float)" doubles what FPctByRange returns (a script patch wraps its return value in the
        //    native), and "int(bool, byte, object, name)" called at its head receives True, 7, Self and a name
        namespace nat = mirage::natives;
        struct Got
        {
            int calls = 0;
            std::vector<MirageValue> args;
        };
        static Got got;
        got = {};
        const auto twice = [](void *, nat::Call &call)
        {
            call.result.type = MIRAGE_VALUE_FLOAT;
            call.result.f = call.args.empty() ? 0.f : call.args[0].f * 2.f;
        };
        const auto keep = [](void *, nat::Call &call)
        {
            ++got.calls;
            got.args = call.args;
            call.result.type = MIRAGE_VALUE_INT;
            call.result.i = 5;
        };
        std::string nerr;
        const int nTwice = nat::Register("self-test", "twice", "float(float)", +twice, nullptr, &nerr);
        const int nKeep = nat::Register("self-test", "keep", "int(bool, byte, object, name)", +keep, nullptr,
                                        &nerr);
        const int nAgain = nat::Register("self-test", "twice", "float(float)", +twice, nullptr, &nerr);
        if (!nTwice || !nKeep) p.Problem("registering natives: " + nerr);
        else
        {
            if (nAgain != nTwice) p.Problem("registering the same native again gave another index");
            if (nat::Register("self-test", "twice", "int(int)", +twice, nullptr, &nerr)) p.Problem(
                "a native's signature changed in a session");
            bool applied = false;
            Classes::UObject *pawnSeen = nullptr;
            OnGameThread([&]
            {
                pawnSeen = game::Pawn();
                UnrealLib::Script sc;
                if (!mirage::scripts::Read(fn, sc, &nerr)) return;
                using UnrealLib::TokenKind;
                for (const auto st: std::vector<std::uint32_t>(sc.statements))
                {
                    auto &ret = sc.tokens[st];
                    if (ret.kind != TokenKind::Return || ret.children.empty() || sc.tokens[ret.children[0]].kind ==
                        TokenKind::Nothing) continue;
                    UnrealLib::Token call;
                    call.kind = TokenKind::NativeFunction;
                    call.native_index = static_cast<std::uint16_t>(nTwice);
                    call.children = {ret.children[0]};
                    sc.tokens.push_back(call);
                    sc.tokens[st].children = {static_cast<std::uint32_t>(sc.tokens.size() - 1)};
                    break;
                }
                // keep(True, 7, Self, 'FPctByRange') as the first statement
                const auto add = [&](UnrealLib::Token t)
                {
                    for (std::size_t op = 0; op < mirage::scripts::Map().kinds.size(); ++op)
                        if (mirage::scripts::Map().kinds[op] == t.kind) t.opcode = static_cast<std::uint8_t>(op);
                    sc.tokens.push_back(t);
                    return static_cast<std::uint32_t>(sc.tokens.size() - 1);
                };
                UnrealLib::Token tTrue, tByte, tSelf, tName, tKeep;
                tTrue.kind = TokenKind::True;
                tByte.kind = TokenKind::ByteConst;
                tByte.byte_value = 7;
                tSelf.kind = TokenKind::Self;
                tName.kind = TokenKind::NameConst;
                tName.name.index = fn->Name.Index;
                tName.name.number = fn->Name.Number;
                tKeep.kind = TokenKind::NativeFunction;
                tKeep.native_index = static_cast<std::uint16_t>(nKeep);
                tKeep.children = {add(tTrue), add(tByte), add(tSelf), add(tName)};
                sc.statements.insert(sc.statements.begin(), sc.tokens.size());
                sc.tokens.push_back(tKeep);
                applied = mirage::scripts::Apply(fn, sc, "self-test", &nerr);
            });
            if (!applied) p.Problem("patching FPctByRange with the natives: " + nerr);
            const float doubled = pct(5.f);
            OnGameThread([&] { mirage::scripts::Restore(fn); });
            if (std::fabs(doubled - 1.f) > 1e-4f) p.Problem(
                "FPctByRange through the native 'twice' returned " + std::to_string(doubled) + ", not 1");
            if (got.calls != 1 || got.args.size() != 4) p.Problem(
                "the native 'keep' ran " + std::to_string(got.calls) + " times");
            else
            {
                const auto &g = got.args;
                if (g[0].type != MIRAGE_VALUE_BOOL || g[0].i != 1) p.Problem("keep's bool argument isn't True");
                if (g[1].i != 7) p.Problem("keep's byte argument is " + std::to_string(g[1].i) + ", not 7");
                if (reinterpret_cast<Classes::UObject *>(g[2].o) != pawnSeen) p.Problem(
                    "keep's object argument isn't Self");
                if (std::string(g[3].text) != "FPctByRange") p.Problem(
                    std::string("keep's name argument is '") + g[3].text + "'");
            }
            if (bytes() != original) p.Problem("after the natives' patch the bytecode isn't the original");
            s.notes.push_back(
                "natives " + std::to_string(nTwice) + " and " + std::to_string(nKeep) + ": FPctByRange(5, 0, 10) " +
                std::to_string(doubled) + " through 'twice', 'keep' got its 4 arguments");
        }
        nat::Release("self-test");
        End(s);
    }

    // Script injection (step 11), the milestone: two Lua mods (tests/mods/inject-a, inject-b) inject at one place in the
    // middle of TdGame.TdMove_Jump.StartMove. inject-a (priority 10) sets the local CurrentWeaponType to 1 before the branch
    // that picks BaseJumpZHeavy over BaseJumpZ, so a standing jump changes height; inject-b (priority 0) runs after it and
    // sees the 1. A hot reload of inject-a takes its injection out and puts it back; with both off the function is its
    // original bytecode again, byte for byte. Higher Jumps (a script patch of the same function) goes under the injections.
    void TestScriptInjectionMods()
    {
        Step &s = Begin("Mirage script injection (Lua)");
        Probe p(s);
        namespace mm = mirage::mods;
        Module *a = modules::Find("Inject A (Lua)");
        Module *b = modules::Find("Inject B (Lua)");
        Module *higher = modules::Find("Higher Jumps");
        Classes::UStruct *fn = nullptr;
        OnGameThread([&] { fn = mirage::scripts::Find("TdGame.TdMove_Jump.StartMove"); });
        if (!a || !b || !fn)
        {
            p.Problem(!fn
                          ? "TdGame.TdMove_Jump.StartMove wasn't found"
                          : "the Inject A / Inject B (Lua) modules are missing (tests/mods)");
            End(s);
            return;
        }
        const auto bytes = [&]
        {
            std::vector<std::uint8_t> out;
            OnGameThread([&]
            {
                const auto *data = *reinterpret_cast<std::uint8_t * const*>(&fn->Script);
                const std::int32_t count = *reinterpret_cast<const std::int32_t *>(
                    reinterpret_cast<const std::uint8_t *>(&fn->Script) + 4);
                out.assign(data, data + count);
            });
            return out;
        };
        const auto intOf = [](Module *m, const char *name)
        {
            auto *v = dynamic_cast<ctl::SliderInt *>(m->FindSetting(name));
            return v ? v->Get() : -2;
        };
        const auto setOn = [&](Module *m, bool on)
        {
            OnRenderThread([m, on] { m->SetEnabled(on); });
            WaitTicks(10); // They inject or remove on their next tick
        };
        const bool higherWas = higher && higher->Enabled();
        if (higher) setOn(higher, false);
        setOn(a, false);
        setOn(b, false);
        OnGameThread([] { player_state::Save(); });

        const std::vector<std::uint8_t> original = bytes();
        // Every jump from the same place (a standing jump's height depends on the floor under it: after Higher Jumps' jump
        // the player lands elsewhere): the state saved above, put back before each
        const auto jumpFromStart = []
        {
            OnGameThread([] { player_state::Load(); });
            WaitGrounded();
            return StandingJump();
        };
        const float normal = jumpFromStart();

        setOn(b, true);
        setOn(a, true);
        if (bytes() == original) p.Problem(
            "with both on, StartMove's bytecode is unchanged (the mods' logs say why)");
        // A module's change lands on one of its ticks, which the scheduler may defer: wait for the change itself (who
        // patched StartMove, which injections it has; a rebuild numbers its sites anew, so the bytes differ each time)
        const auto patchedBy = [&]
        {
            std::string owner;
            OnGameThread([&] { owner = mirage::scripts::Owner(fn); });
            return owner;
        };
        const auto injectedBy = [](const char *mod)
        {
            for (const auto &i: mirage::inject::List())
                if (i.owner == mod && i.function.find("StartMove") != std::string::npos && i.places > 0) return
                        true;
            return false;
        };
        if (auto *seen = dynamic_cast<ctl::SliderInt *>(b->FindSetting("Seen"))) OnRenderThread([seen]
        {
            seen->Set(-1);
        });
        const int runsBefore = intOf(a, "Runs");
        const float heavy = jumpFromStart();
        if (intOf(a, "Runs") <= runsBefore) p.Problem("inject-a's callback didn't run during the jump");
        if (intOf(b, "Seen") != 1) p.Problem(
            "inject-b saw CurrentWeaponType " + std::to_string(intOf(b, "Seen")) + ", not inject-a's 1 (order)");

        // Higher Jumps patches the same function: under the injections, both apply
        float both = -1.f;
        if (higher)
        {
            setOn(higher, true);
            if (!WaitFor(10.0, [&] { return patchedBy() == "higher-jumps"; })) p.Problem(
                "Higher Jumps didn't patch under the injections");
            both = jumpFromStart();
            setOn(higher, false);
            if (!WaitFor(10.0, [&] { return patchedBy() != "higher-jumps"; })) p.Problem(
                "Higher Jumps' patch stayed after it went off");
        }

        // Hot reload of inject-a: its injection out, the mod loaded again, its injection back on its next tick
        std::string reload = "timed out";
        OnGameThread([&] { reload = mm::Reload("inject-a"); }, 15.0);
        if (!reload.empty()) p.Problem("hot reload of inject-a: " + reload);
        Module *a2 = modules::Find("Inject A (Lua)");
        if (a2 && !a2->Enabled()) setOn(a2, true);
        if (!WaitFor(10.0, [&] { return injectedBy("inject-a"); })) p.Problem(
            "inject-a's injection didn't come back after its reload");
        if (auto *seen = dynamic_cast<ctl::SliderInt *>(b->FindSetting("Seen"))) OnRenderThread([seen]
        {
            seen->Set(-1);
        });
        const float reloaded = jumpFromStart();
        if (intOf(b, "Seen") != 1) p.Problem(
            "after inject-a's reload inject-b saw " + std::to_string(intOf(b, "Seen")) + ", not 1");

        setOn(a2 ? a2 : a, false);
        setOn(b, false);
        if (!WaitFor(10.0, [&] { return bytes() == original; })) p.Problem(
            "with both off again, StartMove isn't its original bytecode");
        const float after = jumpFromStart();
        OnGameThread([] { player_state::Load(); });
        WaitGrounded();
        if (higher && higherWas) setOn(higher, true);

        char line[240];
        std::snprintf(line, sizeof line,
                      "standing jump: %.0f, heavy by injection %.0f, with Higher Jumps under it %.0f, after inject-a's "
                      "reload %.0f, both off %.0f", normal, heavy, both, reloaded, after);
        s.notes.push_back(line);
        if (normal <= 10.f) p.Problem("the player didn't jump");
        else
        {
            if (std::fabs(heavy - normal) < normal * 0.05f) p.Problem(
                "the injected local didn't change the jump (" + std::string(line) + ")");
            // The injection back after the reload: the jump is the heavy one, not the normal one. Its exact height varies
            // more than the first heavy jump's (42-58 against 58 in runs), so the check is which of the two it is.
            if (std::fabs(reloaded - heavy) >= std::fabs(reloaded - normal)) p.Problem(
                "after the reload the jump isn't the injected one (" + std::string(line) + ")");
            if (std::fabs(after - normal) > normal * 0.1f) p.Problem("with both off the jump isn't the normal one");
            if (higher && both < heavy * 1.6f) p.Problem(
                "Higher Jumps under the injections didn't raise the injected jump");
        }
        End(s);
    }

    // Mod natives from Lua (tests/mods/native-lua): its module on, FPctByRange returns through the Lua function (halved);
    // a hot reload keeps the native's index; off, the original
    void TestNativesLua()
    {
        Step &s = Begin("Mirage natives (Lua)");
        Probe p(s);
        Module *m = modules::Find("Native (Lua)");
        if (!m)
        {
            p.Problem("the Native (Lua) module (tests/mods/native-lua) is missing");
            End(s);
            return;
        }
        const auto pct = [&]
        {
            float out = -1.f;
            OnGameThread([&]
            {
                auto *pawn = game::Pawn();
                if (!pawn) return;
                mirage::call::Params prm(pawn, "FPctByRange");
                prm.Set("Value", 5.f);
                prm.Set("InMax", 10.f);
                if (mirage::call::Call(pawn, prm)) out = prm.GetFloat("ReturnValue");
            });
            return out;
        };
        const auto index = [](Module *mod)
        {
            auto *v = mod ? dynamic_cast<ctl::SliderInt *>(mod->FindSetting("Index")) : nullptr;
            return v ? v->Get() : -1;
        };
        const auto setOn = [](Module *mod, bool on)
        {
            OnRenderThread([mod, on] { mod->SetEnabled(on); });
            WaitTicks(10);
        };
        setOn(m, true);
        const float on = pct();
        const int before = index(m);
        std::string reload = "timed out";
        OnGameThread([&] { reload = mirage::mods::Reload("native-lua"); }, 15.0);
        if (!reload.empty()) p.Problem("hot reload of native-lua: " + reload);
        Module *again = modules::Find("Native (Lua)");
        if (again && !again->Enabled()) setOn(again, true);
        WaitTicks(10);
        const float reloaded = pct();
        const int after = index(again);
        setOn(again ? again : m, false);
        const float off = pct();
        char line[200];
        std::snprintf(line, sizeof line,
                      "FPctByRange(5, 0, 10): %.3f through the Lua native %d, %.3f after a reload (native %d), %.3f off",
                      on, before, reloaded, after, off);
        s.notes.push_back(line);
        if (std::fabs(on - 0.25f) > 1e-4f) p.
                Problem(std::string("the Lua native didn't halve the result: ") + line);
        if (std::fabs(reloaded - 0.25f) > 1e-4f || after != before) p.Problem(
            std::string("after the reload: ") + line);
        if (std::fabs(off - 0.5f) > 1e-4f) p.Problem(std::string("off, FPctByRange isn't the original: ") + line);
        End(s);
    }

    // Step 27's mod evaluator: lines of Lua in profile-lua's own state. An
    // expression gives its value, a statement none, a global set by one line is there for the next, print is captured,
    // the game is reachable (mirage.pawn()), errors come back as Lua's message without stopping the mod, and the profiler
    // counts the lines.
    void TestConsole()
    {
        Step &s = Begin("Mirage console");
        Probe p(s);
        if (!modules::Find("Console")) p.Problem("the Console module is missing");
        struct Case
        {
            const char *code;
            bool ok;
            const char *value;
            const char *printed;
        };
        const Case cases[] = {
            {"1 + 2", true, "3", ""},
            {"selftestX = 41", true, "", ""},
            {"selftestX + 1", true, "42", ""},
            {"print('hi', 2)", true, "", "hi\t2\n"},
            {"mirage.pawn() ~= nil", true, "true", ""},
            {"error('boom')", false, "", ""},
            {"local t = {} ; t.x.y = 1", false, "", ""},
        };
        int passed = 0;
        for (const Case &c: cases)
        {
            mirage::mods::EvalResult r;
            OnGameThread([&] { r = mirage::mods::Eval("profile-lua", c.code); });
            const bool good = r.ok == c.ok && (!c.ok || (r.value == c.value && r.printed == c.printed)) &&
                              (c.ok || !r.error.empty());
            if (good) ++passed;
            else p.Problem(fmt::format("`{}`: ok {}, value \"{}\", printed \"{}\", error \"{}\"", c.code, r.ok,
                                       r.value, r.printed, r.error));
            if (!c.ok && std::string(c.code).find("boom") != std::string::npos && r.error.find("boom") ==
                std::string::npos)
                p.Problem("the error's message didn't come back: " + r.error);
        }
        s.notes.push_back(fmt::format("{} of {} lines as expected", passed, std::size(cases)));
        // The mod still runs after the errors, and its lines were profiled
        mirage::mods::EvalResult after;
        OnGameThread([&] { after = mirage::mods::Eval("profile-lua", "selftestX"); });
        if (after.value != "41") p.Problem(
            "profile-lua's state after the errors: selftestX is \"" + after.value + "\"");
        bool profiled = false;
        for (const auto &m: mirage::mods::profile::List())
            if (m.id == "profile-lua")
                for (const auto &c: m.callbacks)
                    profiled |= c.what == "console line" && c.calls >= std::size(cases);
        if (!profiled) p.Problem("the profiler didn't count the console lines");
        mirage::mods::EvalResult missing;
        OnGameThread([&] { missing = mirage::mods::Eval("no-such-mod", "1"); });
        if (missing.ok) p.Problem("a line ran in a mod that doesn't exist");
#if MIRAGE_GAME
        OnGameThread([&]
        {
            namespace repl = mirage::repl;
            auto *pawn = game::Pawn();
            if (!pawn)
            {
                p.Problem("the live console has no pawn");
                return;
            }
            const float baseline = pawn->GroundSpeed;
            const auto read = repl::Evaluate("mirage.pawn().GroundSpeed");
            const auto edit = repl::Evaluate("local p = mirage.pawn(); p.GroundSpeed = p.GroundSpeed + 13");
            if (!read.ok || !edit.ok || pawn->GroundSpeed != baseline + 13.f) p.Problem(
                "live console property read or edit failed");
            const auto failed = repl::Evaluate("mirage.pawn().GroundSpeed = 10; error('undo me')");
            if (failed.ok || pawn->GroundSpeed != baseline + 13.f) p.Problem(
                "a failed live console command did not roll back");
            if (!repl::Evaluate(":revert").ok || pawn->GroundSpeed != baseline) p.Problem(
                "the live console could not undo its edit");
            repl::Close();
        });
#endif
        End(s);
    }
} // namespace selftest::detail
#endif
