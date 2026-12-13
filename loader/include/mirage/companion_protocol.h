#pragma once

// Wire and shared-memory layout between the 32-bit loader DLL and the 64-bit companion process (companion/).
// Both sides compile this header, so every type is fixed-width with no pointers and no size_t: the 32-bit and 64-bit
// builds see identical bytes. The static_asserts below keep it that way. Append-only once shipped: bump kVersion for
// any layout change.

#include <cstddef>
#include <cstdint>

namespace mirage::companion {

inline constexpr char kPipeName[] = R"(\\.\pipe\MirrorsEdgeModIPC)";
inline constexpr char kTelemetryName[] = R"(Local\MirrorsEdgeModTelemetry)";
inline constexpr char kCompanionExe[] = "MirageCompanion.exe"; // Looked for next to Mirage.dll (the game's mirage folder)

inline constexpr std::uint32_t kMagic = 0x4D495049; // "MIPI"
inline constexpr std::uint32_t kVersion = 1;
inline constexpr std::uint32_t kMaxPayload = 64 * 1024; // Bytes after the header, per message
inline constexpr std::uint32_t kKeyChars = 64;          // Fixed key buffer, NUL-terminated
inline constexpr std::uint32_t kRingCapacity = 1024;    // Telemetry samples in the shared block

// Status codes in a response. 0 is success.
inline constexpr std::uint32_t kStatusOk = 0;
inline constexpr std::uint32_t kStatusBadRequest = 1; // Unknown op, bad size or bad key
inline constexpr std::uint32_t kStatusNotFound = 2;   // LoadData: no such key
inline constexpr std::uint32_t kStatusIoError = 3;    // The companion could not read or write its store
inline constexpr std::uint32_t kStatusUnreachable = 0xFFFFFFFFu; // Client side: the companion did not answer

enum class Op : std::uint32_t {
    Ping = 1,     // Payload: none. Response: payload = the companion's version (uint32)
    Echo = 2,     // Payload: any bytes. Response: the same bytes
    SaveData = 3, // Payload: key[kKeyChars] then the blob. Stored in the companion's folder, one file per key
    LoadData = 4, // Payload: key[kKeyChars]. Response: the stored blob
    Shutdown = 5,        // Payload: none. The companion exits after answering
    LatestTelemetry = 6, // Payload: none. Response: the newest TelemetrySample from the shared block (64 bytes)
};

// Header of every request and response. Followed by payloadSize bytes.
struct MessageHeader {
    std::uint32_t magic;
    std::uint32_t version;
    std::uint32_t op;          // Op in a request, the same op back in its response
    std::uint32_t requestId;   // Echoed back so a caller can match a response to its request
    std::uint32_t status;      // kStatus* in a response, 0 in a request
    std::uint32_t payloadSize; // <= kMaxPayload
    std::uint32_t reserved[2];
};
static_assert(sizeof(MessageHeader) == 32);

// One state sample published by the game side at a high rate. Fixed size: the companion reads it in place.
struct TelemetrySample {
    std::uint32_t frame;
    std::uint32_t flags;
    float position[3];
    float velocity[3];
    float timers[4]; // Seconds
    std::uint32_t reserved[4];
};
static_assert(sizeof(TelemetrySample) == 64);

// The shared mapping: a header and a ring of samples. One writer (the loader), any number of readers. A reader copies
// a sample, then checks writeIndex: a slot the writer has come back around to may be torn, and the sample's frame
// number tells the reader which one it got.
struct TelemetryBlock {
    std::uint32_t magic;
    std::uint32_t version;
    std::uint32_t capacity;   // kRingCapacity
    std::uint32_t writeIndex; // Count of samples ever published; the next slot is writeIndex % capacity
    std::uint32_t reserved[4];
    TelemetrySample samples[kRingCapacity];
};
static_assert(sizeof(TelemetryBlock) == 32 + 64 * kRingCapacity);
static_assert(sizeof(TelemetryBlock) <= 4u * 1024u * 1024u, "The shared block stays small: heavy data goes over the pipe");

// Keys name files in the companion's store: [A-Za-z0-9_-], 1 to kKeyChars - 1 characters. Both sides check it: the
// pipe is a trust boundary, and a key must never reach a path separator.
inline bool IsValidKey(const char* key) noexcept
{
    std::size_t length = 0;
    for (; length < kKeyChars && key[length] != '\0'; ++length) {
        const char c = key[length];
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return false;
    }
    return length > 0 && length < kKeyChars; // Unterminated within kKeyChars fails too
}

} // namespace mirage::companion
