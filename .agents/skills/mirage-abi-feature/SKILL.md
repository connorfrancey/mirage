---
name: mirage-abi-feature
description: Add a function or struct to Mirage's public mod API (the append-only MirageApi C ABI in loader/include/mirage/api.h) and carry it through every layer - runtime implementation, function table, ABI offset test, C# bindings, Lua binding, generated docs and a test. Use whenever a mod needs something the API doesn't expose yet, or the user says "add X to the API/ABI", "expose X to mods/Lua/C#", "new api function", "mods should be able to ...", or edits api.h. Also use to review an ABI change for layout breaks.
---

# Add a feature to the Mirage ABI

Native mods and the loader are built separately, so `MirageApi`'s layout is a contract: an old mod binary must keep working with a new loader. Read `.memory/decisions/0001-native-mod-abi.md` and `.memory/scripting.md` first. Use the latest addition (`menu_slider` / `menu_slider_value`, step 31) as the worked example and grep it across the tree; every layer below has a copy of it.

## 0. Does it need to be in the ABI?

- Already there under another name? Search `api.h` and `docs/api-reference.md`.
- Needed only by first-party Lua and doable with existing calls? Then it is a Lua helper, not an ABI entry.
- Engine data a mod can already reach through `sdk.hpp` / object calls? Prefer that.

Add to the ABI when mods of every language need a new runtime capability.

## 1. Design the signature

- C only: `MIRAGE_CALL`, fixed-width ints, `float`, `const char*` UTF-8, opaque handles (`MirageMod*`, `MirageObject*`), pointers to `size`-prefixed structs. No C++ types, no `bool`, no ownership crossing the boundary except through explicit create/remove calls.
- First parameter is `MirageMod* mod` when the result belongs to a mod: the runtime then owns cleanup on unload.
- Strings out: caller buffer + capacity, return the full length (see `postfx_error`).
- New struct: first field `uint32_t size`; later fields only ever appended; keep a `..._V1_SIZE` macro when old callers pass the smaller size.
- Write the comment the way the neighbours do: what it does, return values and failure value, lifetime ("Removed when the mod unloads"), and the thread it may be called on ("Any thread" / "Game thread"). The generated docs and C# come from this comment.

## 2. Change every layer, in this order

1. **`loader/include/mirage/api.h`**: append to the end of `MirageApi`, just before `} MirageApi;`, under a `/* ---- Area (step N) */` heading. Never insert, reorder, rename or change the type of an existing field - that shifts every later offset and silently breaks all compiled mods. ABI version stays; callers detect the field with `MIRAGE_API_HAS(api, field)`.
2. **Runtime implementation**: a `MIRAGE_CALL` function in the owning area (for gameplay/engine calls, `game_api::` in `loader/src/runtime/mods/mod_game.{h,cpp}`; world drawing in `world::`, etc.). Validate at the boundary: null mod, null pointers, out-of-range ids, another mod's handle. UObjects and engine mutations only on the game thread - if the call is "Any thread", queue the work to the game thread instead of touching the engine directly. Register anything created with the mod so unload removes it.
3. **Function table**: append the function at the end of the initializer list in `loader/src/runtime/mods/mods.cpp` (after `game_api::PortalClass` today). The order must match `api.h` exactly.
4. **`tests/test_abi.cpp`**: `MIRAGE_AT(new_field, <last offset + 4>);` (x86 pointers are 4 bytes). Add `static_assert`s for a new struct's size and key offsets, and mirror the struct in `managed/Mirage/Native/Structs.cs` by hand.
5. **C#**: `python tools/gen_csharp_api.py` regenerates `managed/Mirage/Native/Api.g.cs` (the build runs `--check` and fails when stale). Add the friendly wrapper in `managed/Mirage/Mod.cs` (pattern: `Bridge.Api->menu_slider(Handle, Utf8.Intern(label), ...)`).
6. **Lua**: the binding in the area's `loader/src/runtime/lua/lua_<area>.cpp`, declared in `lua_mod.h`, guarded with `MIRAGE_API_HAS(self.api_, field)` and a clear `luaL_error` when missing, then registered in that file's function list. Use a table argument when there are more than about three parameters (`mirage.menu_slider{label=..., min=...}`).
7. **Native C++ wrapper** (`loader/include/mirage/mirage.hpp`): only if the area already has wrappers there.
8. **Docs**: `uv run mirage docs api` regenerates `docs/api-reference.md` from `api.h`. Update `docs/mod-authoring-ai.md` or `docs/csharp-mods.md` if it changes how authors do something.

Never hand-edit `sdk/` (the project hook blocks it); that's the game SDK, regenerated through `tools/sdkgen`, and unrelated to this ABI.

## 3. Prove it

1. `uv run mirage build` then `uv run mirage test` - the ABI offset test and `gen_csharp_api.py --check` catch layout and binding drift.
2. A fixture mod calling it from Lua (and C# if the area has C# coverage) under `tests/mods/`, plus a self-test step - follow the `mirage-selftest` skill. Assert on what the call changed in the game, not only that it returned non-zero.
3. Check unload: disable/unload the fixture mod and confirm whatever the call created is gone.

## 4. Finish

Update `.memory/scripting.md` (or the area's note) if the surface changed shape, and add a decision record only for a lasting tradeoff. Report the new signature, every file touched, and the test results. Commit a scoped milestone only when asked; never push.
