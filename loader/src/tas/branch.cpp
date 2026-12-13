#include "tas/branch.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace tas
{
    BranchManager::BranchManager() { Reset(); }

    void BranchManager::Reset(Replay initial, std::string rootName)
    {
        branches_.clear();
        nextId_ = 1;
        Branch root;
        root.id = nextId_++;
        root.parentId = 0;
        root.branchFrame = 0;
        root.revision = 1;
        root.savedRevision = 1;
        root.name = rootName.empty() ? "main" : std::move(rootName);
        initial.branch = {root.id, 0, 0, root.revision, root.name};
        root.data = std::make_shared<Replay>(std::move(initial));
        activeId_ = root.id;
        branches_.push_back(std::move(root));
    }

    BranchManager::Branch *BranchManager::FindMut(std::uint32_t id)
    {
        if (id == 0) id = activeId_;
        for (Branch &b: branches_)
            if (b.id == id) return &b;
        return nullptr;
    }

    const BranchManager::Branch *BranchManager::FindConst(std::uint32_t id) const
    {
        if (id == 0) id = activeId_;
        for (const Branch &b: branches_)
            if (b.id == id) return &b;
        return nullptr;
    }

    std::uint32_t BranchManager::CreateBranch(std::string name, std::uint32_t branchFrame, std::uint32_t sourceId,
                                              bool truncateAtBranchFrame)
    {
        const Branch *src = FindConst(sourceId);
        if (!src || !src->data) return 0;

        Branch child;
        child.id = nextId_++;
        child.parentId = src->id;
        child.branchFrame = std::min<std::uint32_t>(branchFrame, static_cast<std::uint32_t>(src->data->FrameCount()));
        child.revision = 1;
        child.savedRevision = 0; // Unsaved new branch
        child.name = name.empty() ? ("branch-" + std::to_string(child.id)) : std::move(name);

        if (truncateAtBranchFrame && child.branchFrame < src->data->FrameCount())
        {
            auto copy = std::make_shared<Replay>(*src->data);
            copy->Truncate(child.branchFrame);
            copy->branch = {child.id, child.parentId, child.branchFrame, child.revision, child.name};
            child.data = std::move(copy);
        } else
        {
            // Copy-on-write: share the immutable Replay until the child (or parent) is mutated.
            child.data = src->data;
        }

        const std::uint32_t id = child.id;
        branches_.push_back(std::move(child));
        return id;
    }

    std::uint32_t BranchManager::DuplicateBranch(std::uint32_t sourceId, std::string name)
    {
        const Branch *src = FindConst(sourceId);
        if (!src || !src->data) return 0;
        return CreateBranch(std::move(name), static_cast<std::uint32_t>(src->data->FrameCount()), src->id, false);
    }

    bool BranchManager::SwitchBranch(std::uint32_t id)
    {
        if (!FindConst(id)) return false;
        activeId_ = id;
        return true;
    }

    bool BranchManager::RenameBranch(std::uint32_t id, std::string name)
    {
        if (name.empty()) return false;
        Branch *b = FindMut(id);
        if (!b) return false;
        b->name = std::move(name);
        if (b->data.use_count() == 1) b->data->branch.name = b->name;
        return true;
    }

    bool BranchManager::DeleteBranch(std::uint32_t id)
    {
        if (branches_.size() <= 1) return false;
        auto it = std::find_if(branches_.begin(), branches_.end(), [id](const Branch &b) { return b.id == id; });
        if (it == branches_.end()) return false;
        const bool wasActive = (it->id == activeId_);
        branches_.erase(it);
        if (wasActive) activeId_ = branches_.front().id;
        return true;
    }

    std::shared_ptr<const Replay> BranchManager::Active() const
    {
        const Branch *b = FindConst(activeId_);
        return b ? b->data : nullptr;
    }

    std::shared_ptr<const Replay> BranchManager::Find(std::uint32_t id) const
    {
        const Branch *b = FindConst(id);
        return b ? b->data : nullptr;
    }

    Replay &BranchManager::ActiveMut(const std::string &editLabel)
    {
        Branch *b = FindMut(activeId_);
        if (!b)
        {
            Reset();
            b = &branches_.front();
        }
        // Copy-on-write detach if shared with another branch
        if (b->data.use_count() > 1) b->data = std::make_shared<Replay>(*b->data);
        if (!editLabel.empty()) b->history.Push(*b->data, editLabel);
        ++b->revision;
        b->data->branch = {b->id, b->parentId, b->branchFrame, b->revision, b->name};
        return *b->data;
    }

    void BranchManager::MarkSaved(std::uint32_t id)
    {
        if (Branch *b = FindMut(id)) b->savedRevision = b->revision;
    }

    bool BranchManager::IsDirty(std::uint32_t id) const
    {
        const Branch *b = FindConst(id);
        return b ? (b->revision != b->savedRevision) : false;
    }

    History &BranchManager::ActiveHistory()
    {
        Branch *b = FindMut(activeId_);
        if (!b)
        {
            Reset();
            b = &branches_.front();
        }
        return b->history;
    }

    bool BranchManager::Undo()
    {
        Branch *b = FindMut(activeId_);
        if (!b || !b->history.CanUndo()) return false;
        if (b->data.use_count() > 1) b->data = std::make_shared<Replay>(*b->data);
        if (!b->history.Undo(*b->data)) return false;
        ++b->revision;
        b->data->branch = {b->id, b->parentId, b->branchFrame, b->revision, b->name};
        return true;
    }

    bool BranchManager::Redo()
    {
        Branch *b = FindMut(activeId_);
        if (!b || !b->history.CanRedo()) return false;
        if (b->data.use_count() > 1) b->data = std::make_shared<Replay>(*b->data);
        if (!b->history.Redo(*b->data)) return false;
        ++b->revision;
        b->data->branch = {b->id, b->parentId, b->branchFrame, b->revision, b->name};
        return true;
    }

    std::vector<BranchSummary> BranchManager::List() const
    {
        std::vector<BranchSummary> out;
        out.reserve(branches_.size());
        for (const Branch &b: branches_)
        {
            BranchSummary s;
            s.id = b.id;
            s.parentId = b.parentId;
            s.branchFrame = b.branchFrame;
            s.revision = b.revision;
            s.name = b.name;
            s.frames = b.data ? b.data->FrameCount() : 0;
            s.duration = b.data ? b.data->Duration() : 0.0;
            s.dirty = (b.revision != b.savedRevision);
            s.active = (b.id == activeId_);
            out.push_back(std::move(s));
        }
        return out;
    }

    BranchComparison BranchManager::Compare(std::uint32_t idA, std::uint32_t idB) const
    {
        BranchComparison cmp;
        const Branch *a = FindConst(idA);
        const Branch *b = FindConst(idB);
        if (!a || !b || !a->data || !b->data) return cmp;

        const Replay &ra = *a->data;
        const Replay &rb = *b->data;
        cmp.valid = true;
        cmp.branchA = a->id;
        cmp.branchB = b->id;
        cmp.frameDiff = static_cast<std::int64_t>(rb.FrameCount()) - static_cast<std::int64_t>(ra.FrameCount());
        cmp.durationDiff = rb.Duration() - ra.Duration();

        const std::size_t sharedFrames = std::min(ra.FrameCount(), rb.FrameCount());
        for (std::size_t fi = 0; fi < sharedFrames; ++fi)
        {
            const Frame &fa = ra.frames[fi];
            const Frame &fb = rb.frames[fi];
            bool same = (fa.count == fb.count) && (std::fabs(fa.dt - fb.dt) <= 1e-7f);
            for (std::uint32_t j = 0; same && j < fa.count; ++j)
            {
                const Event &ea = ra.events[fa.first + j];
                const Event &eb = rb.events[fb.first + j];
                same = (ra.Name(ea.name) == rb.Name(eb.name)) &&
                       (ea.kind == eb.kind) &&
                       (ea.gamepad == eb.gamepad) &&
                       (ra.ControllerOf(fa.first + j) == rb.ControllerOf(fb.first + j)) &&
                       (std::fabs(ea.value - eb.value) <= 1e-6f) &&
                       (std::fabs(ea.value2 - eb.value2) <= 1e-6f);
            }
            if (!same)
            {
                cmp.firstInputDiff = static_cast<std::int64_t>(fi);
                break;
            }
        }

        const std::size_t sharedSync = std::min(ra.sync.size(), rb.sync.size());
        for (std::size_t fi = 0; fi < sharedSync; ++fi)
        {
            const Sync &sa = ra.sync[fi];
            const Sync &sb = rb.sync[fi];
            if (sa != sb && cmp.firstSyncDiff < 0) cmp.firstSyncDiff = static_cast<std::int64_t>(fi);
            if (sa.present && sb.present)
            {
                const float dx = sb.x - sa.x;
                const float dy = sb.y - sa.y;
                const float dz = sb.z - sa.z;
                const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (dist > cmp.maxPositionDelta)
                {
                    cmp.maxPositionDelta = dist;
                    cmp.maxPositionFrame = static_cast<std::int64_t>(fi);
                }
            }
        }
        return cmp;
    }
} // namespace tas
