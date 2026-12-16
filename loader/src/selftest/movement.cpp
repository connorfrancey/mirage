#include "selftest/harness.h"

#if MIRAGE_GAME
#include "core/setting.h"
#include "game/object_cache.h"
#include "gui.h"
#include "game/object_query.h"
#include "game/uobject.h"
#include "paths.h"
#include "runtime/actions.h"
#include "runtime/anim/anim.h"
#include "runtime/anim/moves.h"
#include "runtime/engine/call.h"
#include "runtime/engine/engine_calls.h"
#include "runtime/engine/reflect.h"
#include "runtime/engine/symbols.h"
#include "runtime/mods/mod_game.h"
#include "runtime/mods/mod_world.h"
#include "runtime/mods/mods.h"
#include "util/float_util.h"
#include "util/glz_compat.h"
#if MIRAGE_FEATURE_ANIMATION_BROWSER
#include "features/misc/animation_browser.h"
#endif
#if MIRAGE_FEATURE_TAS
#include "tas/tas.h"
#endif

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

namespace selftest::detail
{
    using jc::json;
    namespace
    {
        std::string DoubleJumpShared(const char *key)
        {
            char v[64]{};
            mirage::mods::game_api::ShareGet("double-jump", key, v, sizeof v);
            return v;
        }

        struct JumpRun
        {
            float height = 0.f;
            std::vector<int> states;
            bool walking = false; // Back on the ground in the game's walking move
        };

        // A jump (the player's own jump key, a tap), then `actionKey` tapped at its top (rising no more)
        JumpRun JumpThenPress(const std::string &jumpKey, const std::string &actionKey)
        {
            JumpRun r;
            WaitGrounded();
            float startZ = 0.f, topZ = 0.f;
            OnGameThread([&]
            {
                if (auto *pawn = game::Pawn()) startZ = topZ = pawn->Location.Z;
            });
            bool pressed = false;
            const auto sample = [&]
            {
                auto *pawn = game::Pawn();
                if (!pawn) return;
                topZ = std::max(topZ, pawn->Location.Z);
                const int st = static_cast<int>(pawn->MovementState.GetValue());
                if (r.states.empty() || r.states.back() != st) r.states.push_back(st);
            };
            HoldKey(jumpKey, 0.05, sample);
            const double t0 = GameSeconds();
            while (!g_aborted && GameSeconds() - t0 < 3.0)
            {
                bool apex = false, down = false;
                OnGameThread([&]
                {
                    sample();
                    if (auto *pawn = game::Pawn())
                    {
                        apex = !pressed && pawn->Location.Z > startZ + 20.f && pawn->Velocity.Z <= 0.f;
                        down = pressed && pawn->Physics == Classes::EPhysics::PHYS_Walking;
                    }
                }, 1.0);
                if (apex)
                {
                    pressed = true;
                    HoldKey(actionKey, 0.05, sample);
                }
                if (down) break;
                WaitTicks(1);
            }
            WaitGrounded();
            WaitTicks(5);
            OnGameThread([&]
            {
                sample();
                if (auto *pawn = game::Pawn())
                    r.walking = pawn->Physics == Classes::EPhysics::PHYS_Walking && pawn->MovementState ==
                                Classes::EMovement::MOVE_Walking;
            });
            r.height = topZ - startZ;
            return r;
        }
    } // namespace

    void TestMovementTuning()
    {
        Step &s = Begin("Mirage movement tuning");
        Probe p(s);
        Module *m = modules::Find("Movement Tuning (test)");
        if (!m)
        {
            p.Problem("the Movement Tuning (test) module is missing (tests/mods/movement-tuning)");
            End(s);
            return;
        }
        struct Value
        {
            const char *move; // A TdMove class in the pawn's Moves, or nullptr: the pawn itself
            const char *property;
            float tuned;
        };
        const Value values[] = {
            {"TdMove_Jump", "BaseJumpZ", 945.f}, {"TdMove_Jump", "JumpAddXY", 300.f},
            {nullptr, "SprintVelocity", 900.f}, {nullptr, "RunVelocity", 700.f},
            {"TdMove_WallRun", "WallRunningMinSpeed", 150.f}
        };
        // The live values: the player's move objects (TdPawn.Moves) and pawn
        const auto read = [&]
        {
            std::vector<float> out(std::size(values), -1.f);
            OnGameThread([&]
            {
                auto *pawn = static_cast<Classes::ATdPawn *>(game::Pawn());
                if (!pawn) return;
                for (std::size_t i = 0; i < std::size(values); ++i)
                {
                    Classes::UObject *o = pawn;
                    if (values[i].move)
                    {
                        o = nullptr;
                        for (std::size_t k = 0; k < pawn->Moves.Num(); ++k)
                            if (auto *mv = pawn->Moves[k];
                                mv && mv->Class && mv->Class->GetName() == values[i].move) o = mv;
                    }
                    if (o) out[i] = mirage::reflect::GetFloat(
                               mirage::reflect::Resolve(o->Class, o, values[i].property));
                }
            });
            return out;
        };
        const auto set = [&](bool on)
        {
            OnRenderThread([m, on] { m->SetEnabled(on); });
            return WaitFor(5.0, [&]
            {
                const auto now = read();
                return on ? now[0] == values[0].tuned : now[0] != values[0].tuned;
            });
        };
        // Every jump from the same place: only the player's location put back (a save state would put the move objects'
        // properties back too, the tuning with them)
        Classes::FVector start{};
        const auto jump = [&]
        {
            OnGameThread([&]
            {
                if (auto *pawn = game::Pawn())
                {
                    pawn->Location = start;
                    pawn->Velocity = Classes::FVector{};
                }
            });
            WaitGrounded();
            return StandingJump();
        };
        set(false);
        WaitGrounded();
        OnGameThread([&] { if (auto *pawn = game::Pawn()) start = pawn->Location; });
        const std::vector<float> game = read();
        const float normal = jump();

        if (!set(true)) p.Problem("the mod's values didn't reach the player's move objects");
        const std::vector<float> tuned = read();
        for (std::size_t i = 0; i < std::size(values); ++i)
            if (tuned[i] != values[i].tuned)
                p.Problem(fmt::format("on: {}.{} is {}, not the mod's {}",
                                      values[i].move ? values[i].move : "TdPlayerPawn",
                                      values[i].property, tuned[i], values[i].tuned));
        MirageMovement mv{};
        mv.size = sizeof mv;
        int got = 0;
        OnGameThread([&] { got = mirage::mods::game_api::MovementGet(&mv); });
        if (!got || !mv.move_object) p.Problem("movement_get didn't report the player's move");
        const float high = jump();

        set(false);
        const std::vector<float> back = read();
        for (std::size_t i = 0; i < std::size(values); ++i)
            if (back[i] != game[i])
                p.Problem(fmt::format("off: {}.{} is {}, not the game's {}",
                                      values[i].move ? values[i].move : "TdPlayerPawn",
                                      values[i].property, back[i], game[i]));
        const float after = jump();

        // A jump's height goes with its upward speed squared: the mod's 945 against the game's BaseJumpZ
        const float expected = game[0] > 0.f
                                   ? normal * (values[0].tuned / game[0]) * (values[0].tuned / game[0])
                                   : 0.f;
        s.notes.push_back(fmt::format(
            "standing jump: {:.0f} (BaseJumpZ {:.0f}), tuned {:.0f} (expected about {:.0f}), off again "
            "{:.0f}; movement_get: move {}, previous {}, physics {}", normal, game[0], high, expected,
            after, mv.move, mv.previous_move, mv.physics));
        if (normal <= 10.f) p.Problem("the player didn't jump");
        else
        {
            if (high < expected * 0.75f || high > expected * 1.25f)
                p.Problem(fmt::format("tuned, the jump reached {:.0f}, not about {:.0f}", high, expected));
            if (std::fabs(after - normal) > normal * 0.1f) p.Problem(
                fmt::format("off again, the jump is {:.0f}, not {:.0f}", after, normal));
        }
        WaitGrounded();
        // The transition record (movement_transitions): the jumps above are in it, named from the engine's EMovement
        {
            std::string text(mirage::mods::game_api::MovementTransitions(nullptr, 0) + 1, '\0');
            text.resize(std::min<std::size_t>(
                mirage::mods::game_api::MovementTransitions(text.data(), static_cast<std::uint32_t>(text.size())),
                text.size() - 1));
            const json list = jc::parse(text);
            int jumps = 0, named = 0;
            std::string sample;
            for (const auto &t: jc::items(list))
            {
                const std::string to = jc::value(t, "to_name", "");
                named += !to.empty();
                if (to == "MOVE_Jump")
                {
                    ++jumps;
                    if (sample.empty()) sample = jc::value(t, "from_name", "") + " -> " + to + fmt::format(
                                                     " (tick {})", jc::value(t, "tick", 0ull));
                }
            }
            const std::size_t total = list.is_array() ? list.size() : 0;
            s.notes.push_back(fmt::format("transition record: {} entries, {} named, {} into MOVE_Jump (e.g. {})",
                                          total, named, jumps, sample));
            if (jumps < 3) p.Problem(
                fmt::format("the transition record has {} jumps, not the 3 jumped here", jumps));
            if (named != static_cast<int>(total)) p.Problem("some transitions have no move name");
        }
        p.Check(1, true);
        End(s);
    }

    void TestCustomMoveProbe()
    {
        Step &s = Begin("Mirage custom move (probe)");
        Probe p(s);
        constexpr int kSlot = 58;
        WaitPlayerReady(10.0);
        WaitGrounded();
        const float single = StandingJump();
        std::string jumpKey;
        Classes::UObject *original = nullptr;
        Classes::UObject *made = nullptr;
        std::string setup;
        OnGameThread([&]
        {
            jumpKey = KeyFor(game::Controller(), "GBA_Jump", "SpaceBar");
            auto *pawn = game::Pawn();
            if (!pawn) return;
            setup = fmt::format("{} moves, {} move classes; slot {}: class {}, object {}", pawn->Moves.Num(),
                                pawn->MoveClasses.Num(), kSlot,
                                kSlot < static_cast<int>(pawn->MoveClasses.Num()) && pawn->MoveClasses[kSlot]
                                    ? pawn->MoveClasses[kSlot]->GetName()
                                    : "None",
                                kSlot < static_cast<int>(pawn->Moves.Num()) && pawn->Moves[kSlot]
                                    ? pawn->Moves[kSlot]->GetName()
                                    : "None");
            if (kSlot >= static_cast<int>(pawn->Moves.Num())) return;
            using Fn = Classes::UObject*(__cdecl*)(Classes::UClass *, Classes::UObject *, int, int, std::uint32_t,
                                                   std::uint32_t,
                                                   Classes::UObject *, void *, Classes::UObject *, void *);
            auto construct = reinterpret_cast<Fn>(mirage::symbols::Find("StaticConstructObject"));
            if (!construct) return;
            made = construct(Classes::UTdMove_Falling::StaticClass(), pawn, 0, 0, 0, 0, nullptr, nullptr, nullptr,
                             nullptr);
            if (!made) return;
            static_cast<Classes::UTdMove *>(made)->PawnOwner = pawn;
            original = pawn->Moves[kSlot];
            pawn->Moves[kSlot] = static_cast<Classes::UTdMove *>(made);
        });
        s.notes.push_back(setup);
        if (!made)
        {
            p.Problem("the move object couldn't be made or the slot isn't there: " + setup);
            End(s);
            return;
        }

        // The jump; at its top (rising no more) the slot's move with 600 u/s up
        float startZ = 0.f, topZ = 0.f;
        OnGameThread([&]
        {
            if (auto *pawn = game::Pawn()) startZ = topZ = pawn->Location.Z;
        });
        std::vector<int> states;
        bool switched = false, setOk = false;
        const auto sample = [&]
        {
            auto *pawn = game::Pawn();
            if (!pawn) return;
            topZ = std::max(topZ, pawn->Location.Z);
            const int st = static_cast<int>(pawn->MovementState.GetValue());
            if (states.empty() || states.back() != st) states.push_back(st);
            if (!switched && pawn->Location.Z > startZ + 20.f && pawn->Velocity.Z <= 0.f)
            {
                switched = true;
                pawn->Velocity.Z = 600.f;
                setOk = mirage::engine::SetMove(pawn, static_cast<Classes::EMovement>(kSlot));
                const int now = static_cast<int>(pawn->MovementState.GetValue());
                if (states.back() != now) states.push_back(now);
                if (pawn->Velocity.Z < 600.f) pawn->Velocity.Z = 600.f; // StartMove may have set its own
            }
        };
        HoldKey(jumpKey, 0.05, sample);
        const double t0 = GameSeconds();
        while (!g_aborted && GameSeconds() - t0 < 3.0)
        {
            OnGameThread(sample, 1.0);
            bool down = false;
            OnGameThread([&]
            {
                if (auto *pawn = game::Pawn()) down = pawn->Physics == Classes::EPhysics::PHYS_Walking && switched;
            });
            if (down) break;
            WaitTicks(1);
        }
        WaitGrounded();
        WaitTicks(10);
        int endState = -1, physics = -1;
        OnGameThread([&]
        {
            if (auto *pawn = game::Pawn())
            {
                endState = static_cast<int>(pawn->MovementState.GetValue());
                physics = static_cast<int>(pawn->Physics.GetValue());
            }
        });
        std::string path;
        for (int x: states) path += (path.empty() ? "" : " > ") + std::to_string(x);
        s.notes.push_back(fmt::format(
            "single jump {:.0f}; with the slot's move at the top: SetMove {} , moves {}, height {:.0f}; landed in move {} "
            "(physics {})", single, setOk, path, topZ - startZ, endState, physics));
        if (!setOk) p.Problem("SetMove to the slot was refused");
        else if (std::find(states.begin(), states.end(), kSlot) == states.end()) p.Problem(
            "the player never was in the slot's move");
        if (topZ - startZ < single + 100.f) p.Problem(
            fmt::format("the double jump got {:.0f} high, not well over the single {:.0f}", topZ - startZ, single));
        if (endState == kSlot || physics != static_cast<int>(Classes::EPhysics::PHYS_Walking))
            p.Problem("the move didn't hand over to the game's moves on landing");

        // The slot put back: the jump as before
        OnGameThread([&]
        {
            if (auto *pawn = game::Pawn()) pawn->Moves[kSlot] = static_cast<Classes::UTdMove *>(original);
        });
        const float again = StandingJump();
        s.notes.push_back(fmt::format("slot {} put back: a jump {:.0f} (before {:.0f})", kSlot, again, single));
        if (std::fabs(again - single) > 5.f) p.Problem("the jump isn't the same after the slot was put back");
        p.Check(1, true);
        End(s);
    }

    void TestCustomMove()
    {
        Step &s = Begin("Mirage custom move");
        Probe p(s);
        Module *m = modules::Find("Double Jump (test)");
        if (!m)
        {
            p.Problem("the Double Jump (test) module is missing (tests/mods/double-jump)");
            End(s);
            return;
        }
        WaitPlayerReady(10.0);
        std::string jumpKey;
        OnGameThread([&] { jumpKey = KeyFor(game::Controller(), "GBA_Jump", "SpaceBar"); });
        const std::string actionKey = "SpaceBar"; // The mod's [actions.double_jump] key
        const auto num = [](const char *k)
        {
            return static_cast<int>(util::ParseFloatOr(DoubleJumpShared(k).c_str(), 0.f));
        };
        const auto path = [](const JumpRun &r)
        {
            std::string t;
            for (int x: r.states) t += (t.empty() ? "" : " > ") + std::to_string(x);
            return t;
        };

        // The game's own: the macro with the module off
        const JumpRun before = JumpThenPress(jumpKey, actionKey);
        const unsigned actionsBefore = mirage::actions::Delivered();

        OnRenderThread([m] { m->SetEnabled(true); });
        WaitFor(10.0, [&] { return num("move") > 0; });
        const int slot = num("move");
        if (slot <= 0)
        {
            p.Problem("the mod's move wasn't registered (the log says why)");
            OnRenderThread([m] { m->SetEnabled(false); });
            End(s);
            return;
        }
        mirage::moves::ResetStats();
        const JumpRun dj = JumpThenPress(jumpKey, actionKey);
        const auto cost = mirage::moves::Stats();
        const bool inMove = std::find(dj.states.begin(), dj.states.end(), slot) != dj.states.end();
        s.notes.push_back(fmt::format(
            "off: the macro jumps {:.0f} (moves {}); on: the mod's move in slot {}: {:.0f} high (moves {}), "
            "started {}, callbacks start {} tick {} stop {}, actions seen {} (refused on the ground {}), "
            "landed walking {}", before.height, path(before), slot, dj.height, path(dj),
            DoubleJumpShared("started"),
            num("starts"), num("ticks"), num("stops"), num("actions"), num("refused"), dj.walking));
        if (mirage::actions::Delivered() == actionsBefore) p.Problem(
            "no input action reached the mod (runtime/actions)");
        if (!inMove) p.Problem("the player never was in the mod's move");
        if (dj.height < before.height + 100.f)
            p.Problem(fmt::format("the double jump got {:.0f} high, not well over the single {:.0f}", dj.height,
                                  before.height));
        if (num("starts") != 1 || num("stops") != 1 || num("ticks") < 1)
            p.Problem(fmt::format("the move's callbacks: start {}, tick {}, stop {} (one start, ticks, one stop)",
                                  num("starts"), num("ticks"), num("stops")));
        if (!dj.walking) p.Problem("the move didn't hand over to the game's walking move on landing");
        s.notes.push_back("the move's animation as it started: '" + DoubleJumpShared("anim") + "'");
        s.notes.push_back(fmt::format(
            "the move's tick (the Lua callback): {} calls, {:.1f} us on average, {:.1f} us at most", cost.calls,
            cost.calls ? cost.totalUs / cost.calls : 0.0, cost.maxUs));
#ifdef NDEBUG
        if (cost.calls && cost.totalUs / cost.calls > 30.0) p.Problem(
            fmt::format("a Lua move's tick takes {:.1f} us (target 30)", cost.totalUs / cost.calls));
#endif
        if (DoubleJumpShared("anim") != "SpringBoardLeftLeg") p.Problem(
            "the move's animation wasn't playing as it started");

        // The action on another key (the mod manager's rebinding, saved in the mod's config.toml): SpaceBar no longer reaches
        // it, F does the double jump; put back on mod.toml's key
        const auto onKey = [](const char *key, int modifiers = 0)
        {
            for (const auto &[mod, action]: mirage::mods::ActionsForKey(key, modifiers))
                if (mod == "double-jump" && action == "double_jump") return true;
            return false;
        };
        const bool rebound = mirage::mods::SetActionKey("double-jump", "double_jump", "F");
        const bool spaceOff = !onKey("spacebar"), fOn = onKey("f");
        const JumpRun onF = JumpThenPress(jumpKey, "F");
        const bool fJumped = std::find(onF.states.begin(), onF.states.end(), slot) != onF.states.end();
        const bool chord = mirage::mods::SetActionKey("double-jump", "double_jump", "Ctrl+F") &&
                           !onKey("f") && onKey("f", keys::kCtrl);
        if (!chord) p.Problem("the action did not require its Ctrl modifier");
        mirage::mods::SetActionKey("double-jump", "double_jump", "");
        const bool back = onKey("spacebar") && !onKey("f");
        s.notes.push_back(fmt::format(
            "rebound to F: saved {}, SpaceBar off it {}, F on it {}; F at the top: {:.0f} high (moves {}); put back on "
            "SpaceBar {}", rebound, spaceOff, fOn, onF.height, path(onF), back));
        if (!rebound || !spaceOff || !fOn) p.Problem("the action couldn't be put on another key");
        else if (!fJumped) p.Problem("the action on F didn't start the move");
        if (!back) p.Problem("the action didn't go back to mod.toml's key");

        // Off: the same macro is the game's jump again, and the slot is empty
        OnRenderThread([m] { m->SetEnabled(false); });
        WaitFor(10.0, [] { return !DoubleJumpShared("reverted").empty(); });
        WaitTicks(3);
        bool slotEmpty = false;
        OnGameThread([&]
        {
            if (auto *pawn = game::Pawn())
                slotEmpty = slot < static_cast<int>(pawn->Moves.Num()) && !pawn->Moves[slot];
        });
        const JumpRun after = JumpThenPress(jumpKey, actionKey);
        s.notes.push_back(fmt::format(
            "off again (reverted {}): the macro jumps {:.0f} (moves {}); slot {} empty: {}",
            DoubleJumpShared("reverted"),
            after.height, path(after), slot, slotEmpty));
        if (std::fabs(after.height - before.height) > 5.f)
            p.Problem(fmt::format("off, the jump is {:.0f}, not the game's {:.0f}", after.height, before.height));
        if (std::find(after.states.begin(), after.states.end(), slot) != after.states.end()) p.Problem(
            "off, the player still got into the mod's move");
        if (!slotEmpty) p.Problem("the move's slot isn't empty after the revert");
        p.Check(1, true);
        End(s);
    }

    // Step 9 (the plan's step 23): the player's AnimSets listed (both meshes), a known sequence played on the full-body
    // slot through anim_play (the game's PlayCustomAnim): the slot reports it playing, its time runs, and it ends after its
    // length; a sequence the meshes don't have is refused; anim_stop stops a looping one.
    void TestAnimation()
    {
        Step &s = Begin("Mirage animation");
        Probe p(s);
        p.Expect("have no sequence"); // The missing sequence, asked for on purpose
        namespace ga = mirage::mods::game_api;
        WaitPlayerReady(10.0);
        WaitGrounded();
        MirageObject *pawn = nullptr;
        json sets;
        OnGameThread([&]
        {
            pawn = reinterpret_cast<MirageObject *>(game::Pawn());
            if (!pawn) return;
            std::string text(ga::AnimSets(pawn, nullptr, 0) + 1, '\0');
            text.resize(ga::AnimSets(pawn, text.data(), static_cast<uint32_t>(text.size())));
            sets = jc::parse(text);
        });
        if (!pawn || !sets.is_array())
        {
            p.Problem("no player, or anim_sets gave no JSON");
            End(s);
            return;
        }
        // What the meshes have; the sequence to play: the springboard's take-off when the player has it
        std::string summary, pick;
        float pickLength = 0.f;
        int total = 0;
        for (const auto &m: jc::items(sets))
        {
            int seqs = 0;
            std::string names;
            for (const auto &set: jc::items(m, "sets"))
            {
                seqs += static_cast<int>(jc::items(set, "sequences").size());
                names += (names.empty() ? "" : ", ") + jc::value(set, "name", std::string()) + " (" +
                        std::to_string(jc::items(set, "sequences").size()) + ")";
                for (const auto &q: jc::items(set, "sequences"))
                {
                    const std::string n = jc::value(q, "name", std::string());
                    if (n == "SpringBoardLeftLeg" || (pick.empty() && jc::value(q, "length", 0.f) > 0.3f))
                    {
                        if (pick != "SpringBoardLeftLeg")
                        {
                            pick = n;
                            pickLength = jc::value(q, "length", 0.f);
                        }
                    }
                }
            }
            total += seqs;
            summary += fmt::format("{}{}: {} sets, {} sequences [{}]", summary.empty() ? "" : "; ",
                                   jc::value(m, "mesh", std::string()),
                                   jc::items(m, "sets").size(), seqs, names);
        }
        s.notes.push_back(summary);
        // Each set's sequences against its package file, read with UnrealLib (here, off the game thread)
        std::string offline;
        for (const auto &m: jc::items(sets))
            for (const auto &set: jc::items(m, "sets"))
            {
                const std::string setPath = jc::value(set, "path", std::string());
                std::string why;
                const int fromFile = mirage::anim::ReadSetSequences(setPath, &why);
                // Mods' animations (runtime/anim/anim.h Install) are in the game's set but not in its file
                const int live = static_cast<int>(std::count_if(jc::items(set, "sequences").begin(),
                                                                jc::items(set, "sequences").end(),
                                                                [](const auto &q)
                                                                {
                                                                    return !jc::value(q, "custom", false);
                                                                }));
                offline += fmt::format("{}{}: {} in the game, {}", offline.empty() ? "" : "; ", setPath, live,
                                       fromFile >= 0 ? std::to_string(fromFile) + " in the file" : "file: " + why);
                if (fromFile >= 0 && fromFile != live) p.Problem(
                    fmt::format("{} has {} sequences in the game but {} in its file", setPath, live, fromFile));
            }
        s.notes.push_back("offline: " + offline);
        if (total == 0 || pick.empty())
        {
            p.Problem("the player's meshes list no sequences");
            End(s);
            return;
        }

        // Played: the slot reports it, its time runs, it ends after its length
        int played = 0;
        MirageAnimState st{};
        st.size = sizeof st;
        OnGameThread([&] { played = ga::AnimPlay(pawn, MIRAGE_ANIM_FULL_BODY, pick.c_str(), 1.f, 0.1f, 0.2f, 0); });
        WaitTicks(5);
        OnGameThread([&] { ga::AnimState(pawn, MIRAGE_ANIM_FULL_BODY, &st); });
        const bool startedOk = played == 1 && st.playing && pick == st.sequence;
        const float early = st.position;
        const double t0 = GameSeconds();
        bool ended = false;
        float latest = early;
        while (!g_aborted && GameSeconds() - t0 < pickLength + 1.5)
        {
            MirageAnimState now{};
            now.size = sizeof now;
            OnGameThread([&] { ga::AnimState(pawn, MIRAGE_ANIM_FULL_BODY, &now); });
            if (!now.playing || pick != now.sequence)
            {
                ended = true;
                break;
            }
            latest = now.position;
            WaitTicks(1);
        }
        const double took = GameSeconds() - t0;
        s.notes.push_back(fmt::format(
            "played {} ({:.2f} s long): anim_play {}, the slot plays '{}' at {:.2f} s, then at {:.2f} s; ended {} "
            "after {:.2f} s", pick, pickLength, played, st.sequence, early, latest, ended, took));
        if (!startedOk) p.Problem("the slot doesn't report the sequence playing after anim_play");
        if (latest <= early) p.Problem("the sequence's time didn't advance");
        if (!ended) p.Problem("the sequence didn't end after its length");

        // Refused: a sequence the meshes don't have
        int missing = -1;
        OnGameThread([&]
        {
            missing = ga::AnimPlay(pawn, MIRAGE_ANIM_FULL_BODY, "NoSuchSequenceAnywhere", 1.f, 0.1f, 0.1f, 0);
        });
        if (missing != 0) p.Problem("a sequence the meshes don't have wasn't refused");

        // A looping one, stopped
        int looped = 0, stopped = 0;
        MirageAnimState after{};
        after.size = sizeof after;
        OnGameThread([&]
        {
            looped = ga::AnimPlay(pawn, MIRAGE_ANIM_FULL_BODY, pick.c_str(), 1.f, 0.f, 0.f, MIRAGE_ANIM_LOOP);
        });
        const double t1 = GameSeconds();
        while (!g_aborted && GameSeconds() - t1 < pickLength + 0.3) WaitTicks(1);
        MirageAnimState looping{};
        looping.size = sizeof looping;
        OnGameThread([&]
        {
            ga::AnimState(pawn, MIRAGE_ANIM_FULL_BODY, &looping);
            stopped = ga::AnimStop(pawn, MIRAGE_ANIM_FULL_BODY, 0.1f);
        });
        const double t2 = GameSeconds();
        while (!g_aborted && GameSeconds() - t2 < 0.3) WaitTicks(1); // Past its blend out
        OnGameThread([&] { ga::AnimState(pawn, MIRAGE_ANIM_FULL_BODY, &after); });
        s.notes.push_back(fmt::format(
            "looping: still playing after its length {} (looping {}); anim_stop {}: playing after {}",
            looping.playing != 0,
            looping.looping != 0, stopped, after.playing != 0 && pick == after.sequence));
        if (looped != 1 || !looping.playing || !looping.looping) p.Problem(
            "a looping sequence didn't keep playing past its length");
        if (stopped != 1 || (after.playing && pick == after.sequence)) p.Problem("anim_stop didn't stop it");
        p.Check(1, true);
        End(s);
    }

    // The Animation Browser (features/misc/animation_browser.h): it lists the player's sequences, and one it plays is the
    // sequence on the full-body slot (the window's default) until Stop takes it off.
    void TestAnimationBrowser()
    {
        Step &s = Begin("Mirage animation browser");
        Probe p(s);
#if !MIRAGE_FEATURE_ANIMATION_BROWSER
        p.Problem("built without the Animation Browser feature");
#else
        WaitPlayerReady(10.0);
        WaitGrounded();
        std::vector<std::string> names;
        OnGameThread([&] { names = animation_browser::Refresh(); });
        s.notes.push_back(fmt::format("{} animations listed", names.size()));
        if (names.size() < 50)
        {
            p.Problem(fmt::format("only {} animations listed for the player", names.size()));
            End(s);
            return;
        }
        const std::string pick = std::find(names.begin(), names.end(), "SpringBoardLeftLeg") != names.end()
                                     ? "SpringBoardLeftLeg"
                                     : names.front();
        std::string error;
        bool played = false;
        OnGameThread([&] { played = animation_browser::Play(pick, &error); });
        if (!played) p.Problem("playing " + pick + " failed: " + error);
        mirage::anim::State st;
        OnGameThread([&] { st = mirage::anim::Get(game::Pawn(), mirage::anim::SlotFromName("FullBody")); });
        if (st.sequence != pick) p.Problem(fmt::format("the full-body slot plays '{}', not {}", st.sequence, pick));
        OnGameThread([&]
        {
            animation_browser::Stop();
            st = mirage::anim::Get(game::Pawn(), mirage::anim::SlotFromName("FullBody"));
        });
        if (st.playing && st.sequence == pick) p.Problem("Stop didn't stop it");
#endif
        End(s);
    }

    // Custom animations (runtime/anim/anim.h): tests/mods/anim-test's content animation MirageHandUp is registered and plays by
    // name, moving the first-person left hand from where the idle pose has it; a game sequence baked (posed frame by frame,
    // the bones read back) and installed under a new name plays back the same: baked again, its keys match the original's.
    void TestCustomAnimation()
    {
        Step &s = Begin("Mirage custom animation");
        Probe p(s);
        WaitPlayerReady(10.0);
        WaitGrounded();
        WaitTicks(3); // anim::Tick puts the registered clips on the player
        const auto registered = mirage::anim::Registered();
        if (std::find(registered.begin(), registered.end(),
                      std::pair<std::string, std::string>{"anim-test", "MirageHandUp"}) == registered.end())
            p.Problem("anim-test's MirageHandUp isn't registered (content/animations)");

        // The hand, relative to the pawn, on the first-person mesh
        const auto hand = [&]
        {
            Classes::FVector v{};
            OnGameThread([&]
            {
                auto *pawn = game::Pawn();
                if (!pawn || !pawn->Mesh1p) return;
                mirage::call::Params c(pawn->Mesh1p, "GetBoneLocation");
                c.SetName("BoneName", "LeftHand");
                c.Set("Space", std::int32_t{0});
                if (mirage::call::Call(pawn->Mesh1p, c)) c.GetRaw("ReturnValue", &v, sizeof v);
                v.X -= pawn->Location.X;
                v.Y -= pawn->Location.Y;
                v.Z -= pawn->Location.Z;
            });
            return v;
        };
        const auto distance = [](const Classes::FVector &a, const Classes::FVector &b)
        {
            return std::sqrt((a.X - b.X) * (a.X - b.X) + (a.Y - b.Y) * (a.Y - b.Y) + (a.Z - b.Z) * (a.Z - b.Z));
        };
        const int fullBody = mirage::anim::SlotFromName("FullBody");
        const Classes::FVector idle = hand();
        std::string error;
        bool played = false;
        OnGameThread([&]
        {
            played = mirage::anim::Play(game::Pawn(), fullBody, "MirageHandUp", 1.f, 0.f, 0.f, true, false,
                                        &error);
        });
        const double t = GameSeconds();
        while (!g_aborted && GameSeconds() - t < 0.3) WaitTicks(1);
        const Classes::FVector up = hand();
        OnGameThread([&] { mirage::anim::Stop(game::Pawn(), fullBody, 0.f); });
        s.notes.push_back(fmt::format("MirageHandUp: played {} {}; the hand moved {:.1f} from idle", played, error,
                                      distance(idle, up)));
        if (!played) p.Problem("MirageHandUp didn't play: " + error);
        else if (distance(idle, up) < 10.f) p.Problem("MirageHandUp didn't move the hand");

        // A game sequence baked, installed under a new name and baked again: the same keys
        mirage::anim::Clip original, copy;
        bool baked = false, installed = false, again = false;
        OnGameThread([&]
        {
            baked = mirage::anim::Bake(game::Pawn(), "SpringBoardLeftLeg", 20, &original, &error);
            if (!baked) return;
            mirage::anim::Clip c = original;
            c.name = "MirageBakedCopy";
            installed = mirage::anim::Install(game::Pawn(), c, &error);
            if (installed) again = mirage::anim::Bake(game::Pawn(), "MirageBakedCopy", 20, &copy, &error);
        });
        if (!baked || !installed || !again)
        {
            p.Problem(fmt::format("bake / install / bake again: {} {} {}: {}", baked, installed, again, error));
            End(s);
            return;
        }
        float worstPos = 0.f, worstDot = 1.f;
        std::string worstAt, worstRotAt;
        int bones = 0, moving = 0;
        for (const auto &[mesh, keys]: original.meshes)
        {
            const auto other = copy.meshes.find(mesh);
            if (other == copy.meshes.end())
            {
                p.Problem("the copy has no " + mesh);
                continue;
            }
            for (const auto &[bone, k]: keys)
            {
                const auto o = other->second.find(bone);
                // IK bones are put where the pose says by the engine's solver each update, not by the clip's own keys
                if (o == other->second.end() || bone.find("IK") != std::string::npos) continue;
                // The unseen third-person mesh isn't posed the same twice (its hips differ between two bakes): its keys are
                // counted, only the first-person mesh's must play back
                const bool seen = mesh == "Mesh1p";
                ++bones;
                if (k.pos.size() > 1 || k.rot.size() > 1) ++moving;
                for (int f = 0; f < original.frames; ++f)
                {
                    const auto &a = k.pos[std::min<std::size_t>(f, k.pos.size() - 1)];
                    const auto &b = o->second.pos[std::min<std::size_t>(f, o->second.pos.size() - 1)];
                    const float dPos = std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) +
                                                 (a[2] - b[2]) * (a[2] - b[2]));
                    if (seen && dPos > worstPos) worstPos = dPos, worstAt = fmt::format("{}.{} frame {}", mesh, bone, f);
                    const auto &q = k.rot[std::min<std::size_t>(f, k.rot.size() - 1)];
                    const auto &r = o->second.rot[std::min<std::size_t>(f, o->second.rot.size() - 1)];
                    const float dRot = std::abs(q[0] * r[0] + q[1] * r[1] + q[2] * r[2] + q[3] * r[3]);
                    if (seen && dRot < worstDot) worstDot = dRot, worstRotAt = fmt::format("{}.{} frame {}", mesh, bone, f);
                }
            }
        }
        s.notes.push_back(fmt::format(
            "SpringBoardLeftLeg baked ({:.2f} s, {} meshes): {} bones, {} moving; copy baked again: worst position {:.2f}, "
            "worst rotation dot {:.5f}; worst position at {}, rotation at {}", original.length, original.meshes.size(), bones, moving,
            worstPos, worstDot, worstAt, worstRotAt));
        if (moving == 0) p.Problem("the bake held every bone still: the slot didn't pose the mesh");
        if (worstPos > 1.f || worstDot < 0.999f) p.Problem("the installed copy doesn't play back what was baked");

        // A clip named like a game sequence stands in for it while its mod is registered (mods/beta-faith's
        // animations): SpringBoardLeftLeg twice as long with the left hand held turned, then the game's own again
        const auto springBoard = [&]() -> Classes::UAnimSequence *
        {
            Classes::UAnimSequence *found = nullptr;
            auto *pawn = game::Pawn();
            if (pawn && pawn->Mesh1p)
                for (std::size_t a = 0; a < pawn->Mesh1p->AnimSets.Num(); ++a)
                    if (auto *set = pawn->Mesh1p->AnimSets[a])
                        for (std::size_t i = 0; i < set->Sequences.Num(); ++i)
                            if (auto *q = set->Sequences[i]; q && q->SequenceName.GetName() == "SpringBoardLeftLeg")
                                found = q;
            return found;
        };
        const std::array<float, 4> turned{0.f, 0.f, 0.70711f, 0.70711f};
        mirage::anim::Clip stand = original;
        stand.length = original.length * 2.f;
        stand.meshes["Mesh1p"]["LeftHand"].rot = {turned};
        struct Seen
        {
            float length = 0.f;
            int raw = -1;
        };
        const auto look = [&]
        {
            Seen v;
            OnGameThread([&]
            {
                if (auto *q = springBoard())
                {
                    v.length = q->SequenceLength;
                    v.raw = static_cast<int>(q->RawAnimData.Num());
                    spdlog::info("[anim-debug] look {} raw {} len {}", (const void*)q, v.raw, v.length);
                }
            });
            return v;
        };
        const Seen before = look();
        OnGameThread([&] { mirage::anim::Register("selftest-override", {stand}); });
        WaitTicks(3); // anim::Tick installs it
        const Seen during = look();
        mirage::anim::Clip over;
        bool bakedOver = false;
        OnGameThread([&]
        {
            bakedOver = mirage::anim::Bake(game::Pawn(), "SpringBoardLeftLeg", 5, &over, &error);
        });
        OnGameThread([&] { mirage::anim::Unregister("selftest-override"); });
        const Seen after = look();
        float handDot = 0.f;
        if (bakedOver)
            if (const auto m = over.meshes.find("Mesh1p"); m != over.meshes.end())
                if (const auto h = m->second.find("LeftHand"); h != m->second.end() && !h->second.rot.empty())
                {
                    const auto &q = h->second.rot.front();
                    handDot = std::abs(q[0] * turned[0] + q[1] * turned[1] + q[2] * turned[2] + q[3] * turned[3]);
                }
        s.notes.push_back(fmt::format(
            "override SpringBoardLeftLeg: length {:.2f} s, {} raw tracks; registered {:.2f} s, {} raw tracks, left "
            "hand dot {:.4f} (baked {} {}); unregistered {:.2f} s, {} raw tracks", before.length, before.raw,
            during.length, during.raw, handDot, bakedOver, error, after.length, after.raw));
        if (std::abs(during.length - stand.length) > 0.01f || during.raw <= 0)
            p.Problem("a clip named like a game sequence didn't stand in for it");
        else if (handDot < 0.999f) p.Problem("the overridden sequence doesn't play the clip's keys");
        if (after.length != before.length || after.raw != before.raw)
            p.Problem("unregistering didn't give the game's sequence back its own keys");
        End(s);
    }

    // Step 50, player-drivable vehicles, with tests/mods/vehicle-test: its MirageCar (a mod .uc class extending DICE's
    // TdVehicle on the rigged police car the game ships, CookedPC/Vehicles/VH_NYC_PoliceVehicles.upk) runs on the
    // engine's own vehicle physics (SVehicle, PhysX wheel shapes, TdVehicleSimCar). Switched on, the module drops the car
    // ahead of the player: it settles with all four wheels on the ground. The mod's drive key puts the player in it (the
    // controller possesses the car and is in PlayerDriving). Holding the game's forward key drives it forward along its
    // nose; forward with strafe right turns it. The drive key again puts the player back on foot, walking, beside it.
    // Switched off, the car is gone.
    void TestVehicles()
    {
        Step &s = Begin("Mirage vehicles");
        Probe p(s);
        Module *m = modules::Find("Mirage Car");
        if (!m)
        {
            p.Problem("the Mirage Car module (tests/mods/vehicle-test) is missing");
            End(s);
            return;
        }
        struct Car
        {
            bool found = false, driven = false, driving = false, onGround = false;
            int wheels = 0, wheelsDown = 0;
            Classes::FVector at{};
            int yaw = 0;
            float forwardVel = 0.f;
        };
        const auto findCar = []() -> Classes::ATdVehicle *
        {
            for (auto *a: game::ActorsOf(Classes::ATdVehicle::StaticClass()))
                if (a && !a->bDeleteMe && a->Class && a->Class->GetName() == "MirageCar")
                    return static_cast<Classes::ATdVehicle *>(a);
            return nullptr;
        };
        // The car's physics as the engine has it: falling (Z dropping, vertical velocity), never simulated (no body
        // instance, zero velocity) or without wheels in PhysX (no wheel shapes) read differently here
        const auto physics = [&]
        {
            std::string out = "no car";
            OnGameThread([&]
            {
                auto *car = findCar();
                if (!car) return;
                int shapes = 0;
                for (int i = 0; i < static_cast<int>(car->Wheels.Num()); ++i)
                    if (car->Wheels[i] && car->Wheels[i]->WheelShape.Dummy) ++shapes;
                const auto *mesh = car->Mesh;
                float playerZ = 0.f, playerX = 0.f, playerY = 0.f;
                if (auto *pc = game::Controller(); pc && pc->Pawn && pc->Pawn != car)
                {
                    playerZ = pc->Pawn->Location.Z;
                    playerX = pc->Pawn->Location.X;
                    playerY = pc->Pawn->Location.Y;
                }
                out = fmt::format("at ({:.0f}, {:.0f}), player ({:.0f}, {:.0f}), yaw {}, ", car->Location.X,
                                  car->Location.Y, playerX, playerY, car->Rotation.Yaw);
                out += fmt::format(
                    "at Z {:.0f} (player {:.0f}), velocity ({:.0f}, {:.0f}, {:.0f}), Physics {}, mesh {}, physics asset "
                    "{}, asset instance {}, body instance {}, single body {}, wheel shapes {}/{}",
                    car->Location.Z, playerZ, car->Velocity.X, car->Velocity.Y, car->Velocity.Z,
                    static_cast<int>(car->Physics.GetValue()),
                    mesh && mesh->SkeletalMesh ? mesh->SkeletalMesh->GetName() : std::string("none"),
                    mesh && mesh->PhysicsAsset ? mesh->PhysicsAsset->GetName() : std::string("none"),
                    mesh && mesh->PhysicsAssetInstance ? "yes" : "no", mesh && mesh->BodyInstance ? "yes" : "no",
                    mesh ? mesh->bUseSingleBodyPhysics : -1, shapes, static_cast<int>(car->Wheels.Num()));
            });
            return out;
        };
        const auto read = [&]
        {
            Car c;
            OnGameThread([&]
            {
                auto *car = findCar();
                if (!car) return;
                c.found = true;
                c.at = car->Location;
                c.yaw = car->Rotation.Yaw;
                c.forwardVel = car->ForwardVel;
                c.onGround = car->bVehicleOnGround;
                c.wheels = static_cast<int>(car->Wheels.Num());
                for (int i = 0; i < c.wheels; ++i)
                    if (car->Wheels[i] && car->Wheels[i]->bWheelOnGround) ++c.wheelsDown;
                auto *pc = game::Controller();
                c.driven = car->Driver != nullptr;
                c.driving = pc && pc->Pawn == car && game::IsInState(pc, "PlayerDriving");
            });
            return c;
        };
        std::string forward, right;
        OnGameThread([&]
        {
            forward = KeyFor(game::Controller(), "GBA_MoveForward", "W");
            right = KeyFor(game::Controller(), "GBA_StrafeRight", "D");
        });
        if (const std::string why = WaitPlayerReady(30.0); !why.empty()) p.Problem("no player: " + why);

        OnRenderThread([m] { m->SetEnabled(true); });
        // The first compile of the class reads the game's script packages (seconds), then the car falls and settles
        if (!WaitFor(60.0, [&] { return read().found; })) p.Problem("no MirageCar spawned within a minute");
        WaitTicks(2);
        s.notes.push_back("just spawned: " + physics());
        WaitTicks(30);
        s.notes.push_back("30 ticks later: " + physics());
        WaitFor(10.0, [&]
        {
            const Car c = read();
            return c.wheels == 4 && c.wheelsDown == 4 && std::fabs(c.forwardVel) < 5.f;
        });
        Car c = read();
        s.notes.push_back(fmt::format("spawned: {} wheels, {} on the ground, on ground {}, forward speed {:.1f}",
                                      c.wheels, c.wheelsDown, c.onGround, c.forwardVel));
        s.notes.push_back("after settling: " + physics());
        if (c.found && c.wheels != 4) p.Problem(fmt::format("the car has {} wheels, not 4", c.wheels));
        else if (c.found && c.wheelsDown != 4)
            p.Problem(fmt::format("only {} of the car's 4 wheels touch the ground", c.wheelsDown));

        if (c.found && s.ok)
        {
            if (!HoldKey("G", 0.05)) p.Problem("the drive key couldn't be pressed (no engine input)");
            if (!WaitFor(3.0, [&] { return read().driving; }))
                p.Problem("the drive key didn't put the player in the car (the controller isn't in PlayerDriving)");
        }
        if (read().driving)
        {
            const Car start = read();
            KeyEvent(forward, true);
            WaitTicks(60);
            OnGameThread([&]
            {
                auto *car = findCar();
                auto *pc = game::Controller();
                if (!car) return;
                s.notes.push_back(fmt::format(
                    "1 s into the throttle: gas {:.2f} brake {:.2f} steer {:.2f} handbrake {}, wheel spin {:.1f}, "
                    "controller RawJoyUp {:.2f}, forward speed {:.0f}, car Z {:.0f}, Throttle {:.2f} Steering {:.2f} "
                    "bDriving {}, SimObj {}", car->OutputGas, car->OutputBrake,
                    car->OutputSteering, car->bOutputHandbrake ? 1 : 0,
                    car->Wheels.Num() > 0 && car->Wheels[0] ? car->Wheels[0]->SpinVel : 0.f,
                    pc && pc->PlayerInput ? pc->PlayerInput->RawJoyUp : 0.f, car->ForwardVel, car->Location.Z,
                    car->Throttle, car->Steering, car->bDriving ? 1 : 0,
                    car->SimObj ? car->SimObj->GetName() : std::string("none")));
            });
            WaitTicks(15); // About 1.25 s in all: the straight stretch the spawn spot has clear
            KeyEvent(forward, false);
            const Car moved = read();
            const float a = static_cast<float>(start.yaw) * 3.14159265f / 32768.f;
            const float along = (moved.at.X - start.at.X) * std::cos(a) + (moved.at.Y - start.at.Y) * std::sin(a);
            s.notes.push_back(fmt::format("1.25 s of throttle: {:.0f} units along the nose, forward speed {:.0f}", along,
                                          moved.forwardVel));
            if (along < 100.f)
                p.Problem(fmt::format("1.25 s of throttle moved the car only {:.0f} units along its nose", along));

            const Car turnStart = read();
            KeyEvent(forward, true);
            KeyEvent(right, true);
            WaitTicks(45);
            OnGameThread([&]
            {
                auto *car = findCar();
                auto *pc = game::Controller();
                if (!car) return;
                s.notes.push_back(fmt::format(
                    "0.75 s into the steering: Steering {:.2f} OutputSteering {:.2f}, RawJoyRight {:.2f}, forward speed "
                    "{:.0f}, front wheel steer {:.1f}, yaw {}", car->Steering, car->OutputSteering,
                    pc && pc->PlayerInput ? pc->PlayerInput->RawJoyRight : 0.f, car->ForwardVel,
                    car->Wheels.Num() > 2 && car->Wheels[2] ? car->Wheels[2]->Steer : 0.f,
                    car->Rotation.Yaw));
            });
            WaitTicks(40);
            KeyEvent(right, false);
            KeyEvent(forward, false);
            const Car turned = read();
            const int dyaw = std::abs(static_cast<int16_t>(static_cast<uint16_t>(turned.yaw - turnStart.yaw)));
            s.notes.push_back(fmt::format("1.5 s of throttle and steering: yaw changed {} ({:.0f} degrees, signed {})", dyaw,
                                          dyaw * 360.0 / 65536.0,
                                          static_cast<int16_t>(static_cast<uint16_t>(turned.yaw - turnStart.yaw))));
            if (dyaw < 1820)
                p.Problem(fmt::format("steering turned the car only {:.0f} degrees", dyaw * 360.0 / 65536.0));

            WaitFor(5.0, [&] { return std::fabs(read().forwardVel) < 50.f; });
            HoldKey("G", 0.05);
            bool walking = false;
            WaitFor(3.0, [&]
            {
                OnGameThread([&]
                {
                    auto *pc = game::Controller();
                    walking = pc && game::Pawn() && game::IsInState(pc, "PlayerWalking");
                });
                return walking;
            });
            OnGameThread([&]
            {
                auto *car = findCar();
                auto *pc = game::Controller();
                s.notes.push_back(fmt::format(
                    "after the drive key: car speed {:.0f}, driver {}, controller pawn {}, PlayerDriving {}, PlayerWalking {}",
                    car ? car->ForwardVel : 0.f, car && car->Driver ? car->Driver->GetName() : std::string("none"),
                    pc && pc->Pawn ? pc->Pawn->GetName() : std::string("none"),
                    pc && game::IsInState(pc, "PlayerDriving") ? 1 : 0,
                    pc && game::IsInState(pc, "PlayerWalking") ? 1 : 0));
            });
            if (!walking) p.Problem("the drive key didn't put the player back on foot, walking");
            else
            {
                float dist = 0.f;
                OnGameThread([&]
                {
                    auto *car = findCar();
                    auto *pawn = game::Pawn();
                    if (car && pawn)
                    {
                        const float dx = car->Location.X - pawn->Location.X, dy = car->Location.Y - pawn->Location.Y;
                        dist = std::sqrt(dx * dx + dy * dy);
                    }
                });
                s.notes.push_back(fmt::format("out: {:.0f} units from the car", dist));
                if (dist > 800.f) p.Problem(fmt::format("the player got out {:.0f} units from the car", dist));
                if (read().driven) p.Problem("out of the car, it still has a driver");
            }
        }

        OnRenderThread([m] { m->SetEnabled(false); });
        if (!WaitFor(5.0, [&] { return !read().found; })) p.Problem("switched off, the car is still there");
        p.Check(1, true);
        End(s);
    }

    // The first-party mod mods/mirage-grapple, driven through its console functions (runtime/mods/mods.h Eval): hooked to a
    // point above and ahead of the player, the rope holds (the player never gets farther than its length), lifts the player
    // and is drawn in the world; in Pull mode it reels the player in until it lets go by itself; in Zip mode (the default)
    // it takes the player straight to a point in well under a second; released, the drawing is gone and the mod's move
    // ended with it.
    void TestGrapple()
    {
        Step &s = Begin("Mirage grapple");
        Probe p(s);
        Module *m = modules::Find("Grappling Hook");
        if (!m)
        {
            p.Problem("the Grappling Hook module is missing (mods/mirage-grapple)");
            End(s);
            return;
        }
        OnRenderThread([m] { m->SetEnabled(true); });
        const auto eval = [](const std::string &code)
        {
            mirage::mods::EvalResult r;
            OnGameThread([&] { r = mirage::mods::Eval("mirage-grapple", code); });
            return r;
        };
        const auto shared = [](const char *key)
        {
            char v[128]{};
            mirage::mods::game_api::ShareGet("mirage-grapple", key, v, sizeof v);
            return std::string(v);
        };
        WaitPlayerReady(10.0);
        WaitTicks(3); // The module's first tick registers its move
        Classes::FVector start{};
        int yaw = 0;
        OnGameThread([&]
        {
            if (auto *pawn = game::Pawn())
            {
                start = pawn->Location;
                yaw = pawn->Rotation.Yaw;
            }
        });
        const float rad = static_cast<float>(yaw & 0xFFFF) * 6.2831853f / 65536.f;
        const Classes::FVector anchor{
            start.X + std::cos(rad) * 300.f, start.Y + std::sin(rad) * 300.f, start.Z + 700.f
        };
        eval("mirage.setting('mode'):set('Swing')");
        const auto attached = eval(fmt::format("grapple_at({{x = {:.1f}, y = {:.1f}, z = {:.1f}}})", anchor.X,
                                               anchor.Y, anchor.Z));
        if (attached.value != "true")
        {
            p.Problem("grapple_at didn't hook: " + attached.value + attached.error);
            OnRenderThread([m] { m->SetEnabled(false); });
            End(s);
            return;
        }
        const std::string fallProbe =
                "local function blocked() return tonumber(mirage.shared('mirage-grapple', 'fall_damage_blocked')) or 0 end; "
                "local before = blocked(); mirage.call(mirage.pawn(), 'TakeFallingDamage'); return blocked() > before";
        const auto swingDamage = eval(fallProbe);
        if (swingDamage.value != "true") p.Problem(
            "Swing did not intercept fall damage: " + swingDamage.value + swingDamage.error);
        // Swinging: the rope holds and is drawn; the player is lifted off the ground by the yank and swings below the anchor
        float worst = 0.f, highest = start.Z;
        MirageWorldStats stats{};
        stats.size = sizeof stats;
        const double t0 = GameSeconds();
        while (!g_aborted && GameSeconds() - t0 < 1.5)
        {
            WaitTicks(1);
            const float length = util::ParseFloatOr(shared("length"), 0.f), distance = util::ParseFloatOr(
                shared("distance"), 0.f);
            if (shared("state") == "hooked") worst = std::max(worst, distance - length);
            OnGameThread([&] { if (auto *pawn = game::Pawn()) highest = std::max(highest, pawn->Location.Z); });
        }
        mirage::mods::world::DrawStats(&stats);
        s.notes.push_back(fmt::format(
            "swing: {} ; the player rose {:.0f} units; at most {:.1f} units beyond the rope; {} line(s) drawn",
            eval("grapple_status()").value, highest - start.Z, worst, stats.lines));
        if (worst > 30.f) p.Problem(fmt::format("the player got {:.0f} units beyond the rope's length", worst));
        if (highest - start.Z < 50.f) p.Problem("the hook didn't lift the player");
        if (stats.lines == 0) p.Problem("the rope wasn't drawn in the world");

        // Pulled: the rope reels in until the player is at the anchor, then lets go by itself
        eval("mirage.setting('mode'):set('Pull')");
        const bool arrived = WaitFor(8.0, [&] { return shared("state") == "free"; });
        s.notes.push_back(fmt::format("pull: {} ({})", arrived ? "let go" : "still hooked", shared("released")));
        if (!arrived || shared("released") != "arrived") p.Problem(
            "Pull mode didn't reel the player in to the anchor (" + shared("released") + ")");

        // Released (it already let go when it arrived: again from the console is harmless). The renderer's counts can't show
        // the rope gone: the mod switches the drawing off with it, and no frame counts again.
        eval("grapple_release()");
        if (const auto status = eval("grapple_status()"); status.value != "free") p.Problem(
            "after letting go: " + status.value + status.error);
        eval("mirage.setting('mode'):set('Swing')");
        const auto freeDamage = eval(fallProbe);
        if (freeDamage.value != "false")
            p.Problem("Fall damage was still intercepted after releasing: " + freeDamage.value + freeDamage.error);

        // Zipped (the default mode): straight to a point ahead and above, from wherever the player is now, letting go there
        // by itself; at the zip's speed that takes well under a second, which falling or Pull's reel can't do
        eval("mirage.setting('mode'):set('Zip')");
        Classes::FVector from{};
        OnGameThread([&] { if (auto *pawn = game::Pawn()) from = pawn->Location; });
        const Classes::FVector target{
            from.X + std::cos(rad) * 600.f, from.Y + std::sin(rad) * 600.f, from.Z + 300.f
        };
        const auto zipped = eval(fmt::format("grapple_at({{x = {:.1f}, y = {:.1f}, z = {:.1f}}})", target.X,
                                             target.Y, target.Z));
        const double z0 = GameSeconds();
        const bool there = zipped.value == "true" && WaitFor(3.0, [&] { return shared("state") == "free"; });
        const double zipSeconds = GameSeconds() - z0;
        s.notes.push_back(fmt::format("zip: {} ({}) in {:.2f} s", zipped.value + zipped.error, shared("released"),
                                      zipSeconds));
        if (!there || shared("released") != "arrived" || zipSeconds > 1.0)
            p.Problem(fmt::format("Zip mode didn't take the player to the point ({}, {:.2f} s)", shared("released"),
                                  zipSeconds));
        OnRenderThread([m] { m->SetEnabled(false); });
        WaitPlayerReady(10.0);
        End(s);
    }

    // The first-party mod mods/mirage-blink: the blink key held draws the marker in the world, and let go blinks along the
    // view; a blink straight up to a point 400 above arrives there exactly, in well under the time a jump would take
    // (gravity can't lift her); a second one at once is refused by the cooldown.
    void TestBlink()
    {
        Step &s = Begin("Mirage blink");
        Probe p(s);
        Module *m = modules::Find("Blink");
        if (!m)
        {
            p.Problem("the Blink module is missing (mods/mirage-blink)");
            End(s);
            return;
        }
        // The mod's content (its aim, cast and land clips) is its own module: AllModulesOff left it off
        Module *content = modules::Find("Blink (content)");
        OnRenderThread([m, content]
        {
            if (content) content->SetEnabled(true);
            m->SetEnabled(true);
        });
        const auto eval = [](const std::string &code)
        {
            mirage::mods::EvalResult r;
            OnGameThread([&] { r = mirage::mods::Eval("mirage-blink", code); });
            return r;
        };
        const auto shared = [](const char *key)
        {
            char v[128]{};
            mirage::mods::game_api::ShareGet("mirage-blink", key, v, sizeof v);
            return std::string(v);
        };
        WaitPlayerReady(10.0);
        WaitGrounded();
        WaitTicks(3); // The module's first tick registers its move

        // A ledge, found as a player would aim at one: from the eye, the blink's 20 cm probe swept in many directions a little
        // downward; where it meets a wall whose top, within reach above the hit, is a floor she fits on, the view is turned
        // that way. The blink then stands on the top (up and over, or straight onto it).
        {
            const std::string eyeText = eval(
                        "string.format('%f %f %f', mirage.camera().location.x, mirage.camera().location.y, mirage.camera().location.z)")
                    .value;
            float eye[3] = {};
            sscanf_s(eyeText.c_str(), "%f %f %f", &eye[0], &eye[1], &eye[2]);
            float top = 0.f, yaw = 0.f, pitch = 0.f, distance = 0.f;
            bool found = false;
            OnGameThread([&]
            {
                auto *pawn = game::Pawn();
                if (!pawn) return;
                const float probeBox[3] = {10.f, 10.f, 10.f}, body[3] = {34.f, 34.f, 96.f};
                const auto sweep = [&](const float *from, const float *to, const float *box, MirageHit &h)
                {
                    h = {};
                    h.size = sizeof h;
                    return mirage::mods::game_api::WorldTrace(nullptr, from, to, box, MIRAGE_TRACE_ACTORS,
                                                              reinterpret_cast<MirageObject *>(pawn), &h) == 1;
                };
                for (int down = 1; down <= 4 && !found; ++down)
                {
                    const float pa = -0.06f * static_cast<float>(down); // About 3.5 to 14 degrees down
                    for (int i = 0; i < 64 && !found; ++i)
                    {
                        const float ya = static_cast<float>(i) * 6.2831853f / 64.f;
                        const float dir[3] = {
                            std::cos(pa) * std::cos(ya), std::cos(pa) * std::sin(ya), std::sin(pa)
                        };
                        const float farEnd[3] = {
                            eye[0] + dir[0] * 1000.f, eye[1] + dir[1] * 1000.f, eye[2] + dir[2] * 1000.f
                        };
                        MirageHit wall;
                        if (!sweep(eye, farEnd, probeBox, wall) || wall.time <= 0.15f || std::abs(wall.normal[2]) >
                            0.3f) continue;
                        // The top: her body dropped onto the wall's far side of the face, from within reach above the hit
                        const float x = wall.location[0] - wall.normal[0] * 60.f, y =
                                wall.location[1] - wall.normal[1] * 60.f;
                        const float from[3] = {x, y, wall.location[2] + 150.f + body[2]}, to[3] = {
                            x, y, wall.location[2] - 20.f
                        };
                        MirageHit land;
                        if (!sweep(from, to, body, land) || land.time <= 0.f || land.normal[2] < 0.7f) continue;
                        const float floorTop = land.location[2] - body[2];
                        if (floorTop <= wall.location[2] + 5.f) continue; // Not above the hit: no ledge
                        top = floorTop;
                        yaw = ya;
                        pitch = pa;
                        distance = wall.time * 1000.f;
                        found = true;
                    }
                }
            });
            if (!found)
            {
                s.notes.push_back("ledge: no wall with a top within reach seen from the eye (not checked)");
            } else
            {
                constexpr float kUnits = 65536.f / 6.2831853f;
                int pitchWas = 0, yawWas = 0;
                OnGameThread([&]
                {
                    if (auto *pc = game::Controller())
                    {
                        pitchWas = pc->Rotation.Pitch, yawWas = pc->Rotation.Yaw;
                        pc->Rotation.Yaw = static_cast<int>(yaw * kUnits) & 0xFFFF;
                        pc->Rotation.Pitch = static_cast<int>(pitch * kUnits) & 0xFFFF;
                    }
                });
                // The camera follows the controller's rotation over a few frames: half a second of game time, not ticks
                // (a boosted tick is many frames)
                for (const double t = GameSeconds(); !g_aborted && GameSeconds() - t < 0.5;) WaitTicks(1);
                const std::string aimed = eval("blink_target()").value;
                char kind[32] = {};
                float sx = 0.f, sy = 0.f, sz = 0.f;
                sscanf_s(aimed.c_str(), "%31s %f %f %f", kind, static_cast<unsigned>(sizeof kind), &sx, &sy, &sz);
                s.notes.push_back(fmt::format(
                    "ledge: a wall {:.0f} away, its top {:.0f} above the eye; aimed at it: {}", distance,
                    top - eye[2], aimed));
                // Up and over (a mantle), or straight onto the top: either way she stands on it (her middle a half height up)
                if (std::string(kind) != "ledge" && std::string(kind) != "floor")
                    p.Problem("aimed at a wall below a ledge, the blink found '" + aimed + "', not the ledge");
                else if (sz < top + 40.f) p.Problem(
                    fmt::format("the blink's spot ({:.0f}) isn't on the top ({:.0f}); ledge reach {}, tier {}", sz, top,
                                eval("mirage.setting('ledge'):get()").value, eval("mirage.setting('tier'):get()").value));
                OnGameThread([&]
                {
                    if (auto *pc = game::Controller())
                    {
                        pc->Rotation.Pitch = pitchWas;
                        pc->Rotation.Yaw = yawWas;
                    }
                });
                WaitTicks(2);
            }
        }

        // The key: held, the marker is drawn; let go, a blink along the view (wherever that ends: floor, wall or air)
        const std::string aimed = eval("blink_target()").value;
        const int blinksBefore = std::atoi(eval("blink_count()").value.c_str());
        // A saved count: one more is this blink
        int drawn = 0;
        std::string armSequence;
        float handAhead = -1e9f; // How far in front of the eye, along the view, the left hand got
        const int upperBody = mirage::anim::SlotFromName("UpperBody");
        HoldKey("F", 0.4, [&]
        {
            MirageWorldStats stats{};
            stats.size = sizeof stats;
            mirage::mods::world::DrawStats(&stats);
            drawn = std::max(drawn, static_cast<int>(stats.lines));
            // HoldKey runs this on the game thread
            [&]
            {
                auto *pawn = game::Pawn();
                if (!pawn || !pawn->Mesh1p || !pawn->Controller) return;
                const auto st = mirage::anim::Get(pawn, upperBody);
                if (st.playing) armSequence = st.sequence;
                Classes::FVector hand{};
                mirage::call::Params c(pawn->Mesh1p, "GetBoneLocation");
                c.SetName("BoneName", "LeftHand");
                c.Set("Space", std::int32_t{0});
                if (!mirage::call::Call(pawn->Mesh1p, c)) return;
                c.GetRaw("ReturnValue", &hand, sizeof hand);
                const float yaw = static_cast<float>(pawn->Controller->Rotation.Yaw & 0xFFFF) * 6.2831853f /
                                  65536.f;
                const float ahead = (hand.X - pawn->Location.X) * std::cos(yaw) + (hand.Y - pawn->Location.Y) *
                                    std::sin(yaw);
                handAhead = std::max(handAhead, ahead);
            }();
        });
        s.notes.push_back(fmt::format(
            "arm while aiming: {} on the upper body; the left hand {:.0f} ahead of the pawn", armSequence,
            handAhead));
        if (armSequence != "BlinkAim") p.Problem(
            "aiming didn't raise the arm (the upper body plays '" + armSequence + "', not BlinkAim)");
        else if (handAhead < 15.f) p.Problem(fmt::format("the aiming hand stayed out of view ({:.0f} ahead)",
                                                         handAhead));
        const bool keyed = WaitFor(2.0, [&]
        {
            return std::atoi(eval("blink_count()").value.c_str()) == blinksBefore + 1 && shared("state") == "idle";
        });
        s.notes.push_back(fmt::format("key: aimed at {}; marker lines {}; blink {} ({}); blinks {} then {}", aimed,
                                      drawn, keyed ? "done" : "not done",
                                      shared("ended"), blinksBefore, eval("blink_count()").value));
        if (drawn == 0) p.Problem("holding the blink key drew no marker");
        if (!keyed) p.Problem("letting go of the blink key didn't blink (" + shared("state") + ")");

        // Straight up to a point 400 above: there exactly, fast
        WaitFor(2.0, [&] { return eval("blink_status()").value == "ready"; });
        WaitPlayerReady(10.0);
        WaitGrounded();
        Classes::FVector from{};
        OnGameThread([&] { if (auto *pawn = game::Pawn()) from = pawn->Location; });
        const auto started = eval(fmt::format("blink_to({{x = {:.1f}, y = {:.1f}, z = {:.1f}}})", from.X, from.Y,
                                              from.Z + 400.f));
        const double t0 = GameSeconds();
        Classes::FVector at{};
        const bool arrived = started.value == "true" && WaitFor(2.0, [&]
        {
            if (shared("state") != "idle") return false;
            OnGameThread([&] { if (auto *pawn = game::Pawn()) at = pawn->Location; });
            return true;
        });
        const double seconds = GameSeconds() - t0;
        const std::string again = eval("blink_to()").value;
        s.notes.push_back(fmt::format("up: {} ({}) in {:.2f} s, rose {:.0f}; again at once: {}",
                                      started.value + started.error, shared("ended"), seconds,
                                      at.Z - from.Z, again));
        if (!arrived || shared("ended") != "arrived") p.Problem(
            "a blink 400 up didn't arrive (" + shared("ended") + ")");
        else if (std::abs(at.Z - from.Z - 400.f) > 30.f) p.Problem(
            fmt::format("a blink 400 up ended {:.0f} up", at.Z - from.Z));
        if (seconds > 0.4) p.Problem(fmt::format("a blink 400 up took {:.2f} s", seconds));
        if (again != "false") p.Problem("a second blink at once wasn't refused by the cooldown: " + again);

        // The view's kick: wider during a blink, back to the camera's own after (the FOV lock let go)
        const auto fov = []
        {
            float f = 0.f;
            bool locked = false;
            OnGameThread([&]
            {
                auto *c = game::Controller();
                if (c && c->PlayerCamera) f = c->PlayerCamera->GetFOVAngle(), locked = c->PlayerCamera->bLockedFOV;
            });
            return std::pair{f, locked};
        };
        WaitFor(2.0, [&] { return eval("blink_status()").value == "ready"; });
        WaitPlayerReady(10.0);
        WaitGrounded();
        const float baseFov = fov().first;
        float widest = baseFov;
        OnGameThread([&] { if (auto *pawn = game::Pawn()) from = pawn->Location; });
        eval(fmt::format("blink_to({{x = {:.1f}, y = {:.1f}, z = {:.1f}}})", from.X, from.Y, from.Z + 150.f));
        const double k0 = GameSeconds();
        while (!g_aborted && GameSeconds() - k0 < 0.3)
        {
            widest = std::max(widest, fov().first);
            WaitTicks(1);
        }
        WaitFor(2.0, [&] { return !fov().second; });
        const auto [afterFov, stillLocked] = fov();
        s.notes.push_back(fmt::format("view: {:.1f} degrees, {:.1f} at the widest, {:.1f} after (locked {})",
                                      baseFov, widest, afterFov, stillLocked));
        if (widest < baseFov + 5.f) p.Problem("the view didn't widen during the blink");
        if (stillLocked || std::abs(afterFov - baseFov) > 0.5f) p.
                Problem("the view didn't go back after the blink");

        // The lens pass: compiled, and on (travel) during a blink
        const std::string fxError = eval("blink_fx_error()").value;
        if (!fxError.empty()) p.Problem("the blink's lens shader: " + fxError);

        // Looking straight up: the squashed sphere's 5 m at most
        {
            int pitchWas = 0;
            OnGameThread([&]
            {
                if (auto *pc = game::Controller()) pitchWas = pc->Rotation.Pitch, pc->Rotation.Pitch = 16000;
            });
            WaitTicks(3);
            const std::string where = eval("string.format('%f', mirage.camera().location.z)").value;
            const std::string upward = eval("blink_target()").value;
            OnGameThread([&] { if (auto *pc = game::Controller()) pc->Rotation.Pitch = pitchWas; });
            char kind[32] = {};
            float sx = 0.f, sy = 0.f, sz = 0.f;
            sscanf_s(upward.c_str(), "%31s %f %f %f", kind, static_cast<unsigned>(sizeof kind), &sx, &sy, &sz);
            const float rise = sz - static_cast<float>(std::atof(where.c_str()));
            s.notes.push_back(fmt::format("looking up: {} ({:.0f} above the eye)", upward, rise));
            if (rise > 510.f) p.Problem(fmt::format("looking up, the blink rises {:.0f}, more than 5 m", rise));
        }

        // Momentum: the velocity from before the blink is hers again after it
        WaitFor(2.0, [&] { return eval("blink_status()").value == "ready"; });
        WaitPlayerReady(10.0);
        WaitGrounded();
        std::string lens;
        Classes::FVector before{}, kept{};
        OnGameThread([&]
        {
            if (auto *pawn = game::Pawn())
            {
                from = pawn->Location;
                pawn->Velocity = {350.f, 0.f, 0.f};
                before = pawn->Velocity;
            }
        });
        eval(fmt::format("blink_to({{x = {:.1f}, y = {:.1f}, z = {:.1f}}})", from.X, from.Y, from.Z + 300.f));
        WaitTicks(1);
        lens = shared("lens");
        WaitFor(2.0, [&] { return shared("state") == "idle"; });
        OnGameThread([&] { if (auto *pawn = game::Pawn()) kept = pawn->Velocity; });
        s.notes.push_back(fmt::format(
            "momentum: {:.0f} {:.0f} {:.0f} before, {:.0f} {:.0f} {:.0f} on arriving; the lens in travel: {}",
            before.X,
            before.Y, before.Z, kept.X, kept.Y, kept.Z, lens));
        if (std::abs(kept.X - before.X) > 60.f) p.Problem("the blink didn't give back the velocity from before it");
        if (lens.empty() || lens == "off") p.Problem("the lens pass wasn't on during the blink");

        OnRenderThread([m] { m->SetEnabled(false); });
        WaitPlayerReady(10.0);
        End(s);
    }

    void TestFieldLab()
    {
        Step &s = Begin("Mirage Field Lab");
        Probe p(s);
        Module *module = modules::Find("Field Lab");
        if (!module)
        {
            p.Problem("The Field Lab module is missing");
            End(s);
            return;
        }
        const auto eval = [](const char *code)
        {
            mirage::mods::EvalResult result;
            OnGameThread([&] { result = mirage::mods::Eval("tech-demo", code); });
            return result.ok ? result.value : result.error;
        };
        WaitPlayerReady(10.0);
        OnRenderThread([module] { module->SetEnabled(true); });
        if (!HoldKey("F6", 0.05)) p.Problem("Could not press the deployment key");
        const bool deployed = WaitFor(45.0, [&]
        {
            return eval("return field_lab_status().phase ~= 'building' and field_lab_status().phase ~= 'ready'") ==
                   "true";
        }) && eval("return field_lab_status().model") == "true";
        if (!deployed)
        {
            p.Problem("Deployment failed: " + eval("return field_lab_status().message"));
        } else
        {
            Classes::FVector home{};
            std::string forward;
            OnGameThread([&]
            {
                forward = KeyFor(game::Controller(), "GBA_MoveForward", "W");
                if (auto *pawn = game::Pawn()) home = pawn->Location;
            });
            if (KeyEvent(forward, true))
            {
                const bool pulsed = WaitFor(3.0, [&]
                {
                    return eval("return field_lab_status().pulses == 1") == "true";
                });
                KeyEvent(forward, false);
                if (!pulsed) p.Problem("Entering the scanner did not execute its UnrealScript instrument");
                if (eval("return field_lab_status().hooks == 1") != "true") p.Problem(
                    "The instrument hook did not run");
                if (eval("return field_lab_status().impulse") != "true") p.Problem(
                    "The probe did not receive an impulse");
                if (eval("return field_lab_status().animation") != "true") p.Problem(
                    "The custom animation did not play");
                if (eval("return field_lab_status().audio") != "true") p.Problem("The mod chime did not play");
                if (!WaitFor(3.0, [&] { return eval("return field_lab_status().kismet") == "Delay activated"; }))
                    p.Problem("The Kismet action did not activate: " + eval("return field_lab_status().kismet"));
                if (const auto error = eval("return field_lab_status().shader_error"); !error.empty())
                    p.Problem("The pulse shader failed: " + error);
                OnGameThread([&] { if (auto *pawn = game::Pawn()) pawn->SetLocation(home); });
            } else
            {
                p.Problem("Could not press the forward key");
            }
        }
        if (!HoldKey("F7", 0.05)) p.Problem("Could not press the cleanup key");
        if (!WaitFor(3.0, [&]
        {
            return eval(
                       "return field_lab_status().phase == 'ready' and #mirage.actors{class='MirageFieldInstrument'} == 0")
                   == "true";
        }))
            p.Problem("Packing up did not remove the Field Lab");
        OnRenderThread([module] { module->SetEnabled(false); });
        End(s);
    }

#if MIRAGE_FEATURE_TAS
    void TestTasEngine()
    {
        Step &s = Begin("Mirage TAS 2.0");
        Probe p(s);
        if (!tas::Available())
        {
            p.Problem("tas::Available() is false");
            End(s);
            return;
        }

        tas::Options opt;
        opt.recordHz = 60.f;
        opt.speed = 0.f; // Max speed during automated self-test
        opt.snapshots = true;
        opt.keyframeInterval = 5;
        tas::SetOptions(opt);

        // 1. Start a live recording and verify virtual clock, frame progression, telemetry & Tier 1 snapshots
        tas::Record(tas::StartKind::Now, "", "", "");
        if (!WaitFor(5.0, [] { return tas::GetStatus().frame >= 10; }))
            p.Problem("TAS recording did not advance 10 simulation frames");

        // 2. Pause and verify exact 3-frame simulation stepping
        tas::TogglePause();
        if (!WaitFor(3.0, [] { return tas::GetStatus().paused; }))
            p.Problem("TAS did not enter paused state");
        const std::size_t pausedAt = tas::GetStatus().frame;
        tas::Advance(3);
        if (!WaitFor(3.0, [pausedAt] { return tas::GetStatus().frame == pausedAt + 3 && tas::GetStatus().paused; }))
            p.Problem("TAS Advance(3) did not step exactly 3 frames (at " + std::to_string(tas::GetStatus().frame) + ")");

        // 3. Verify telemetry ring buffer & Tier 1 snapshot capture
        const auto tel = tas::LatestTelemetry();
        if (!tel.has_value()) p.Problem("TAS telemetry buffer captured no samples");
        const auto st = tas::GetStatus();
        if (st.keyframes == 0) p.Problem("TAS Tier 1 snapshot manager captured 0 keyframes");

        // 4. Verify .merp v2 serialization roundtrip
        const std::string bytes = tas::ReplayBytes();
        tas::Replay parsed;
        std::string err;
        if (!parsed.Deserialize(bytes, &err) || parsed.FrameCount() < 10)
            p.Problem("TAS .merp v2 roundtrip failed: " + err);

        // 5. Clean shutdown to Idle
        tas::Stop();
        if (!WaitFor(3.0, [] { return tas::SessionMode() == 0; }))
            p.Problem("TAS did not cleanly stop to Idle");
        tas::Clear();

        s.notes.push_back("recorded " + std::to_string(parsed.FrameCount()) + " frames, " +
                          std::to_string(st.keyframes) + " keyframe(s), " +
                          std::to_string(st.snapshotBytes) + " B compressed");
        p.Check(1, true);
        End(s);
    }
#endif
} // namespace selftest::detail
#endif
