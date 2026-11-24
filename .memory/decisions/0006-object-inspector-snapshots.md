# 0006 Inspect game objects through bounded snapshots

- Date 2026-11-23
- Status Accepted

The inspector’s ImGui window runs on the render thread. An object can disappear or reuse its slot before the next UI interaction. Refreshing every value also makes a large class expensive to inspect.

Resolve `MirageHandle` identities on the game thread and provide display snapshots to ImGui. By default, refresh 24 top-level properties and the expanded branches at 10 Hz. Verify each member’s live extent and value shape before access. Give unsupported layouts a read-only reason. Record scalar writes as reversible changes, with callbacks that check the same handle and layout again during undo. Keep array elements read-only because indexes can change meaning between reads and undo.

Reading the engine on the render thread would violate its ownership rules. Reading the entire object every tick would pay for hidden fields, and caching property addresses across ticks could write into replacement objects. Bounded snapshots can lag by one refresh; commands resolve their target again on the game thread before acting.

[Object Inspector](../../loader/src/features/misc/object_inspector.cpp) · [Undo log](../../loader/src/runtime/changes.h)
