#pragma once
// Mirror's Edge Replay (.merp v2): deterministic, chunked, forward-compatible replay container.
// Pure C++ with no Windows/UE3 dependencies so it builds in both Mirage.dll and offline unit tests.
//
// Binary layout ("MERP" magic, little-endian x86):
//   [4]  "MERP"
//   [2]  version (1 or 2)
//   [2]  flags (0)
//   chunks: u32 tag, u32 size, `size` bytes (unknown tags skipped for forward compatibility)
//   "END " chunk: u64 FNV-1a checksum of every byte before its tag
//
// Chunks:
//   HEAD  run settings, counts, seed, gameStamp, rerecords, created, syncValidUntil
//   META  start command/map/checkpoint, author, description, botName, botVersion
//   NAME  key/axis name table
//   TIME  per-frame float dt (only written when frames don't all share 1/fixedHz)
//   EVNT  sparse inputs: u32 frame + Event (12 bytes), in deterministic frame order
//   CTRL  optional v2 per-event controllerId (only written when any event has controllerId != 0)
//   SYNC  compact per-frame player state (28 bytes/frame, v1 compatible)
//   SYNX  optional v2 extended deterministic sync fingerprints (56 bytes/entry, sparse or dense)
//   CAMK  camera keyframes sorted by frame
//   MARK  named bookmarks sorted by frame
//   NOTE  optional v2 frame/range notes
//   SPLT  optional v2 speedrun splits
//   MODS  optional v2 mod fingerprints active during recording
//   BRCH  optional v2 branch lineage metadata
//   EXTN  free key/value extension strings

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace tas
{
    struct Demo;

    constexpr const char *kFileExtension = ".merp";
    constexpr std::uint16_t kMerpVersionV1 = 1;
    constexpr std::uint16_t kMerpVersionCurrent = 2;

    // Validation / DoS bounds for untrusted replay files (32-bit process safety).
    constexpr std::uint32_t kMaxReplayFrames = 10'000'000u;
    constexpr std::uint32_t kMaxReplayEvents = 50'000'000u;
    constexpr std::uint32_t kMaxReplayNames = 65'535u;
    constexpr std::uint32_t kMaxReplayStringBytes = 1u << 20; // 1 MiB

    enum class StartKind : std::uint8_t
    {
        Now = 0,        // From current state (macro; not level-start verifiable)
        Command = 1,    // Console command that loads a level ("open edge_p")
        Checkpoint = 2, // Level select map + checkpoint
        Condition = 3,  // Armed until a gameplay condition triggers (v2)
    };

    enum class EventKind : std::uint8_t
    {
        Pressed = 0,
        Released = 1,
        Repeat = 2,
        DoubleClick = 3, // EInputEvent (InputKey)
        Axis = 255,      // InputAxis
    };

    struct Event
    {
        std::uint16_t name = 0; // Index into Replay::names
        EventKind kind = EventKind::Pressed;
        std::uint8_t gamepad = 0;
        float value = 0.f;  // Keys: amount depressed. Axis: delta
        float value2 = 0.f; // Axis: delta time passed to the engine
    };
    static_assert(sizeof(Event) == 12);

    struct Frame
    {
        float dt = 0.f;          // Seconds this frame advanced the simulation
        std::uint32_t first = 0; // First event index in Replay::events
        std::uint32_t count = 0; // Number of events on this frame
    };
    static_assert(sizeof(Frame) == 12);

    // Compact player state at the start of a frame (v1 compatible).
    struct Sync
    {
        float x = 0.f, y = 0.f, z = 0.f;
        float vx = 0.f, vy = 0.f, vz = 0.f;
        std::uint8_t state = 0;   // EMovement
        std::uint8_t present = 0; // 0: no player pawn on this frame
        std::uint16_t reserved = 0;

        bool operator==(const Sync &o) const;
        bool operator!=(const Sync &o) const { return !(*this == o); }
    };
    static_assert(sizeof(Sync) == 28);

    // Extended deterministic sync fingerprint (v2): excludes transient pointers/addresses.
    struct SyncFingerprint
    {
        std::uint32_t frame = 0;
        float x = 0.f, y = 0.f, z = 0.f;
        float vx = 0.f, vy = 0.f, vz = 0.f;
        std::int32_t yaw = 0, pitch = 0, roll = 0; // FRotator (UE3 unreal rotation units)
        float moveTimer = 0.f;
        std::uint32_t rngState = 0;
        std::uint8_t movementState = 0; // EMovement
        std::uint8_t physicsMode = 0;   // EPhysics
        std::uint8_t present = 0;
        std::uint8_t flags = 0; // bit0: grounded/base, bit1: crouching, bit2: walking
        std::uint32_t stateHash = 0;

        bool operator==(const SyncFingerprint &o) const;
        bool operator!=(const SyncFingerprint &o) const { return !(*this == o); }
    };
    static_assert(sizeof(SyncFingerprint) == 56);

    enum class Ease : std::uint8_t
    {
        Linear = 0,
        Smooth = 1,
        Hold = 2,
    };

    struct CameraKey
    {
        std::uint32_t frame = 0;
        float yaw = 0.f;   // Degrees, unwrapped
        float pitch = 0.f; // Degrees, up is positive
        Ease ease = Ease::Smooth;
        std::uint8_t reserved[3]{};
    };
    static_assert(sizeof(CameraKey) == 16);

    struct Marker
    {
        std::uint32_t frame = 0;
        std::string name;
    };

    struct Note
    {
        std::uint32_t startFrame = 0;
        std::uint32_t endFrame = 0; // Inclusive; == startFrame for single-frame note
        std::string text;
    };

    struct Split
    {
        std::uint32_t frame = 0;
        std::string name;
        std::string condition; // Optional trigger ("manual", "level_complete", "checkpoint", ...)
        double time = 0.0;     // Cumulative simulation time at split frame
    };

    struct ModFingerprint
    {
        std::string id;
        std::string version;
        std::string hash;
    };

    struct BranchInfo
    {
        std::uint32_t branchId = 0;
        std::uint32_t parentBranchId = 0;
        std::uint32_t branchFrame = 0;
        std::uint64_t revision = 0;
        std::string name;
    };

    struct FrameSlice
    {
        std::vector<std::string> names;
        std::vector<Frame> frames;
        std::vector<Event> events;
        std::vector<std::uint8_t> controllers; // Parallel to events (empty => all 0)
    };

    struct Replay
    {
        // ---- Run configuration ----
        StartKind start = StartKind::Now;
        std::string command;         // StartKind::Command
        std::string map, checkpoint; // StartKind::Checkpoint
        float fixedHz = 60.f;        // 0 = variable/real-time dt
        std::uint32_t seed = 0x4D455250;

        // ---- Metadata ----
        std::string author, description;
        std::string botName, botVersion;
        std::uint32_t gameStamp = 0;
        std::uint32_t rerecords = 0;
        std::uint64_t created = 0;
        std::map<std::string, std::string> extensions;

        // ---- Core flat timeline data ----
        std::vector<std::string> names;
        std::vector<Frame> frames;
        std::vector<Event> events;
        std::vector<std::uint8_t> eventControllers; // Empty if all events use controller 0; else size == events.size()
        std::vector<Sync> sync;                     // One per frame, or empty
        std::vector<SyncFingerprint> fingerprints;  // Sparse or dense extended fingerprints, sorted by frame
        std::vector<CameraKey> camera;              // Sorted by frame, at most one per frame
        std::vector<Marker> markers;                // Sorted by frame, at most one per frame
        std::vector<Note> notes;                    // Sorted by startFrame
        std::vector<Split> splits;                  // Sorted by frame
        std::vector<ModFingerprint> mods;           // Active gameplay mods at recording time
        BranchInfo branch;
        std::uint32_t syncValidUntil = 0;

        void Clear();
        std::size_t FrameCount() const { return frames.size(); }
        double Duration() const;
        double TimeAtFrame(std::size_t frame) const;
        std::size_t FrameAtTime(double seconds) const;

        std::uint16_t NameIndex(const std::string &name);
        const std::string &Name(std::uint16_t i) const;
        std::uint8_t ControllerOf(std::size_t eventIndex) const;

        // ---- Recording ----
        void BeginFrame(float dt);
        void AddEvent(const Event &e, std::uint8_t controllerId = 0);
        void Truncate(std::size_t frame);

        // ---- Editing (keeps frame/event indices coherent & invalidates sync after edit) ----
        void InsertFrames(std::size_t at, std::size_t count, float dt);
        void EraseFrames(std::size_t at, std::size_t count);
        void InsertEvent(std::size_t frame, std::size_t indexInFrame, const Event &e, std::uint8_t controllerId = 0);
        void EraseEvent(std::size_t frame, std::size_t indexInFrame);
        void ReplaceEvent(std::size_t frame, std::size_t indexInFrame, const Event &e, std::uint8_t controllerId = 0);
        void SetFrameDt(std::size_t frame, float dt);
        void InvalidateSyncFrom(std::size_t frame);

        FrameSlice CopyRange(std::size_t firstFrame, std::size_t count) const;
        void PasteRange(std::size_t atFrame, const FrameSlice &slice, bool replace = false);

        // ---- Bookmarks, notes, splits ----
        void SetMarker(std::uint32_t frame, std::string name);
        bool EraseMarker(std::uint32_t frame);
        const Marker *MarkerAt(std::uint32_t frame) const;

        void AddNote(std::uint32_t startFrame, std::uint32_t endFrame, std::string text);
        bool EraseNote(std::size_t index);

        void AddSplit(std::uint32_t frame, std::string name, std::string condition = "manual");
        bool EraseSplit(std::size_t index);

        std::size_t RenameKey(const std::string &from, const std::string &to);

        // ---- Validation & hashing ----
        bool Validate(std::string *error = nullptr) const;
        std::uint64_t InputHash() const;
        std::uint64_t SyncHash() const;

        // ---- Serialization (.merp v1/v2, JSON, MTAS .demo bridge) ----
        std::string Serialize() const;
        bool Deserialize(const std::string &data, std::string *error = nullptr);
        bool Save(const std::filesystem::path &path, std::string *error = nullptr) const;
        bool Load(const std::filesystem::path &path, std::string *error = nullptr);
        bool ExportJson(const std::filesystem::path &path, std::string *error = nullptr) const;
        bool ImportJson(const std::filesystem::path &path, std::string *error = nullptr);

        static Replay FromMtasDemo(const Demo &demo);
        Demo ToMtasDemo() const;
    };

    const char *KindName(EventKind kind);
    const char *StartName(StartKind kind);
    const char *EaseName(Ease ease);
    std::string Describe(const Replay &r, const Event &e);
} // namespace tas
