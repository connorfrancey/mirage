# Resource Packs & Full-Game Texture Pipeline Design

**Date:** 2026-11-29  
**Status:** Approved  
**Scope:** Asset tool texture dumper, offline resource pack builder (`.mrp` / `.mrpd`), and Mirage loader streaming resource pack support (v1: textures; format extensible to future resource kinds).

---

## 1. Intent & Why

Mod authors and artists want to create **AI/HD upscales** (2x–4x resolution) and **artistic full-game overhauls** that can replace every texture in Mirror's Edge (2008, UE3 build 3716, 32-bit x86, D3D9) — packaged as **Resource Packs** so the same pack format, discovery, and UI can later expand beyond textures (sounds, meshes, animations, materials).

Today, Mirage supports replacing individual textures via `content/textures/<Full.Object.Path>.png|dds` inside a mod. That pipeline works for a handful of assets, but breaks down at full-game scale:
1. There is no way to bulk-export all ~12,962 textures from `CookedPC` at full resolution.
2. Re-encoding thousands of PNGs to DXT on the fly inside the game stalls level loads.
3. Current overlays mark every replaced texture `NeverStream` and inline all mips into every map copy. For thousands of 2K–4K textures, that duplicates gigabytes of uncompressed map overlays on disk and exhausts Mirror's Edge's 32-bit virtual address space and D3D9 VRAM budget.

This design provides an end-to-end pipeline: **dump** all game textures → **edit/upscale** in a folder → **pack** offline into a compiled resource pack (`.mrp`) → **load** in Mirage with native UE3 mip streaming preserved.

---

## 2. Goals, Non-Goals, and Anti-Goals

### Goals
- **Complete texture dump**: Export all unique textures from `CookedPC` (6,379 `Texture2D`, 6,499 `LightMapTexture2D`, 80 `TextureCube` / faces, 3 `TextureFlipBook`, 1 `ShadowMapTexture2D`) at full resolution (mip 0, resolving streamed mips from storage packages), with filtering options so AI upscalers can skip baked lightmaps by default or include everything.
- **Fast offline resource pack builder**: Convert a folder of edited textures (PNG, TGA, BMP, JPG, DDS) into a compiled resource pack (`.mrp` + `.mrpd` shards) with pre-generated mip chains and game-native pixel formats (DXT1, DXT3, DXT5, A8R8G8B8, G8), parallelized across CPU cores.
- **Extensible format**: Tag entries with `ResourceKind` (v1: `Texture2D = 1`) so future asset types can be added without breaking v1 packs.
- **Streaming full-game loader support**: Load one or more resource packs in Mirage that can replace every texture in the game while preserving UE3's native mip streaming so 2K/4K upscales stay within the 32-bit memory budget.
- **Clean user & mod workflow**: Support standalone resource packs in `mirage/resource-packs/` (with enable/disable and priority ordering in the Mirage menu) as well as packs shipped inside normal mods (`content/resource-packs/*.mrp`), while remaining 100% compatible with existing per-file `content/textures/` mod overrides.
- **Original game files untouched**: `CookedPC` is never modified on disk.

### Non-Goals
- Packing non-texture resource kinds in v1 (format reserves `ResourceKind` tags; only textures are built/applied in v1).
- Modifying material shaders, UV layouts, or mesh assignments (covered by existing material/model tools).
- Live hot-swapping of already-loaded `UTexture2D` objects mid-level without a map reload/restart.
- Re-compressing map overlays with LZO (uncompressed overlays with external streamed mips are small and fast to build).
- Supporting non-D3D9 formats (BC7/DX10 DDS) that Mirror's Edge's D3D9 renderer cannot load.

### Anti-Goals
- **Breaking 32-bit memory limits**: Never force large streamable textures to `NeverStream` with inline 2K/4K mips.
- **Silent 2 GiB overflow**: UE3 build 3716 stores external bulk-data offsets as signed 32-bit `int32` (max ~2 GiB). A monolithic 4K pack file would overflow offsets; data must be sharded below the 2 GiB limit.
- **Breaking existing mods**: Existing `content/textures/` replacements must continue to work and layer cleanly with resource packs.

---

## 3. Constraints

- **32-bit x86 process**: Both `MirrorsEdge.exe` and `mirage_assets` are 32-bit x86. Tools that walk all 2,426 `CookedPC` packages must rotate `UnrealLib::Linker` periodically (as `mirage_assets catalog` already does).
- **UE3 build 3716 (`file_version == 536`)**:
  - `UTexture2D` stores `SizeX`, `SizeY`, `Format`, `MipTailBaseIdx`, `NeverStream`, `LODBias`, and `TextureFileCacheName` (`FName`, offset `0x00E4`).
  - Each `FTexture2DMipMap` has an `FUntypedBulkData` whose `BulkDataOffsetInFile` is a 32-bit signed integer (`int32`, max `2,147,483,647` bytes).
  - Supported D3D9 pixel formats: `PF_DXT1`, `PF_DXT3`, `PF_DXT5`, `PF_A8R8G8B8`, `PF_G8`.
- **Thread ownership**: Package overlay building runs on the background worker / file-opening thread (using `files::Bypass`); ImGui controls run on the render thread; engine state stays on the game thread.
- **Build system**: All builds and tests go through `uv run mirage`.

---

## 4. Approaches Considered

### Approach A — Compiled Resource Pack + Streaming-Aware Package Overlays *(Chosen)*
Pre-encode edited textures offline into a sharded binary resource pack (`.mrp` index + `< 1.5 GiB` `.mrpd` raw-mip data shards). Extend Mirage's existing `texture_overlays` + `file_redirect` pipeline so replaced streamable textures inline only their small tail mips (≤ 64×64) in the on-demand map overlay while pointing large mips (`BULKDATA_StoreInSeparateFile`) at byte offsets in the pack's data shards via `TextureFileCacheName` + `file_redirect`.
- **Trade-offs**: Reuses proven UnrealLib + `file_redirect` infrastructure with zero fragile engine-memory hooks; preserves UE3's native streamer, VRAM budget, and LOD groups; no runtime DXT encoding; overlays stay small. Still writes a per-map overlay cache for opened maps, and pack toggles apply on next map load / restart.

### Approach B — Compiled Pack + Native `UTexture2D` Memory Hook
Hook `UTexture2D::Serialize` / `PostLoad` in `MirrorsEdge.exe` to patch `SizeX`/`SizeY`/`Format`/`Mips` in memory before D3D9 resource creation.
- **Trade-offs**: Avoids map-overlay disk cache and could enable live reload, but requires reverse-engineering and hooking UE3's internal `UTexture2D`, `FUntypedBulkData`, and `GMalloc` allocators — significantly higher crash and maintenance risk.

### Approach C — Direct3D 9 `CreateTexture` Pixel-Hash Swapping (TexMod-style)
Hook `IDirect3DDevice9::CreateTexture` / `UnlockRect` and swap textures by pixel hash.
- **Trade-offs**: Fights UE3 mip streaming (textures upload partial mips first), stalls loading with hashing, loses object-path identity from the dump tool, and bypasses UE3's VRAM streaming budget. Rejected.

---

## 5. Detailed Design

### 5.1 Asset Tool: Full Texture Dump

Extend `mirage_assets` ([tools/sdkgen/assets.cpp](file:///c:/dev/cpp/mirage/tools/sdkgen/assets.cpp)) and `uv run mirage assets` ([tools/mirage_tools/cli.py](file:///c:/dev/cpp/mirage/tools/mirage_tools/cli.py)):

- **Native subcommand**:
  ```
  mirage_assets dump-textures <CookedPC> <out_dir> [--format png|dds] [--include-lightmaps] [--include-cubemaps] [--filter <substr>] [--overwrite]
  ```
- **Python CLI entry point**:
  ```
  uv run mirage assets --dump-textures <out_dir> [--format png|dds] [--include-lightmaps] [--include-cubemaps] [--filter <substr>] [--overwrite]
  ```
  *(When `--dump-textures` is passed, `mirage assets` runs the dump directly instead of opening the GUI browser.)*
- **Behavior**:
  - Walks every `.upk` / `.me1` under `CookedPC`, rotating `UnrealLib::Linker` every `kPackagesPerLinker` packages to stay well within 32-bit memory.
  - Deduplicates textures by lowercase full object path (`FullPath(pkg, idx, file, path)`). When a texture appears in multiple packages, prefers the copy with the highest-resolution readable mip 0 (resolving external mips from `storage_package` via the linker).
  - **Default scope**: dumps `Texture2D` and `TextureFlipBook` (the 6,382 editable game textures). `--include-lightmaps` adds `LightMapTexture2D` (6,499) and `ShadowMapTexture2D` (1). `--include-cubemaps` tags/includes `TextureCube` face textures explicitly.
  - **Output layout**: `<out_dir>/<Package>/<Group>/.../<TextureName>.png` (or `.dds`).
    - Example: `B_BD_Commercial.BD_Commercial_01.T_BD_15_01_DA` → `<out_dir>/B_BD_Commercial/BD_Commercial_01/T_BD_15_01_DA.png`.
  - **Dump manifest (`<out_dir>/mirage-textures.json`)**:
    - Records every dumped texture's exact lowercase `path`, `file` (relative path), `class`, `width`, `height`, `format` (`PF_DXT1`, `PF_DXT5`, etc.), `srgb`, `compression_settings`, `lod_group`, `never_stream`, and `source_hash` (FNV-1a 64-bit hash of the dumped file) so the pack builder can preserve original pixel formats automatically and support `--only-modified`.
  - **Resume / progress**: Skips already-dumped files unless `--overwrite` is set, and prints periodic progress (`[1200/6382] ...`).
  - **DDS dump mode (`--format dds`)**: Writes raw DXT/BGRA/G8 mip bytes with a standard 128-byte DDS header without decode/re-encode loss.

---

### 5.2 Resource Pack Format (`.mrp`) & Offline Pack Builder

#### Pack On-Disk Layout
A resource pack named `<name>` consists of:
1. **`<name>.mrp`** — binary index + pack metadata file (typically a few hundred KB to a few MB even for all 12,962 textures).
2. **`<name>_000.mrpd`, `<name>_001.mrpd`, ...** — raw payload data shard files, each capped at **1.5 GiB** (`1,610,612,736` bytes) so every byte offset fits comfortably inside UE3's signed 32-bit `BulkDataOffsetInFile`.

**`.mrp` Binary Header & Index (little-endian, versioned):**
- Magic: `"MRPK"` (4 bytes), `uint32 version = 1`, `uint32 flags`.
- Pack metadata (UTF-8 length-prefixed strings): `id`, `name`, `author`, `version_str`, `description`, `uint64 pack_hash` (FNV-1a 64-bit hash over shard hashes + index, used for overlay cache invalidation and unique `TextureFileCacheName` derivation).
- `uint32 shard_count` + shard table (each shard's relative filename + `uint64 byte_size` + `uint64 content_hash`).
- `uint32 entry_count` + sorted array of `ResourceEntry` records (sorted by `(kind, object_path)` for `O(log N)` lookup and deterministic builds):
  - `uint8 kind` (`ResourceKind::Texture2D = 1`; future values reserved for `Sound = 2`, `StaticMesh = 3`, `SkeletalMesh = 4`, etc.)
  - `string object_path` (lowercase full UE3 path, e.g. `b_bd_commercial.bd_commercial_01.t_bd_15_01_da`)
  - `uint32 payload_meta_size` (allows unknown future `ResourceKind` entries to be cleanly skipped by older readers!)
  - For `ResourceKind::Texture2D`:
    - `uint16 width`, `uint16 height`
    - `uint8 pixel_format` (`UnrealLib::Assets::PixelFormat`)
    - `uint8 flags` (`kForceNeverStream = 1`, `kSrgb = 2`)
    - `uint8 mip_count`, `uint8 first_inline_mip` (index of first mip with `max(w, h) <= 64`, or `0` if small)
    - `MipRecord[mip_count]`:
      - `uint16 width`, `uint16 height`
      - `uint16 shard_index`
      - `uint32 offset` (byte offset in shard, always `< 1.5 GiB`)
      - `uint32 byte_size`

#### Pack Builder Tool (`mirage_pack` + `uv run mirage pack`)
- **Native C++ executable** (`tools/sdkgen/pack.cpp`, target `mirage_pack`), linking `UnrealLib::Linker`, `UnrealLib::Assets`, `stb_headers`, `glaze::glaze`, and compiling `loader/src/runtime/content/texture_files.cpp` + `resource_pack.cpp` + `stb_impl.cpp` directly (one source of truth for DXT1/3/5/A8R8G8B8/G8 encoding and mip generation).
- **CLI commands**:
  - `uv run mirage pack build <input_dir> <output.mrp> [options]`
    - `--name <display name>` / `--author <author>` / `--pack-version <ver>` / `--description <text>`
    - `--manifest <mirage-textures.json>` (auto-detected if `<input_dir>/mirage-textures.json` exists)
    - `--cooked <CookedPC>` (fallback to look up original formats from game packages if no manifest is present)
    - `--only-modified` (skip files whose hash matches the unmodified dump recorded in `mirage-textures.json`)
    - `--max-size <N>` (optional cap, e.g. `2048` or `4096`, downsampling oversized inputs)
    - `--threads <N>` (default: hardware concurrency)
    - `--format-override <fmt>` (optional override; default uses each texture's original game format, upgrading `PF_DXT1` → `PF_DXT5` automatically if the edited PNG introduces non-opaque alpha when `--auto-alpha` is enabled, default on)
  - `uv run mirage pack inspect <pack.mrp>` — prints metadata, shard count/sizes, resource counts by kind, format breakdown, and total bytes.
  - `uv run mirage pack verify <pack.mrp>` — validates header, shard files, offset bounds, and mip byte sizes.
- **Input folder conventions** (supports both layouts):
  1. Nested folder tree from `dump-textures`: `<input_dir>/<Package>/<Group>/<Texture>.png|dds|tga|bmp|jpg` → object path `<package>.<group>.<texture>`.
  2. Flat dot-separated files (same as mod `content/textures/`): `<input_dir>/<Package>.<Group>.<Texture>.png|dds` → object path `<package>.<group>.<texture>`.
  - Normalized to lowercase dot-separated object paths; duplicates fail with a clear error.
- **Streaming / low-memory build**: Encodes textures in parallel batches and streams mip bytes directly to the active `.mrpd` shard, rolling to the next shard at 1.5 GiB.

---

### 5.3 Loader Support for Resource Packs

#### Discovery, Storage, and Priority
- **Standalone folder**: `<mirage_dir>/resource-packs/` — Mirage scans for `*.mrp` files (both directly inside `resource-packs/` and one level deep in `<pack-folder>/<name>.mrp`).
- **Mod integration**: Mods can also include `.mrp` files under `content/resource-packs/*.mrp`, which activate/deactivate with the mod's lifecycle.
- **Priority & stacking *(fixed-tier layering)***:
  1. **Standalone packs** (`mirage/resource-packs/`) in user-defined priority order (persisted in Mirage's config; later/higher-priority packs override earlier ones per asset).
  2. **Mod-shipped `.mrp` packs** (`content/resource-packs/*.mrp`) in mod activation order, applied on top of standalone packs.
  3. **Individual mod `content/textures/` files** (highest priority, so a small character or HUD mod always overrides a base 4K upscale pack).
- **UI**: Add a **Resource Packs** module under Misc (alongside Mod Manager) showing standalone packs with metadata (name, author, resource count, total size), enable/disable checkboxes, up/down priority buttons, a read-only section listing active mod-shipped `.mrp` packs, and status (indexed packages, active replacements, problems, >2048px LOD note, and whether a map reload/restart is needed for already-opened packages).

#### Streaming-Aware Overlay Builder & File Redirection
1. **Pack index loading (`resource_packs.h/.cpp`)**:
   - Reads only the `.mrp` header + index table into memory and validates that all referenced `.mrpd` shard files exist.
   - Registers each active shard with `file_redirect` under a deterministic virtual `.tfc` filename inside `CookedPC`:
     `CookedPC\MirageRP_<pack_hash_8>_<shard_3>.tfc` → `<path/to/pack>_<shard_3>.mrpd`.
   - Exposes a unified replacement source to `texture_overlays` alongside file-based `Replacement` entries.
2. **Streaming-preserving `UTexture2D` rewrite in `BuildOverlay`**:
   - For each matched `Texture2D` (or `LightMapTexture2D` / `TextureFlipBook`) export in an opened package:
     - Determine whether the original texture was streamable (`!NeverStream` and had external mips or `max(w, h) > 64`).
     - **If streamable**:
       - Set `SizeX`, `SizeY`, `Format`, `MipTailBaseIdx` from the pack entry, and reset per-texture `LODBias = 0` *(global `TdEngine.ini` `TextureLODSettings` / `MaxLODSize` is left untouched in v1, with a log/UI note if a pack has > 2048px textures)*.
       - Set `NeverStream = false`.
       - Set `TextureFileCacheName = "MirageRP_<pack_hash_8>_<shard_3>"`.
       - For mips `0 .. first_inline_mip - 1` (larger than 64×64): write `BulkData` with `flags = BulkDataFlag::StoreInSeparateFile` (0x01), `element_count = byte_size`, `size_on_disk = byte_size`, `offset_in_file = mip.offset` (pointing directly into the `.mrpd` shard).
       - For mips `first_inline_mip .. mip_count - 1` (≤ 64×64 tail mips): read those few KB from the `.mrpd` shard and write them inline (`flags = 0`) into the overlay.
     - **If non-streamable** (e.g. UI textures, cubemap faces, lightmaps, small textures, or `kForceNeverStream`):
       - Read all mips from the `.mrpd` shard and write them inline with `NeverStream = true` (no runtime PNG decode or DXT compression).
3. **Engine `.tfc` lookup verification (implementation gate #1)**:
   - Before writing the streaming serializer, verify in `MirrorsEdge.exe` (via `ghidra-cli`) how `UTexture2D` / `FStreamingManagerTexture` resolves `TextureFileCacheName`:
     - Check whether it opens `<CookedPC>\<TextureFileCacheName>.tfc` directly via `CreateFileW` (already intercepted by `file_redirect`), or queries `GPackageFileCache->FindPackageFile` (which scans `CookedPC` at startup).
     - If `GPackageFileCache` requires the `.tfc` to be discoverable at startup, extend `file_redirect` to also virtualize `FindFirstFileW`/`FindNextFileW` for `*.tfc` in `CookedPC` (or hook `FindPackageFile`), keeping `CookedPC` untouched on disk.
     - **Fallback if `.tfc` streaming is absent in build 3716**: Do **not** duplicate storage `.upk`s or rename texture outers. Instead, stop after Gate #1 and confirm adding a narrow hook on UE3's streaming filename lookup so external mips still stream directly from `.mrpd` shards.
4. **Overlay caching & performance**:
   - `OverlayPath` hashes the pack's `pack_hash` + entry metadata instead of hashing thousands of individual file paths/mtimes.
   - Because pack mips are pre-encoded and large mips are not copied into the map overlay, rewriting even a map with 500 replaced textures takes tens of milliseconds and produces a small overlay file.
