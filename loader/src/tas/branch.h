#pragma once
// Non-destructive copy-on-write replay branching and branch comparison.
// Pure C++ with no Windows/UE3 dependencies.

#include "tas/history.h"
#include "tas/replay.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace tas
{
    struct BranchSummary
    {
        std::uint32_t id = 0;
        std::uint32_t parentId = 0;
        std::uint32_t branchFrame = 0;
        std::uint64_t revision = 0;
        std::string name;
        std::size_t frames = 0;
        double duration = 0.0;
        bool dirty = false;
        bool active = false;
    };

    struct BranchComparison
    {
        bool valid = false;
        std::uint32_t branchA = 0;
        std::uint32_t branchB = 0;
        std::int64_t frameDiff = 0;         // B.frames - A.frames
        double durationDiff = 0.0;          // B.duration - A.duration
        std::int64_t firstInputDiff = -1;   // -1 if inputs match across shared frames
        std::int64_t firstSyncDiff = -1;    // -1 if sync matches across shared frames
        float maxPositionDelta = 0.f;       // Max Euclidean XYZ delta across shared sync frames
        std::int64_t maxPositionFrame = -1;
    };

    class BranchManager
    {
    public:
        BranchManager();

        // Resets all branches and installs `initial` as the root ("main") branch.
        void Reset(Replay initial = {}, std::string rootName = "main");

        // Creates a new non-destructive branch from `sourceId` (0 = active branch) at `branchFrame`.
        // Does not overwrite or mutate the source branch. Returns the new branch ID (0 on failure).
        std::uint32_t CreateBranch(std::string name, std::uint32_t branchFrame = 0, std::uint32_t sourceId = 0,
                                   bool truncateAtBranchFrame = false);

        // Duplicates an entire branch under a new name. Returns the new branch ID (0 on failure).
        std::uint32_t DuplicateBranch(std::uint32_t sourceId, std::string name);

        bool SwitchBranch(std::uint32_t id);
        bool RenameBranch(std::uint32_t id, std::string name);
        bool DeleteBranch(std::uint32_t id); // Refuses to delete the last remaining branch

        std::uint32_t ActiveId() const { return activeId_; }
        std::size_t Count() const { return branches_.size(); }

        // Read-only shared access (zero-copy).
        std::shared_ptr<const Replay> Active() const;
        std::shared_ptr<const Replay> Find(std::uint32_t id) const;

        // Mutable access with copy-on-write detach, optional undo capture, and revision bump.
        Replay &ActiveMut(const std::string &editLabel = {});
        void MarkSaved(std::uint32_t id = 0); // 0 = active branch
        bool IsDirty(std::uint32_t id = 0) const;

        History &ActiveHistory();
        bool Undo();
        bool Redo();

        std::vector<BranchSummary> List() const;
        BranchComparison Compare(std::uint32_t idA, std::uint32_t idB) const;

    private:
        struct Branch
        {
            std::uint32_t id = 0;
            std::uint32_t parentId = 0;
            std::uint32_t branchFrame = 0;
            std::uint64_t revision = 1;
            std::uint64_t savedRevision = 1;
            std::string name;
            std::shared_ptr<Replay> data;
            History history;
        };

        Branch *FindMut(std::uint32_t id);
        const Branch *FindConst(std::uint32_t id) const;

        std::vector<Branch> branches_;
        std::uint32_t activeId_ = 0;
        std::uint32_t nextId_ = 1;
    };
} // namespace tas
