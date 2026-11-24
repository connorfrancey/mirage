# Object Inspector

In the game, press **Insert** and enable **Misc → Object Inspector**. The **Mod Manager** also opens it. Use the module’s settings to change its live refresh rate from the default 10 Hz, or assign a toggle hotkey through Mirage’s keybind controls.

- **Picker** finds any loaded object by class, name or full path. **Actor filters** narrow the live actor list by exact class or subclasses, tag, name substring and distance in Unreal units. **Look at** traces from the current camera. **My pawn**, **My controller**, and **World info** select the current gameplay objects. Pin objects you intend to revisit or pass to a function.
- **Properties** shows the class chain and properties grouped by declaring class. Expand structs and arrays to inspect their children. An asterisk marks a difference from the archetype preview when the archetype has the same class. Hover a value for its default and any read-only reason. Use **Ctrl+F** to filter and **Esc** to deselect. **Changed only** filters the active property page.
- **Watch** follows property paths on other selections of the same class. Right-click a property name and choose **Watch property**. Array elements remain attached to their current inspection page because an index can start referring to another element.
- **Preview** displays a shaded model when you select a static or skeletal mesh, a mesh component, or an actor with meshes. Use the **Model** dropdown for actors with multiple meshes. Drag to orbit, scroll to zoom, and double-click to reset. The preview shows cooked geometry without textures. Skeletal meshes appear in their reference pose.
- **Functions** shows signatures for the selected object. Select a supported function, fill in its named parameters, and choose **Call function**. Pin an object in the Picker to use it as an argument. Native, latent, network, unsupported and unknown-layout calls are listed with a reason. Calls are logged and can have gameplay side effects outside the inspector’s property undo stack.
- **Changes** shows labeled transactions. **Undo** restores the latest edit, and **Revert all inspector changes** reverts the entire stack in reverse order. Closing or disabling the inspector reverts its changes. Closing the INSERT menu pauses reads.

**Outline selection** highlights the selected actor or placed component in cyan while the Inspector is visible. A bounded static mesh can show its feature edges once its preview loads. Skeletal meshes, multi-mesh actors, and objects with no available edge data use a box around their live bounds. A standalone mesh asset has no position in the level. Deselecting, hiding the Inspector, or changing levels clears the highlight.

## Tune movement and copy a reference

1. Choose **Picker → My pawn**, then filter **Properties** for `GroundSpeed`.
2. Open **Edit**, enter a modest difference from the current speed, and choose **Apply**. Undo it in **Changes** when finished.
3. Set **Copy as** to **Lua**, right-click `GroundSpeed`, and choose **Copy path as code**. The generated snippet looks up the new pawn each time your mod runs it, including after checkpoint restarts.

```lua
local object = mirage.pawn()
local value = object and object["GroundSpeed"]
```

Paste it into a game-thread callback such as your module’s tick. If you turn the tweak into a temporary configuration change in a mod, wrap its write in `mirage.transaction` so the mod can reverse it on unload. C# and C++ output use `GameObject` and `mirage::Object` respectively. An actor with a unique custom tag can be found again by class and tag. Otherwise the code uses the object’s full name, which can change when a runtime-spawned object is recreated.

## Reading and exporting safely

The render thread draws snapshots. The game thread resolves selections and references by slot, name, and class and checks property sizes and bounds before reading under a fault guard. A stale selection reads **The object is gone**. A null reference reads **None** and a non-null reference that fails validation reads **&lt;destroyed&gt;**. Maps, delegates, interfaces and unknown layouts display as unavailable. Config, const, native-only, default objects and array elements are read-only. **Edit** on a writable vector or rotator applies its three components together in one undo transaction. Expand the property to edit an individual component.

Only the active property page and expanded descendants refresh. String previews are bounded, arrays show 32 elements per page, and watches are sampled only while their tab is active. **Dump object** captures the unfiltered object, including the expanded branches and their active array pages, as JSON under `Binaries\mirage\dumps\`. Values in the dump are display previews.

Use `uv run mirage inspect-diff before.json after.json` to compare object metadata and property paths between two captures.

In **Edit**, **Freeze** sets a value and reapplies it on each game tick. The **Changes** tab lists frozen values even when another object is selected. **Unfreeze** restores the value from before the freeze. Frozen values clear on undo, object destruction, or inspector shutdown. Numeric watches plot the most recent 60 active-tab samples for the selected object.
