#include "tas/history.h"

#include <algorithm>
#include <utility>

namespace tas
{
    History::History(std::size_t maxEntries) : maxEntries_(std::max<std::size_t>(1, maxEntries)) {}

    void History::Clear()
    {
        undo_.clear();
        redo_.clear();
        groupDepth_ = 0;
    }

    void History::SetMaxEntries(std::size_t maxEntries)
    {
        maxEntries_ = std::max<std::size_t>(1, maxEntries);
        while (undo_.size() > maxEntries_) undo_.pop_front();
    }

    void History::Push(const Replay &before, std::string label)
    {
        if (groupDepth_ > 0) return;
        undo_.push_back(Entry{std::move(label), before});
        if (undo_.size() > maxEntries_) undo_.pop_front();
        redo_.clear();
        ++revision_;
    }

    void History::BeginGroup(const Replay &before, std::string label)
    {
        if (groupDepth_ == 0) Push(before, std::move(label));
        ++groupDepth_;
    }

    void History::EndGroup()
    {
        if (groupDepth_ > 0) --groupDepth_;
    }

    const std::string &History::NextUndoLabel() const
    {
        static const std::string kEmpty;
        return undo_.empty() ? kEmpty : undo_.back().label;
    }

    const std::string &History::NextRedoLabel() const
    {
        static const std::string kEmpty;
        return redo_.empty() ? kEmpty : redo_.back().label;
    }

    bool History::Undo(Replay &replay)
    {
        if (undo_.empty()) return false;
        Entry entry = std::move(undo_.back());
        undo_.pop_back();
        redo_.push_back(Entry{entry.label, std::move(replay)});
        replay = std::move(entry.snapshot);
        ++revision_;
        return true;
    }

    bool History::Redo(Replay &replay)
    {
        if (redo_.empty()) return false;
        Entry entry = std::move(redo_.back());
        redo_.pop_back();
        undo_.push_back(Entry{entry.label, std::move(replay)});
        if (undo_.size() > maxEntries_) undo_.pop_front();
        replay = std::move(entry.snapshot);
        ++revision_;
        return true;
    }
} // namespace tas
