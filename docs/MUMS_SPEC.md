# Mirage Unified Mod Specification v1.0

MUMS (Mirage Unified Mod Specification) is the wire format for `.miragemod` packages. It wraps the inner MPAF payload with a 64-byte envelope header, LZ4 compression, and an optional 32-byte integrity footer.

## Binary Layout

All integers are unsigned and little-endian unless noted. Sections are consecutive with no padding or alignment requirements beyond what's specified.

```
┌───────────────────────────────────────────────┐
│ 64-byte envelope header                        │
├───────────────────────────────────────────────┤
│ LZ4-compressed MPAF payload                    │
├───────────────────────────────────────────────┤
│ optional 32-byte footer (version 1.0 only)    │
└───────────────────────────────────────────────┘
```

## Header Fields

| Offset | Size | Field           | Description and v1.0 values                              |
|--------|------|-----------------|-----------------------------------------------------------|
| 0x00   | 8    | `magic`         | ASCII `"MUMS"` (hex: `4d 55 4d 53`)                       |
| 0x08   | 2    | `majorVersion`  | Major version number: 1                                   |
| 0x0a   | 2    | `minorVersion`  | Minor version number: 0                                   |
| 0x0c   | 2    | `compression`   | Compression method: 1 = LZ4, 2 = uncompressed (for future) |
| 0x0e   | 2    | `headerSize`    | Reserved for envelope header; always 0 in v1.0            |
| 0x10   | 4    | `flags`         | Unknown flags: 0                                          |
| 0x14   | 4    | `reserved1`     | Reserved padding: 0                                       |
| 0x18   | 4    | `compressedSize`| Size of LZ4-compressed payload in bytes                   |
| 0x1c   | 4    | `uncompressedSize`| Uncompressed MPAF payload size (validates decompression)      |
| 0x20   | 4    | `reserved2`     | Reserved: 0                                                |
| 0x24   | 4    | `footerSize`    | Footer size in bytes: 32 or 0 if absent                   |

**Total header size: 64 bytes (0x40)**

## Footer Fields

The footer is optional but recommended for production packages. It provides integrity verification of the decompressed payload before MPAF validation.

| Offset (relative to footer start) | Size | Field           | Description                                              |
|-----------------------------------|------|-----------------|-----------------------------------------------------------|
| 0x00                              | 4    | `magic`         | ASCII `"MUMS"` (hex: `4d 55 4d 35`)                       |
| 0x04                              | 2    | `reserved`      | Reserved: 0                                                |
| 0x06                              | 2    | `checksumType`  | Checksum algorithm: 1 = CRC-32/ISO-HDLC                   |
| 0x08                              | 4    | `crc32`         | CRC-32 over the decompressed MPAF payload                 |
| 0x0c                              | 8    | `reserved3`     | Reserved padding: 0                                       |

**Total footer size: 32 bytes (0x20)**

## Wire Format Rules

1. **Header validation**: A MUMS reader must verify the magic bytes, version, and header length before accepting a payload.
2. **Compression check**: The `compression` field determines how to read the inner content. Currently only LZ4 (value 1) is supported.
3. **Footer presence**: If `footerSize` is non-zero, the reader must skip exactly that many bytes at EOF unless explicitly reading MPAF without decompression.
4. **Size validation**: The `compressedSize` field must match the actual compressed content. The `uncompressedSize` must match the resulting MPAF after decompression.
5. **Footer validation** (if present): After decompression, verify the CRC-32 matches and skip the footer before extracting MPAF bytes.

## Manifest Convention

MPAF reserves `"manifest.yaml"` as its internal manifest entry path. However, `--format miragemod` packages accept `"mod.toml"` at the root of the mod folder. The MUMS wrapper preserves whatever the inner MPAF uses - both paths are valid but only one should exist per package.

The current authoring tooling writes to `"mod.toml"` and wraps that in the MUMS envelope. The MPAF spec allows either `"manifest.yaml"` or `"mod.toml"`.

## Golden Vector: Empty Package

An empty MUMS v1 package (header only, no footer) with minimal 6-byte MPAF manifest payload (magic + header + empty entry table + empty string table):

```text
0000  4d 55 4d 53 01 00 00 00 00 00 00 00 01 00 00
0010  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
0020  00 00 00 00 00 00 00 00 4c 75 4b 03 00 00 00
```

This represents:
- Magic: `MUMS` (4 bytes)
- Version: `1.0.0` (2 + 2 = 4 bytes)  
- Compression: LZ4 (2 bytes)
- Header/reserved fields (remaining header bytes)

## Golden Vector: Checksum Test

The checksum vector contains the MPAF golden test (`check.txt` = `"123456789"`) wrapped in MUMS with an optional footer.

To create a conformance test, encode:
1. Inner MPAF using `archive::mpaf::ArchiveWriter::FromDirectory()` with a folder containing only `check.txt` and a minimal manifest
2. LZ4-compress the resulting MPAF bytes  
3. Write the 64-byte MUMS header with `compression=1`, `compressedSize=<LZ4 size>`, `uncompressedSize=<MPAF size>`
4. Append footer (optional, for verification)

## C++ Implementation Notes

Link `mirage::mums` and include `<mirage/mums.h>`. The API provides:

```cpp
#include <mirage/mums.h>

using namespace mirage::mums;

// Decompressed MPAF payload goes into this span
auto compressor = Compressor::New();
std::vector<std::byte> compressedBytes;
compressor->Compress(mupafPayload, compressedBytes);

auto encoder = Encoder::New();
std::vector<std::byte> mumsPackage = encoder->Encode(compressedBytes);

// Decode and verify
Decoder decoder = Decoder::Open(mumsPackage);
auto payloadSpan = decoder.GetPayload();  // Raw MPAF bytes
decoder.Verify();                        // Validates header, CRC-32 footer if present
```
