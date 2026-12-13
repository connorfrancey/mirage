#pragma once
// Self-contained .merp v1/v2 replay view & editor for mods/mirage-tas (no internal loader headers).

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace tas_ui
{
    struct MerpEvent
    {
        std::uint16_t name = 0;
        std::uint8_t kind = 0; // 0 Pressed, 1 Released, 2 Repeat, 3 DoubleClick, 255 Axis
        std::uint8_t gamepad = 0;
        float value = 0.f;
        float value2 = 0.f;
    };
    static_assert(sizeof(MerpEvent) == 12);

    struct MerpFrame
    {
        float dt = 1.f / 60.f;
        std::uint32_t first = 0;
        std::uint32_t count = 0;
    };

    struct MerpSync
    {
        float x = 0.f, y = 0.f, z = 0.f;
        float vx = 0.f, vy = 0.f, vz = 0.f;
        std::uint8_t state = 0;
        std::uint8_t present = 0;
        std::uint16_t reserved = 0;
    };
    static_assert(sizeof(MerpSync) == 28);

    struct MerpMarker
    {
        std::uint32_t frame = 0;
        std::string name;
    };

    struct MerpSplit
    {
        std::uint32_t frame = 0;
        double time = 0.0;
        std::string name;
        std::string condition;
    };

    struct MerpReplay
    {
        std::uint8_t start = 0;
        float fixedHz = 60.f;
        std::uint32_t seed = 0x4D455250;
        std::uint32_t gameStamp = 0;
        std::uint32_t rerecords = 0;
        std::uint64_t created = 0;
        std::uint32_t syncValidUntil = 0;
        std::string command, map, checkpoint, author, description, botName, botVersion;

        std::vector<std::string> names;
        std::vector<MerpFrame> frames;
        std::vector<MerpEvent> events;
        std::vector<MerpSync> sync;
        std::vector<MerpMarker> markers;
        std::vector<MerpSplit> splits;

        bool Parse(const std::string &bytes);
        std::string Serialize() const;

        std::uint16_t NameIndex(const std::string &name);
        const std::string &Name(std::uint16_t idx) const;
        double Duration() const;

        void InsertBlankFrames(std::size_t at, std::size_t count);
        void EraseFrames(std::size_t at, std::size_t count);
        void AddEvent(std::size_t frame, const MerpEvent &ev);
        void EraseEvent(std::size_t frame, std::size_t idxInFrame);
        void SetMarker(std::uint32_t frame, std::string name);
        void AddSplit(std::uint32_t frame, std::string name);
    };

    class UndoStack
    {
    public:
        void Clear() { undo_.clear(); redo_.clear(); }
        void Push(const MerpReplay &before);
        bool CanUndo() const { return !undo_.empty(); }
        bool CanRedo() const { return !redo_.empty(); }
        bool Undo(MerpReplay &cur);
        bool Redo(MerpReplay &cur);

    private:
        std::deque<MerpReplay> undo_;
        std::deque<MerpReplay> redo_;
    };
} // namespace tas_ui
