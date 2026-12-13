#pragma once
// Reversible undo/redo history for Replay edits (pure C++, no Windows/UE3 dependencies).

#include "tas/replay.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>

namespace tas
{
    class History
    {
    public:
        explicit History(std::size_t maxEntries = 128);

        void Clear();
        void SetMaxEntries(std::size_t maxEntries);

        // Call immediately before mutating `replay`. Clears any redo stack.
        // Inside a BeginGroup/EndGroup block, only the first Push captures a snapshot.
        void Push(const Replay &before, std::string label);

        // Coalesces multiple mutations into a single undoable step.
        void BeginGroup(const Replay &before, std::string label);
        void EndGroup();
        bool InGroup() const { return groupDepth_ > 0; }

        bool CanUndo() const { return !undo_.empty(); }
        bool CanRedo() const { return !redo_.empty(); }
        std::size_t UndoCount() const { return undo_.size(); }
        std::size_t RedoCount() const { return redo_.size(); }

        const std::string &NextUndoLabel() const;
        const std::string &NextRedoLabel() const;

        bool Undo(Replay &replay);
        bool Redo(Replay &replay);

        std::uint64_t Revision() const { return revision_; }

    private:
        struct Entry
        {
            std::string label;
            Replay snapshot;
        };

        std::size_t maxEntries_ = 128;
        std::deque<Entry> undo_;
        std::deque<Entry> redo_;
        int groupDepth_ = 0;
        std::uint64_t revision_ = 0;
    };
} // namespace tas
