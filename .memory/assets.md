# Asset and world data pipelines

## Cooked asset replacements

`content::Load` collects default-property changes, replacement assets, and custom animation clips. `texture_overlays` indexes package tables and plans replacements by object path. `BuildOverlay` serializes a derived package on demand and `file_redirect` steers incoming opens to it. The original game files stay untouched. A package already opened keeps its selected file for the session. [Content](../loader/src/runtime/content/content.cpp), [overlay planner](../loader/src/runtime/content/texture_overlays.cpp), [writer](../loader/src/runtime/content/texture_files.cpp), [redirector](../loader/src/runtime/content/file_redirect.h)

- Textures use image decoding and game-native mips and formats. Models use the Assimp-based `mirage model --convert` tool and source-checked `.mmesh` intermediates. `models` also owns skeletal replacement for already-loaded meshes. [Mesh format](../loader/src/runtime/content/mesh_file.h), [model runtime](../loader/src/runtime/content/models.cpp), [author docs](../docs/models.md)
- A skeletal replacement's sections with their own textures get the static path's `OwnMaterials` instances (`kTexturedParent`), written after the mesh in the in-memory copy. Other sections keep the original's materials. [Builder](../loader/src/runtime/content/model_files.cpp)
- `content/animations/<Name>.json` clips (`anim::Install`) add sequences. A clip named like a sequence in the player's mesh sets, in any case, takes that sequence over in place: its raw keys are used, the compressed pointers are nulled, and the game's notifies are kept. `Unregister` restores the saved fields. `mods/beta-faith` builds 304 such clips plus arms and sounds from beta packages with `make_content.py`. That content is gitignored. [Clips](../loader/src/runtime/anim/anim_clip.cpp)
- `content/sounds/<SoundNodeWave path>.ogg` replaces a cooked PC wave while the game's cue owns playback. `audio` is a separate WAV playback service backed by XAudio2. [Wave overlay](../loader/src/runtime/content/texture_files.cpp), [script audio](../loader/src/runtime/audio.h)

## Other asset entry points

`uv run mirage assets` opens the desktop browser backed by `build/asset-catalog.sqlite`. The `mirage_tools.asset_browser` package keeps the window and result model separate from SQLite queries, preview extraction, and the cube map viewer. `--rebuild` replaces the catalog file, so close open browser windows first on Windows. [Browser package](../tools/mirage_tools/asset_browser), [asset reader](../tools/sdkgen/assets.cpp)

Cube map previews resolve the six `TextureCube` face references and use the largest square mip shared by all six faces, capped at 1024 pixels per face. The native helper caches a horizontal cross PNG for both the static and look-around views. [Native preview](../tools/sdkgen/assets.cpp), [cube viewer](../tools/mirage_tools/asset_browser/cube.py)

The Material tab resolves cataloged instance parameters through the parent chain. Its offline swatch uses a selected 2D texture, recognized tint values, and roughness. Edits are session drafts for `MaterialInstanceConstant`. Export Lua writes a helper that calls the engine's named parameter setters. A Lua mod can invoke `require("apply_material")()` on the game thread after the target objects load. [Material editor](../tools/mirage_tools/asset_browser/material_editor.py), [material data and export](../tools/mirage_tools/asset_browser/material.py)

Level-layer TOML goes through `layers`; `maps`, `routes`, and `kismet_layers` own their respective data layouts. Author edits through those services and their in-game editor surfaces. [Layers](../loader/src/runtime/world/layers.h), [maps](../loader/src/runtime/world/maps.h), [routes](../loader/src/runtime/world/routes.h), [Kismet layers](../loader/src/runtime/kismet/kismet_layers.h)

Keep authored fixtures separate from original game content. Asset tests and previews read the player's CookedPC installation. [Testing](testing.md), [tooling](tooling.md)
