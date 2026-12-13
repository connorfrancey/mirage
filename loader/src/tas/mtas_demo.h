#pragma once
// Unified TAS demo container supporting MTAS binary demos (.demo v1 and v2) and Mirage JSON replays (.json).
// Pure C++ with no UE3/Windows dependencies so it builds in both Mirage.dll and offline unit tests.

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace tas
{
    constexpr float kMtasFixedHz = 62.0f;
    constexpr float kMtasFrameDt = 1.0f / kMtasFixedHz;

    enum class DemoFormat : std::uint8_t
    {
        Unknown = 0,
        MtasV1 = 1,
        MtasV2 = 2,
        Json = 3,
    };

    struct DemoEvent
    {
        std::string key;   // Engine FName ("W", "SpaceBar", "MouseX", "MouseY", ...)
        int vk = 0;        // Win32 virtual-key code when known (for GetKeyState parity); 0 for axes/unknown
        bool axis = false;
        int event = 0;     // Keys: EInputEvent (0 pressed, 1 released, 2 repeat, 3 double click)
        float value = 0.f; // Keys: amount depressed (1.f). Axis: delta/change
        float value2 = 0.f; // Axis: delta time (signed in mtas: >0 MouseX, <0 MouseY)
        bool gamepad = false;
    };

    struct DemoFrame
    {
        float dt = kMtasFrameDt;
        std::uint32_t firstEvent = 0;
        std::uint32_t eventCount = 0;
    };

    struct Demo
    {
        DemoFormat format = DemoFormat::Unknown;
        std::string command;          // Console level-load command ("start cranes_p?LoadCheckpoint=...")
        float fixedHz = kMtasFixedHz; // Nominal fixed frame rate (62 for mtas, 60 default for JSON)
        std::uint32_t seed = 0x4D455250;
        bool mtasFixedRand = false;   // True for mtas demos (mtas hooks rand() to return 16383)
        bool hasStartPosition = false;
        float startPos[5]{};          // mtas v2: x, y, z, pitchDeg, yawDeg

        std::vector<DemoFrame> frames;
        std::vector<DemoEvent> events;

        void Clear();
        double Duration() const;
        std::size_t FrameCount() const { return frames.size(); }

        // Auto-detects format by extension and header magic (.demo -> mtas v1/v2, .json -> Mirage JSON).
        bool Load(const std::filesystem::path &path, std::string *error = nullptr);
        bool LoadMtas(const std::filesystem::path &path, std::string *error = nullptr);
        bool LoadMtasBytes(const std::uint8_t *data, std::size_t size, std::string *error = nullptr);
        bool SaveMtas(const std::filesystem::path &path, std::string *error = nullptr) const;
        bool LoadJson(const std::filesystem::path &path, std::string *error = nullptr);
        bool ExportJson(const std::filesystem::path &path, std::string *error = nullptr) const;
    };

    // Maps a Win32 virtual-key code (0..255) to the UE3 key name mtas uses ("" if unmapped).
    const char *MtasKeyName(int vk);
    // Reverse lookup of MtasKeyName (case-insensitive); returns 0 if unknown.
    int MtasKeyCode(const std::string &name);
    const char *DemoFormatName(DemoFormat format);
} // namespace tas
