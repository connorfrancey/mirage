# Resource Packs & Full-Game Texture Pipeline Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Add full-game texture dumping to `mirage assets`, an offline `.mrp`/`.mrpd` Resource Pack builder (`mirage pack`), and streaming-preserving Resource Pack loading + UI in Mirage.

**Architecture:** Extend `mirage_assets` (`tools/sdkgen/assets.cpp`) to dump all deduplicated full-res textures from `CookedPC` with a `mirage-textures.json` manifest. Add a pure C++20 `.mrp`/`.mrpd` binary format (`loader/src/runtime/content/resource_pack.h/.cpp`) shared by a new `mirage_pack` CLI tool and `Mirage.dll`, keeping each texture's external mips in one `< 1.5 GiB` shard so UE3's signed 32-bit `BulkDataOffsetInFile` never overflows. Extend `BuildOverlay`, `file_redirect`, `texture_overlays`, and `content` to stream large mips directly from `.mrpd` shards via `TextureFileCacheName` while inlining tail mips (≤ 64×64), layered as standalone packs → mod `.mrp` packs → mod `content/textures/`.

**Tech Stack:** C++20 (`UnrealLib::Linker`, `UnrealLib::Assets`, `stb_image`/`stb_dxt`, `glaze`, GoogleTest), Python 3 / Click (`tools/mirage_tools/cli.py`), ImGui / Win32 (`Mirage.dll`), `ghidra-cli` for Gate #1 verification.

**Spec:** [2026-11-29-resource-packs-design.md](file:///c:/dev/cpp/mirage/docs/superpowers/specs/2026-11-29-resource-packs-design.md)

## Global Constraints

- Build and test strictly through `uv run mirage` (never bare `cmake --build`).
- Target platform is 32-bit Windows x86 (`MirrorsEdge.exe`, `Mirage.dll`, `mirage_assets`, `mirage_pack`); tools walking `CookedPC` must rotate `UnrealLib::Linker` every few packages.
- UE3 build 3716 (`file_version == 536`): `BulkDataOffsetInFile` is signed 32-bit `int32` (max `2,147,483,647` bytes); default shard cap is `1,610,612,736` bytes (`1.5 GiB`), and all external mips of a single texture must reside in the same shard (one `TextureFileCacheName` per `UTexture2D`).
- Supported D3D9 pixel formats: `PF_DXT1`, `PF_DXT3`, `PF_DXT5`, `PF_A8R8G8B8`, `PF_G8`.
- `CookedPC` is never modified on disk; all redirects go through `file_redirect`.
- Thread ownership: UE objects/mutations on game thread, ImGui on render thread, overlay building on worker/opening thread with `files::Bypass`.
- Never run the real game (`mirage game-test`) without announcing it and getting user permission.

## Review Focus

1. **Single-shard atomicity on rollover:** When adding a texture would push the current `.mrpd` shard past `max_shard_bytes`, the writer must roll to a new shard *before* writing mip 0 so all mips of that texture share one `shard_index` (pinned in Task 3).
2. **Oversized, non-power-of-two, and alpha-introduced PNGs:** Non-PoT images resample to nearest PoT, `--max-size` clamps dimensions, and `--auto-alpha` upgrades `PF_DXT1` → `PF_DXT5` when an edited PNG has any pixel with `alpha < 255` (pinned in Task 4).
3. **Missing, truncated, or out-of-bounds `.mrpd` shards:** `VerifyPack` and `ResourcePackReader::Open` must reject missing/truncated shards or out-of-bounds mip offsets with a descriptive error instead of crashing or reading garbage (pinned in Task 3).
4. **Duplicate object paths across nested and flat inputs:** Having both `Pkg/Grp/Tex.png` and `Pkg.Grp.Tex.dds` (or case-differing duplicates) in the same input folder must fail fast with a clear error naming both files (pinned in Task 4).
5. **Forward-compatible unknown `ResourceKind` entries:** A `.mrp` containing an unknown `ResourceKind` value (e.g. `99`) must be parsed cleanly by v1 readers by skipping `payload_meta_size` bytes without failing (pinned in Task 3).

---

### Task 1: Gate #1 — Verify `TextureFileCacheName` (`.tfc`) Streaming in `MirrorsEdge.exe`

**Files:**
- Modify: `.memory/unreal-engine.md` (record verified `.tfc` streaming findings)

**Interfaces:**
- Produces: Confirmed `.tfc` lookup path in `MirrorsEdge.exe` (direct `CreateFileW` on `CookedPC\<Name>.tfc` vs `GPackageFileCache->FindPackageFile` vs absent).

- [ ] **Step 1: Inspect `MirrorsEdge.exe` via `ghidra-cli`**

Run `python .agents/skills/ghidra-cli/scripts/gq.py status` (or start headless with `ghidra_serve.py start` if needed), then search strings for `.tfc` and `TextureFileCacheName` (`gq.py strings ".tfc"`, `gq.py xrefs <addr>`, `gq.py decomp <fn> --grep "tfc|TextureFileCache"`).

- [ ] **Step 2: Record the exact lookup behavior in `.memory/unreal-engine.md`**

Document:
1. Whether `UTexture2D` / `FStreamingManagerTexture` reads `TextureFileCacheName` (`0x00E4`) and constructs `<CookedPC>\<Name>.tfc` directly or via `GPackageFileCache->FindPackageFile`.
2. Whether `file_redirect` needs only `CreateFileW`/`GetFileAttributesExW` or also `FindFirstFileW`/`FindNextFileW` for `*.tfc` in `CookedPC`.
3. **Gate check:** If build 3716 does *not* support `.tfc` streaming at all, **STOP** and report to the user to confirm adding a narrow streaming-filename hook before continuing to Task 5.

- [ ] **Step 3: Commit**

```bash
git add .memory/unreal-engine.md
git commit -m "docs: record Mirror's Edge TextureFileCacheName streaming behavior"
```

---

### Task 2: Asset Tool — Full-Resolution Texture Dumper (`mirage assets --dump-textures`)

**Files:**
- Modify: `tools/sdkgen/assets.cpp` (add `DumpTextures` subcommand and DDS writer helper)
- Modify: `tools/mirage_tools/cli.py:1100-1142` (add `--dump-textures`, `--format`, `--include-lightmaps`, `--include-cubemaps`, `--filter`, `--overwrite` options to `mirage assets`)
- Test: `tests/test_asset_dump.py` (or `tests/test_textures.cpp` helper test + CLI smoke test against `CookedPC` with `--filter`)

**Interfaces:**
- Consumes: `UnrealLib::Assets::read_texture2d`, `decode_mip`, `surface_size`, existing `FullPath` & `Reader` in `tools/sdkgen/assets.cpp`.
- Produces:
  - `mirage_assets dump-textures <CookedPC> <out_dir> [--format png|dds] [--include-lightmaps] [--include-cubemaps] [--filter <substr>] [--overwrite]`
  - `uv run mirage assets --dump-textures <out_dir> [--format png|dds] [--include-lightmaps] [--include-cubemaps] [--filter <substr>] [--overwrite]`
  - `<out_dir>/mirage-textures.json` manifest with fields: `version` (1), `format` (`"png"`/`"dds"`), `textures` array of `{ "path", "file", "class", "width", "height", "format", "srgb", "compression", "lod_group", "never_stream", "source_hash" }`.

- [ ] **Step 1: Add `DumpTextures` CLI parsing and DDS header writer to `tools/sdkgen/assets.cpp`**

Implement:
- `WriteDds(const fs::path& out, const Texture2D& tex, const Package& pkg, Linker& linker)`: writes a standard 128-byte DDS header (`DDS `, `PF_DXT1`/`DXT3`/`DXT5`/`A8R8G8B8`/`G8`) + all readable mips (from mip 0 down) directly from raw mip payload bytes without decode/re-encode loss.
- `DumpTextures(const fs::path& cooked, const fs::path& outDir, const DumpOptions& opt)`:
  - Walks all `.upk`/`.me1` under `cooked`, rotating `Reader` every `kPackagesPerLinker` packages.
  - Default classes: `Texture2D` and `TextureFlipBook`. `--include-lightmaps` adds `LightMapTexture2D` and `ShadowMapTexture2D`. `--include-cubemaps` ensures `TextureCube` face references are included/tagged.
  - Deduplicates by lowercase `FullPath`, preferring the copy with the largest readable mip 0 (`decode_mip` / raw payload resolved via `linker` from `storage_package`).
  - Writes `<out_dir>/<Package>/<Group>/.../<TextureName>.png` (or `.dds`), skipping existing files unless `--overwrite`.
  - Computes 64-bit FNV-1a `source_hash` of each written file and writes `<out_dir>/mirage-textures.json`.
  - Prints periodic progress (`[N/total] ...`) and summary counts.
- Wire `mode == "dump-textures"` into `main()` and update the usage text.

- [ ] **Step 2: Wire `--dump-textures` into `tools/mirage_tools/cli.py`**

Extend `assets()` (`cli.py:1100-1142`) with `--dump-textures PATH`, `--format [png|dds]`, `--include-lightmaps`, `--include-cubemaps`, `--filter TEXT`, `--overwrite`. When `--dump-textures` is provided, build `mirage_assets` if missing/stale and invoke `[str(tool), "dump-textures", str(cooked), str(dump_textures), ...]` directly without launching the PyQt6 browser.

- [ ] **Step 3: Build `mirage_assets` and verify filtered dump against `CookedPC`**

Run:
```bash
uv run mirage build --with sdkgen -t mirage_assets
uv run mirage assets --dump-textures build/test-dump --filter T_Bag_D --overwrite
```
Expected: Exits 0, writes `build/test-dump/Bag/T_Bag_D.png` (or its exact package/group path) and `build/test-dump/mirage-textures.json` with valid JSON, dimensions `512x1024`, format `PF_DXT1`, and non-zero `source_hash`. Also verify `--format dds` produces a valid `.dds` file readable by `ParseDds`. Clean up `build/test-dump` after verification.

- [ ] **Step 4: Commit**

```bash
git add tools/sdkgen/assets.cpp tools/mirage_tools/cli.py
git commit -m "feat(assets): add full-resolution texture dump mode and manifest"
```

---

### Task 3: Resource Pack Binary Format (`.mrp` / `.mrpd`) & Verification

**Files:**
- Create: `loader/src/runtime/content/resource_pack.h`
- Create: `loader/src/runtime/content/resource_pack.cpp`
- Create: `tests/test_resource_pack.cpp`
- Modify: `tests/CMakeLists.txt:171-186` (add `resource_pack.cpp` and `test_resource_pack.cpp` to `unreallib_tests`)

**Interfaces:**
- Consumes: `UnrealLib::Assets::PixelFormat`, `mirage::textures::Encoded`, `mirage::textures::Mip`, `mirage::textures::NormalizePath`.
- Produces (namespace `mirage::packs`):
  - `enum class ResourceKind : std::uint8_t { Texture2D = 1 };`
  - `constexpr std::uint32_t kDefaultMaxShardBytes = 1610612736u; // 1.5 GiB`
  - `struct PackMetadata { std::string id, name, author, version, description; std::uint64_t packHash = 0; };`
  - `struct ShardInfo { std::string filename; std::uint64_t byteSize = 0; std::uint64_t contentHash = 0; };`
  - `struct MipRecord { std::uint16_t width = 0, height = 0, shardIndex = 0; std::uint32_t offset = 0, byteSize = 0; };`
  - `struct TextureEntry { std::string objectPath; std::uint16_t width = 0, height = 0; UnrealLib::Assets::PixelFormat format; std::uint8_t flags = 0; std::uint8_t firstInlineMip = 0; std::vector<MipRecord> mips; };`
  - `struct PackIndex { PackMetadata meta; std::vector<ShardInfo> shards; std::vector<TextureEntry> textures; /* sorted by objectPath */ };`
  - `class PackWriter { explicit PackWriter(const std::filesystem::path& mrpPath, PackMetadata meta, std::uint32_t maxShardBytes = kDefaultMaxShardBytes); void AddTexture(const std::string& objectPath, const textures::Encoded& encoded, std::uint8_t flags, int inlineThreshold = 64); PackIndex Finish(); };`
  - `class PackReader { static PackReader Open(const std::filesystem::path& mrpPath); const PackIndex& Index() const; const TextureEntry* FindTexture(std::string_view normalizedPath) const; std::vector<std::byte> ReadMip(const MipRecord& mip) const; std::filesystem::path ShardPath(std::uint16_t shardIndex) const; std::string VirtualTfcName(std::uint16_t shardIndex) const; };`
  - `struct VerifyResult { bool ok = true; std::vector<std::string> errors; };`
  - `VerifyResult VerifyPack(const std::filesystem::path& mrpPath);`

- [ ] **Step 1: Write failing unit tests in `tests/test_resource_pack.cpp`**

Cover:
1. `RoundTripSingleShard`: write 3 `Texture2D` entries (`DXT1`, `DXT5`, `A8R8G8B8`), `Finish()`, `PackReader::Open`, verify sorted lookup, metadata, `firstInlineMip`, and exact byte equality of every `ReadMip()`.
2. `ShardRolloverKeepsTextureAtomic` *(Review Focus #1)*: construct `PackWriter` with `maxShardBytes = 4096`, add three 256×256 textures; assert `shards.size() >= 2`, every mip of each texture shares the exact same `shardIndex`, and all offsets `< 4096`.
3. `VerifyRejectsMissingOrTruncatedShard` *(Review Focus #3)*: delete or truncate shard 0 and assert `VerifyPack` returns `ok == false` with a clear error message, and `PackReader::Open` throws `std::runtime_error`.
4. `ReaderSkipsUnknownResourceKind` *(Review Focus #5)*: append a synthetic entry with `kind = 99` and `payload_meta_size = 16` into a `.mrp` buffer and assert `PackReader::Open` succeeds and still reads all `Texture2D` entries cleanly.

- [ ] **Step 2: Register in `tests/CMakeLists.txt` and verify build fails**

Add `test_resource_pack.cpp` and `${CMAKE_SOURCE_DIR}/loader/src/runtime/content/resource_pack.cpp` to `unreallib_tests` in `tests/CMakeLists.txt`. Run `uv run mirage test` to confirm compilation fails because `resource_pack.h/.cpp` don't exist yet.

- [ ] **Step 3: Implement `loader/src/runtime/content/resource_pack.h` and `.cpp`**

Implement the versioned `"MRPK"` v1 binary format, atomic single-texture shard rollover (`if (currentShardBytes > 0 && currentShardBytes + totalTexBytes > maxShardBytes) RollShard()`), FNV-1a 64-bit shard + pack hashing, deterministic `VirtualTfcName(shardIndex)` (`MirageRP_<packHash8hex>_<shard3dec>`), `PackReader::Open`/`FindTexture`/`ReadMip`, and `VerifyPack`.

- [ ] **Step 4: Run tests to verify all pass**

Run: `uv run mirage test`
Expected: `unreallib_tests` builds and all `ResourcePack.*` tests PASS.

- [ ] **Step 5: Commit**

```bash
git add loader/src/runtime/content/resource_pack.h loader/src/runtime/content/resource_pack.cpp tests/test_resource_pack.cpp tests/CMakeLists.txt
git commit -m "feat(content): add sharded .mrp/.mrpd resource pack format and reader/writer"
```

---

### Task 4: Offline Pack Builder Tool (`mirage_pack` + `uv run mirage pack`)

**Files:**
- Create: `tools/sdkgen/pack.cpp`
- Modify: `tools/sdkgen/CMakeLists.txt` (add `mirage_pack` executable compiling `pack.cpp`, `loader/src/runtime/content/resource_pack.cpp`, `loader/src/runtime/content/texture_files.cpp`, `loader/src/runtime/content/model_files.cpp`, `loader/src/runtime/content/stb_impl.cpp`)
- Modify: `tools/mirage_tools/cli.py` (add `@cli.group("pack")` with `build`, `inspect`, `verify` subcommands)
- Test: `tests/test_resource_pack.cpp` (add folder-scanning & `--auto-alpha` / `--max-size` / duplicate-path tests via helper or invoking `mirage_pack`)

**Interfaces:**
- Consumes: `mirage::packs::PackWriter`, `PackReader`, `VerifyPack`; `mirage::textures::EncodeImage`, `EncodeChain`, `ParseDds`, `NormalizePath`.
- Produces:
  - `mirage_pack build <input_dir> <output.mrp> [--name ...] [--author ...] [--pack-version ...] [--description ...] [--manifest <json>] [--cooked <CookedPC>] [--only-modified] [--max-size <N>] [--threads <N>] [--format-override <fmt>] [--no-auto-alpha]`
  - `mirage_pack inspect <pack.mrp>`
  - `mirage_pack verify <pack.mrp>`
  - `uv run mirage pack build|inspect|verify ...`

- [ ] **Step 1: Add unit tests for input scanning, duplicate detection, `--max-size`, and `--auto-alpha`**

Add tests (in `tests/test_resource_pack.cpp` or a pure helper header `tools/sdkgen/pack_scan.h` tested by `unreallib_tests`):
1. Nested (`Pkg/Grp/Tex.png`) and flat (`Pkg.Grp.Tex.png`) resolve to identical lowercase `pkg.grp.tex`.
2. Duplicate paths (`Pkg/Grp/Tex.png` + `Pkg.Grp.Tex.dds`) return an error naming both files *(Review Focus #4)*.
3. Non-PoT PNG (e.g. `300x150`) resamples to PoT, `--max-size 128` clamps a `512x512` PNG to `128x128`, and `--auto-alpha` upgrades `PF_DXT1` → `PF_DXT5` when any pixel has `alpha < 255` *(Review Focus #2)*.

- [ ] **Step 2: Implement `tools/sdkgen/pack.cpp` and wire `mirage_pack` in `tools/sdkgen/CMakeLists.txt`**

Implement:
- Folder scanner supporting both nested dump trees and flat dot-separated files, rejecting duplicates and non-image files cleanly.
- Optional manifest loader (`mirage-textures.json` via `glaze`) to resolve original `PixelFormat`, `sRGB`, `never_stream`, and `source_hash` (for `--only-modified`).
- Optional `--cooked` fallback to look up original formats from `CookedPC` if no manifest is provided.
- Bounded worker-thread batch encoder (`--threads`, default `std::thread::hardware_concurrency()`) encoding textures in parallel and streaming results in deterministic sorted order into `PackWriter` (keeping peak memory low even for 12,962 textures).
- `inspect` and `verify` subcommands printing human-readable summaries and exit code 0/1.

- [ ] **Step 3: Wire `uv run mirage pack` group in `tools/mirage_tools/cli.py`**

Add `@cli.group("pack")` with `build`, `inspect`, and `verify` commands that auto-build `mirage_pack` (under `--with sdkgen`, matching `mirage assets`) and forward arguments cleanly.

- [ ] **Step 4: Build and verify end-to-end `dump -> pack build -> pack inspect -> pack verify`**

Run:
```bash
uv run mirage build --with sdkgen -t mirage_pack
uv run mirage test
```
And run an end-to-end smoke check on a small filtered dump (`--filter T_Bag_D`) → `uv run mirage pack build` → `uv run mirage pack inspect` → `uv run mirage pack verify`, cleaning up temporary output afterward.

- [ ] **Step 5: Commit**

```bash
git add tools/sdkgen/pack.cpp tools/sdkgen/CMakeLists.txt tools/mirage_tools/cli.py tests/test_resource_pack.cpp
git commit -m "feat(pack): add mirage_pack tool and mirage pack CLI"
```

---

### Task 5: Streaming-Aware `BuildOverlay` for Resource Pack Textures

**Files:**
- Modify: `loader/src/runtime/content/texture_files.h` (extend `Replacement` with optional `PackTextureSource` pointing to a `packs::PackReader` + `packs::TextureEntry` + `virtualTfcName`)
- Modify: `loader/src/runtime/content/texture_files.cpp` (add `NativeDataStreamed`, update `BuildOverlay` to handle pack-backed textures with external `StoreInSeparateFile` mips + inline tail mips + `TextureFileCacheName` + `LODBias = 0`)
- Test: `tests/test_textures.cpp`

**Interfaces:**
- Consumes: `mirage::packs::PackReader`, `mirage::packs::TextureEntry`, `mirage::packs::MipRecord`.
- Produces:
  - Extended `mirage::textures::Replacement`:
    ```cpp
    struct PackTextureRef {
        std::shared_ptr<const packs::PackReader> reader;
        const packs::TextureEntry* entry = nullptr;
    };
    struct Replacement {
        std::string path;
        std::filesystem::path file;      // File-based replacement (existing)
        PackTextureRef pack;             // Pack-based replacement (when reader != nullptr)
    };
    ```
  - `BuildOverlay` writes streamable pack textures with `NeverStream = false`, `LODBias = 0`, `TextureFileCacheName = reader->VirtualTfcName(shardIndex)`, external `BulkDataFlag::StoreInSeparateFile` mips (`0 .. firstInlineMip - 1`) with `offset_in_file = mip.offset`, and inline tail mips (`firstInlineMip .. mipCount - 1`). Non-streamable textures (original `NeverStream`, lightmaps, cubemap faces, or `kForceNeverStream`) write all mips inline with `NeverStream = true`.

- [ ] **Step 1: Write failing unit tests in `tests/test_textures.cpp`**

Add tests:
1. `BuildOverlayStreamedPackTexture`: create a `.mrp` pack containing a 256×256 `DXT1` texture for a real `CookedPC` package texture, run `BuildOverlay(pkgPath, {packReplacement})`, read the resulting package back with `UnrealLib::Assets::read_texture2d`, and assert:
   - `tex.size_x == 256`, `tex.size_y == 256`, `tex.format == PixelFormat::DXT1`
   - `NeverStream == false`, `LODBias == 0`, `TextureFileCacheName == reader->VirtualTfcName(0)`
   - Mips larger than 64×64 have `BulkDataFlag::StoreInSeparateFile` set and `offset_in_file == entry.mips[i].offset`
   - Tail mips (≤ 64×64) are inline and match the exact mip bytes from the pack.
2. `BuildOverlayNonStreamablePackTexture`: verify a texture with `NeverStream = true` (or `kForceNeverStream`) writes all mips inline with `NeverStream = true`.

- [ ] **Step 2: Run tests to verify failure**

Run: `uv run mirage test`
Expected: FAIL (compile error — `PackTextureRef` not yet defined).

- [ ] **Step 3: Implement streaming pack support in `texture_files.h` and `texture_files.cpp`**

Add `SetName(props, model, "TextureFileCacheName", tfcName)` helper, `NativeDataStreamed(...)` writing `BulkDataFlag::StoreInSeparateFile` for mips `< firstInlineMip` and inline bytes for mips `>= firstInlineMip`, and update `BuildOverlay` to branch cleanly on `it->second->pack.reader != nullptr` without touching existing file-based `LoadReplacement` behavior.

- [ ] **Step 4: Run tests to verify all pass**

Run: `uv run mirage test`
Expected: PASS (`test_textures` + `test_resource_pack`).

- [ ] **Step 5: Commit**

```bash
git add loader/src/runtime/content/texture_files.h loader/src/runtime/content/texture_files.cpp tests/test_textures.cpp
git commit -m "feat(content): support streaming external mips from resource packs in BuildOverlay"
```

---

### Task 6: Loader Resource Pack Manager, `file_redirect` Virtual `.tfc`, and Fixed-Tier Layering

**Files:**
- Create: `loader/src/runtime/content/resource_packs.h`
- Create: `loader/src/runtime/content/resource_packs.cpp`
- Modify: `loader/src/runtime/content/file_redirect.h` & `file_redirect.cpp` (add virtual `.tfc` shard redirect registration — plus `FindFirstFileW`/`FindNextFileW` if Gate #1 showed `GPackageFileCache` needs it)
- Modify: `loader/src/runtime/content/texture_overlays.h` & `texture_overlays.cpp` (accept pack replacements, hash `packHash` + `objectPath` in `OverlayPath`, enforce fixed-tier layering: standalone packs → mod `.mrp` packs → mod `content/textures/`)
- Modify: `loader/src/runtime/content/content.cpp` (discover `content/resource-packs/*.mrp` in mods and activate/deactivate with mod lifecycle)
- Modify: `CMakeLists.txt` (add `resource_pack.cpp` and `resource_packs.cpp` to `Mirage`)
- Modify: `loader/src/dllmain.cpp` (or mod startup/shutdown entry point: call `resource_packs::Init()` at startup and `resource_packs::Shutdown()` before `textures::Shutdown()`)

**Interfaces:**
- Consumes: `mirage::packs::PackReader`, `mirage::textures::Activate`/`Deactivate`, `mirage::files`.
- Produces (namespace `mirage::resource_packs`):
  - `struct PackStatus { std::string id, name, author, version, description; std::filesystem::path path; bool enabled = false; bool isModPack = false; std::string modId; std::size_t textureCount = 0; std::uint64_t totalBytes = 0; bool hasOversizedTextures = false; std::string error; };`
  - `void Init();` / `void Shutdown();` / `void Refresh();`
  - `std::vector<PackStatus> List();` (thread-safe snapshot for UI)
  - `void SetEnabled(const std::string& id, bool enabled);`
  - `void MovePriority(const std::string& id, int delta);` (`-1` up, `+1` down)
  - `void RegisterModPacks(const std::string& modId, const std::vector<std::filesystem::path>& mrpFiles);`
  - `void UnregisterModPacks(const std::string& modId);`
  - Persists standalone pack enabled state and priority order in `<mirage_dir>/resource-packs.json` (via `glaze`).

- [ ] **Step 1: Extend `file_redirect` for virtual `.tfc` shard redirection**

Add `files::SetVirtualFiles(const std::map<std::filesystem::path, std::filesystem::path>& virtualFiles)` (or keep alongside `copies` so virtual `.tfc` paths under `CookedPC\MirageRP_*.tfc` redirect cleanly to their `.mrpd` shards and don't interfere with package `onDemand` plans; include `FindFirstFileW` support if Gate #1 required it).

- [ ] **Step 2: Update `texture_overlays` for pack-backed replacements and fixed-tier ordering**

- Update `OverlayPath` so pack-backed `Replacement` entries hash `pack.reader->Index().meta.packHash` + `r.path` instead of `fs::file_size(r.file)`.
- Support tiering (`enum class Tier { StandalonePack = 0, ModPack = 1, ModFile = 2 }`) in `Activate(owner, replacements, tier)` so standalone packs always apply first, mod `.mrp` packs second, and mod `content/textures/` files last (highest priority), regardless of activation order.

- [ ] **Step 3: Implement `resource_packs.h/.cpp` and wire into `content.cpp` + loader lifecycle**

- Scan `<mirage_dir>/resource-packs/*.mrp` and `<mirage_dir>/resource-packs/*/*.mrp`.
- Load/save `<mirage_dir>/resource-packs.json` (enabled flags + ordered IDs).
- Open active packs with `PackReader::Open`, register all active shard `.tfc` redirects via `files::SetVirtualFiles`, and submit replacements via `textures::Activate` in priority order.
- In `content.cpp`, scan `folder / "resource-packs"` for `*.mrp` files and register/unregister them via `resource_packs::RegisterModPacks` / `UnregisterModPacks`.

- [ ] **Step 4: Build `Mirage.dll` and run unit tests**

Run:
```bash
uv run mirage build
uv run mirage test
```
Expected: Clean build with zero warnings in our code; all unit tests pass.

- [ ] **Step 5: Commit**

```bash
git add loader/src/runtime/content/resource_packs.h loader/src/runtime/content/resource_packs.cpp loader/src/runtime/content/file_redirect.h loader/src/runtime/content/file_redirect.cpp loader/src/runtime/content/texture_overlays.h loader/src/runtime/content/texture_overlays.cpp loader/src/runtime/content/content.cpp loader/src/dllmain.cpp CMakeLists.txt
git commit -m "feat(loader): add resource pack manager, virtual TFC redirects, and fixed-tier layering"
```

---

### Task 7: In-Game Resource Packs UI Module

**Files:**
- Create: `loader/src/features/misc/resource_packs_ui.cpp`
- Modify: `cmake/Features.cmake:177` (register `mirage_feature(resource_packs misc GAME STAGE 9 FILES features/misc/resource_packs_ui.cpp)`)

**Interfaces:**
- Consumes: `mirage::resource_packs::List`, `SetEnabled`, `MovePriority`, `Refresh`; `mirage::textures::GetStatus`; `mirage::files::Held`.
- Produces: **Resource Packs** window under the `Misc` category (render thread only, matching `Mod Manager`'s layout and `theme::Begin()`/`theme::End()` style).

- [ ] **Step 1: Implement `loader/src/features/misc/resource_packs_ui.cpp`**

Render:
- Header bar: `Refresh` button, `Open Folder` button (`ShellExecuteW` on `<mirage_dir>/resource-packs/`), and status line showing active pack count, replaced textures, and a note when `files::Held() > 0` ("Reload map or restart game for changes to apply to already-opened packages").
- Standalone packs list (ordered by priority): enable checkbox, Up/Down priority buttons, name, author/version, texture count, total size (MB/GB), error highlight if invalid, and an info note if `hasOversizedTextures` (`> 2048px`: remind that `TdEngine.ini` `MaxLODSize` may clamp streamed mips).
- Read-only **Mod Resource Packs** section listing active `.mrp` packs loaded via mods (`modId`, name, texture count, size).

- [ ] **Step 2: Register feature in `cmake/Features.cmake` and build**

Run:
```bash
uv run mirage build
```
Expected: Clean build.

- [ ] **Step 3: Commit**

```bash
git add loader/src/features/misc/resource_packs_ui.cpp cmake/Features.cmake
git commit -m "feat(ui): add Resource Packs manager panel"
```

---

### Task 8: In-Game Self-Test & Project Memory Updates

**Files:**
- Modify: `loader/src/features/misc/selftest.cpp` (add a self-test step that builds/loads a small test `.mrp` resource pack, verifies virtual `.tfc` redirection and streamed mip loading, and cleans up)
- Modify: `.memory/assets.md` (document `mirage assets --dump-textures`, `mirage pack`, and `.mrp`/`.mrpd` resource packs)
- Modify: `.memory/tooling.md` (add `mirage pack` row)

- [ ] **Step 1: Add Resource Pack self-test step in `loader/src/features/misc/selftest.cpp`**

Add a self-test step that verifies a test `.mrp` pack activates, registers its virtual `.tfc` shard redirect, rewrites a target package overlay with external streamed mips, and unloads cleanly without mutating the user's `resource-packs.json`.

- [ ] **Step 2: Update `.memory/assets.md` and `.memory/tooling.md`**

Document the new dump mode, `.mrp`/`.mrpd` format, `mirage pack` CLI, and loader Resource Packs pipeline concisely.

- [ ] **Step 3: Build & run unit tests (and ask permission before `mirage game-test`)**

Run:
```bash
uv run mirage build
uv run mirage test
```
Expected: All unit tests pass. Announce and ask the user before running `uv run mirage game-test` to verify the in-game self-test.

- [ ] **Step 4: Commit**

```bash
git add loader/src/features/misc/selftest.cpp .memory/assets.md .memory/tooling.md
git commit -m "test(content): add resource pack self-test and update docs"
```
