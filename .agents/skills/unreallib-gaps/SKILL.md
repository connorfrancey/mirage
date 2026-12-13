---
name: unreallib-gaps
description: Audit what Mirror's Edge's packages contain that UnrealLib (Mirage's UE3 package library, C:\dev\cpp\lib\UnrealLib-compiler) can't read, decode or write yet, rank the gaps by severity, and let the user pick what to add. Use whenever the user asks what UnrealLib is missing, which asset types it can't handle, what to add to UnrealLib next, whether UnrealLib can read/write X (physics assets, particle systems, levels, lightmaps, fonts, sound cues, distributions, terrain), or when a Mirage feature is blocked on writing a new kind of object into a generated package.
---

# UnrealLib gaps against Mirror's Edge

UnrealLib is Mirage's own UE3 package library (its own git repo at `C:\dev\cpp\lib\UnrealLib-compiler`, pulled into Mirage through CPM). It already covers a lot. Every package rewrites byte-identically, tagged properties are typed and exact, and the reflection classes have a decompiler and a compiler. The gaps are in native object data: the bytes a class's C++ `Serialize` adds after its properties. UnrealLib keeps those bytes raw, so copying an object always works. What it can't do for a gap class is decode the data (read it as meaningful values) or author it (build new data from scratch).

Read UnrealLib's `docs/assets.md` and `docs/compatibility.md` first. They are the authority on what is supported and verified. Read `.memory/unreal-engine.md` for the Mirror's Edge build facts.

## 1. Collect the evidence

```sh
python .agents/skills/unreallib-gaps/scripts/ul_gaps.py --top 60
python tools/pkg_query.py gaps --top 60   # exact native_bytes > 0 per class from build/packages.sqlite (includes DICE Td* classes)
```

`ul_gaps.py` joins three sources (`build/content-index.sqlite`, `Serialize(FArchive&)` in the 3717 reference source, and UnrealLib's `docs/assets.md` + `write_*` headers). Complement it with `python tools/pkg_query.py` (`gaps`, `object <path> --tree`, `props`, `classes --native-only`), which queries `build/packages.sqlite` (`python tools/pkg_dump.py` builds it once) without reading the game install.

Then fill in what the script can't see:

- **Feature-matrix gaps.** These are non-class areas from `docs/compatibility.md` marked partial or "not decoded": BSP tree, terrain, fonts, particles, physics assets, MapProperty values, thumbnails, T3D import of new objects, and writers for each reader.
- **DICE overrides.** Mirror's Edge is package version 536, licensee 43. Versions 531 to 536 and Td* classes may serialize differently from the 3717 source. A reader that fails exact consumption, or a `GameProfile::AssetRules` entry, is the signal. Run the corpus sweep to see the current state: `UNREALLIB_MIRRORSEDGE_DIR=<CookedPC> UNREALLIB_FIXTURE_SWEEP=1 build\msvc-x64-release\tests\UnrealLibTests.exe --gtest_filter=MirrorsEdgeAssetTests.*`. Build it with the MSVC environment, as the unreallib-build memory describes.
- **Mirage workarounds.** Check whether Mirage already gets around a gap at runtime. Textures and sounds are replaced on live objects (`loader/src/runtime/content/`), and meshes are built into generated packages (`runtime/content/models`). A workaround lowers a gap's severity unless a feature needs it inside a package, for example a new texture for a generated mesh's material.
- **Mirage demand.** Search the plan (`docs/plan/mirage-plan.md`) and open work for features that need the gap closed. For example, drivable vehicles (step 50) need a PhysicsAsset, which needs `RB_BodySetup` authoring. Level-editor features need `Level` and component data.

Size in the game isn't severity. Lightmaps are the biggest row and may matter least to mods.

## 2. Rate severity

| Severity | Means | Typical examples |
| --- | --- | --- |
| **Critical** | Blocks a planned or in-progress Mirage feature, or risks corrupt data (a reader that may consume the wrong bytes, or a suspected DICE layout change) | Authoring a PhysicsAsset or `RB_BodySetup` for vehicles; any reader failing exact consumption |
| **High** | Mods can't create this kind of content in a generated package and Mirage has no workaround, and the class is common in the game | Texture2D, SoundNodeWave or AnimSequence writers for new assets; SoundCue graphs; particle systems |
| **Medium** | Decoding needed only to inspect, export or show data in Mirage tools such as the asset browser, level editor or Object Inspector | StaticMeshComponent LOD and lightmap data, DecalComponent, Distribution lookup tables, Level actor lists, fonts |
| **Low** | Editor-only, cooker-only or rare data that mods won't touch | ShaderCache, PersistentCookerData, InterpCurveEdSetup, MetaData, FaceFX, Xbox LZX |

Back every rating with one line of evidence: the Mirage feature or plan step it blocks, the object count, or the failing check. Note the effort as well: a small `Serialize` such as a lookup table, a large one such as Level or BSP, or one that needs PhysX cooking such as convex hulls in `RB_BodySetup`.

## 3. Let the user decide

Show the list grouped by severity in one table: gap, read or write, evidence, what it unlocks for Mirage, and rough effort. Recommend the top two or three. Then ask with `ask_question` (multi-select, up to four options per question, more questions if needed) which gaps to add. Don't start implementing until the user has chosen. The choice decides which repo gets the work and in what order.

## 4. For each chosen gap

Keep the work in UnrealLib, in that repo's style (read its `docs/development.md`):

1. Reader first. Decode the native data and consume it exactly, using the 3717 source for the layout and checking it against the corpus. Record Mirror's Edge deviations in its `GameProfile`.
2. Writer if authoring is needed, starting with a corpus byte round trip: read every object of the class and write it back identically. Then build new data from parameters (`write_static_mesh` and `write_skeletal_mesh` are the models).
3. Add a corpus check in `MirrorsEdgeAssetTests`, unit tests, and a fuzz seed when it's a new parser. Update the `docs/assets.md` row and the `docs/compatibility.md` matrix with verified numbers.
4. Commit in the UnrealLib repo, separately from Mirage. Then move Mirage's pin, use the new API where the feature needs it (`uv run mirage build`, `uv run mirage test`), and record the change in `.memory/dependencies.md`.

Never commit game-derived output, such as fixture dumps or extracted assets, to either repo. Push only when asked.
