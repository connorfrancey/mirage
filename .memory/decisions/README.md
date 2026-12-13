# Architecture decisions

| Decision | Status |
| --- | --- |
| [0001 Preserve the native mod ABI](0001-native-mod-abi.md) | Accepted |
| [0002 Redirect packages before engine open](0002-package-overlays.md) | Accepted |
| [0003 Separate mod watching from lifecycle](0003-mod-watch.md) | Accepted |
| [0004 Separate the payload from its distribution envelope](0004-archive-envelope.md) | Specified, payload implemented |
| [0006 Inspect game objects through bounded snapshots](0006-object-inspector-snapshots.md) | Accepted |
| [0007 Give the live REPL an independent Lua session](0007-live-repl-session.md) | Accepted |
| [0008 Keep removed Kismet objects rooted until the level unloads](0008-reversible-kismet-removal.md) | Accepted |
| [0009 One Tracy path, MIRAGE_PROFILING as the diagnostics switch, hwinfo](0009-diagnostics-framework-build.md) | Accepted |
| [0010 Heavy data and logic in a 64-bit companion process](0010-companion-process-ipc.md) | Accepted |
| [0011 Drivable vehicles on the engine's SVehicle, from mod UnrealScript classes](0011-vehicles-engine-svehicle.md) | Accepted |

Use one record per durable tradeoff. Record the date, status, context, decision, reasoning, considered alternatives, consequences, and source evidence. Label retrospective comparisons when the original discussion is unavailable. When a decision changes, keep the old record and link it to its successor.
