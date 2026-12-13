---
name: mirage-selftest
description: Add or change an in-game self-test step for Mirage (Mirror's Edge mod loader) and run it in the real game. Use whenever a Mirage feature needs proof in the running game, not just unit tests - a new runtime feature, a plan step or milestone, a bug that only shows in game, a new test mod under tests/mods, or a request like "add a self-test", "game-test this", "prove it works in game", "write a step in selftest.cpp", or "add a mirage.test to the mod". Also use when a self-test step fails and needs reading or fixing.
---

# Mirage in-game self-test

The in-game self-test is how Mirage proves behavior in the real Mirror's Edge process. Unit tests (`uv run mirage test`) cover pure C++ components; anything that touches UObjects, the engine, rendering, mods loading or the player belongs here.

Read `.memory/testing.md` first and check it against current source. It is the authority if it disagrees with this skill.

## 1. Pick the right kind of test

| What you are proving | Where the test goes |
| --- | --- |
| A loader/runtime feature (hooks, content, models, menus, APIs as the loader sees them) | A step in `loader/src/selftest/<domain>.cpp` (registered in `harness.h` and `runner.cpp`'s `FeatureList()`), usually with a fixture mod in `tests/mods/<name>/` |
| A mod's own logic, checked from inside the mod | `mirage.test("...", function() ... end)` in the mod's Lua, run by `uv run mirage mod test <folder>` |
| D3D9 only, no game objects | `mirage_testhost` (`tools/testhost`), rarely needed |

Default to a `selftest.cpp` step for any loader feature. A Lua `mirage.test` cannot see loader internals and only runs pure logic.

## 2. Write the step

Read two or three neighbouring steps before writing. `TestArms` and `TestOptionsMenu` are good recent models. Copy their shape:

```cpp
// <Plan step / feature>, with tests/mods/<fixture>: what is proven, the exact values expected and why
// (e.g. "bounds radius 63.8; the original's is 123.0"), and the state the step leaves behind.
void TestThing()
{
    Step &s = Begin("Mirage thing");
    Probe p(s);
    Module *m = modules::Find("Fixture Module Name");
    if (!m)
    {
        p.Problem("the Fixture Module Name module (tests/mods/<fixture>) is missing");
        End(s);
        return;
    }
    // read state on the game thread, toggle on the render thread, compare, record notes
    p.Check(1, true);
    End(s);
}
```

Then declare `void TestThing();` in `loader/src/selftest/harness.h` and add `{"Mirage thing", &TestThing, false},` to `FeatureList()` in `loader/src/selftest/runner.cpp`. Its position is run order: keep it before `"Mod tests"` and `"Engine death hook"` (that one restarts the checkpoint and must stay last). The fourth field `true` makes a step opt-in (measurement, run only when named).

### Rules that keep steps honest

- **Threads.** Read or change UObjects only inside `OnGameThread([&]{ ... })`. Toggle modules and touch ImGui only inside `OnRenderThread(...)`. Copy plain values out of the lambda; never keep a UObject pointer across ticks. A crash or race here takes the whole game down.
- **Waiting.** Use `WaitFor(seconds, cond)`, `WaitTicks(n)`, `WaitPlayerReady()`, `RestartAndWait()`. Do not use `Wait(seconds)` or `Sleep` to let something happen: the self-test runs with the frame cap off, so timed sleeps pass or fail by machine speed.
- **Assertions must discriminate.** Check a value that is only true if the feature worked: a mesh path, a radius, a counter that moved, a property that changed. Never assert something time, gravity or the default game state would satisfy anyway. Prove both directions when the feature can be switched: off gives the original, on gives the new value, off again restores it, and a respawned pawn gets the right one.
- **Problems name the evidence.** `p.Problem(fmt::format("on: the arms are {} (radius {:.1f}), not the box arms", ...))` - say what was seen and what was expected, so the report alone explains the failure.
- **Notes record measurements.** Push observed values to `s.notes` even when they pass; they make the next failure easier to read.
- **Errors in the log fail the step.** `p.Check` turns any error-level log line during the step into a problem. If the step provokes an error on purpose, call `p.Expect("part of the message")` first.
- **Leave the game as a player would have it.** Restore settings and module states at the end (the arms step ends with the mod on, as a player would run it). Later steps depend on it.
- Guard feature-gated code with the same `#if MIRAGE_FEATURE_...` the feature uses.

## 3. Fixture mod

If the step needs content or a script, add `tests/mods/<name>/` with a `mod.toml` whose header comment says which step uses it and what it proves. `tools/mirage_tools/example_mods.py` (`for_self_test`) picks up any folder with `main.lua`, `main.cs`, or a `content`/`levels`/`maps`/`routes`/`kismet`/`models` folder automatically. A native C++ fixture must be added to that function's list by name. Generated assets keep their generator script beside them (for example `make_box_arms.py`). Never commit files copied from the game install; list needed game packages in `GAME_PACKAGES` so the harness copies them from the player's install.

## 4. Build and run

1. Build: `uv run mirage build` (or `uv run mirage errors` to list everything wrong). Never run a bare `cmake --build`; the project hook blocks it.
2. Unit tests still pass: `uv run mirage test`.
3. Real game. The project hook blocks direct `mirage game-test`. Two ways:
   - Full run, automated: `tools\mirage-dev.cmd lane test --task <task>`. It takes the lease, snapshots `<game>/mirage`, and refuses if the game is already running. It asks for confirmation in attended mode.
   - Focused run on just your step: ask the user to run it themselves, because it bypasses the lane:
     `! uv run mirage game-test --no-build --only "Mirage thing"`
     Add `--minimized` if they want the window out of the way.

   Before either, tell the user the game window is about to open. CLAUDE.md requires announcing launches and getting permission for game install changes.
4. Read the result: step results come back from the run (`Binaries/mirage/selftest-result.json` in the game folder), and the full log is `Binaries/mirage/logs/mirage.log`. For a lane run, the logs are under the run directory the lane prints (`lane.json`, `run1.log`).

## 5. When a step fails

Read the problem text and notes first, then the log around `Self-test: <step>...`. Decide whether the feature is wrong or the test is. If the assertion was too strict, explain why before loosening it; do not loosen a check just to go green. A flaky step (passes on rerun) usually means a missing `WaitFor` on a state change. Fix the wait, not the timeout.

## 6. Finish

- Update `.memory/testing.md` or the feature's note if the test changes how something is verified; record lasting tradeoffs in `.memory/decisions/`.
- Mark the plan step's test in `docs/plan/mirage-plan.md` if it is a plan milestone.
- Report what ran, what passed, and anything only checked by data (not visually). Commit only a verified milestone, scoped, and only when the user wants it. Never push.
