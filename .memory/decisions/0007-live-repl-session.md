# 0007 Give the live REPL an independent Lua session

- Date 2026-11-23
- Status Accepted

The in-game and terminal clients need a consistent view of the live game after a mod reload. The existing mod evaluator runs arbitrary callbacks in the selected mod, so wrapping it in an undo transaction would leave non-property side effects outside undo.

Both clients share a budgeted Lua session on the game thread with object lookup and guarded property access. The session records reversible scalar writes under its own transaction owner and rolls back the current command on error. Console shutdown releases the session and reverts remaining edits. Mod scripts and the script editor retain the existing mod evaluator.

The terminal client connects to an opt-in named pipe restricted to the game’s Windows account. There is no network listener. The pipe worker handles I/O with bounded requests and queues evaluation on the game thread.

[REPL runtime](../../loader/src/runtime/mods/mod_lua.cpp) · [Named pipe](../../loader/src/features/misc/repl_pipe.cpp)
