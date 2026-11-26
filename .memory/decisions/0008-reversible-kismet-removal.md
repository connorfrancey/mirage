# 0008 Keep removed Kismet objects rooted until the level unloads

- Date 2026-11-25
- Status Accepted

The Kismet editor and Kismet layers (`[[remove]]`) take a level's own ops and variables out of their sequence. Both must be able to put them back: an editor undo or discard, a layer undone when its mod unloads or its file changes. Once an object leaves `SequenceObjects`, nothing the garbage collector sees references it, and UE3 purges unreferenced objects periodically, not only on map changes. Rooting it (RF_RootSet) keeps it alive, but a rooted object keeps its outer chain (sequence, level, world) alive too. That chain would survive the next map load and keep the old world around.

`kismet::TakeOut` with a record roots the object and lists it. `PutBack` unroots it. `kismet::ReleaseKept` unroots every listed object when a level load starts (`game::OnLevelLoad(false)`, before the engine's load-time collection). After that, a later undo finds the object gone and skips it, as edits of an unloaded level already do. A removed event is disabled as well. Its originator's `GeneratedEvents` still lists it, and UE3's `SequenceEvent::ActivateEvent` dereferences `ParentSequence` unchecked, so an enabled event with no sequence would crash when it fires.

Rejected alternatives:
- Unlinking the object and leaving it in its sequence: no GC exposure, but an event still fires on its own, and the graph keeps showing it.
- Not rooting at all: undo would fail at random once a periodic purge freed the object.

[Kismet edit primitives](../../loader/src/runtime/kismet/kismet.h) · [Layers](../../loader/src/runtime/kismet/kismet_layers.h) · [Editor](../../loader/src/features/misc/kismet_editor.h)
