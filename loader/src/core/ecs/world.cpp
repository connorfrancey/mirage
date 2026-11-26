#include "world.h"
#include "core/ecs/world.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cassert>
#include <chrono>
#include <exception>

namespace mirage::ecs
{
    namespace
    {
        constexpr unsigned kMaxConsecutiveFailures = 5;

        constexpr std::size_t Index(Phase p) { return static_cast<std::size_t>(p); }
    }

    struct World::System
    {
        SystemId id = 0;
        Phase phase = Phase::Tick;
        SystemFn fn;
        SystemOptions options;
        bool removed = false; // Under sysLock_
        unsigned consecutiveFailures = 0; // Game thread
        std::atomic<bool> disabled{false};
        std::atomic<std::uint64_t> calls{0}, failures{0}, nanoseconds{0};
    };

    void World::ReportFailure(std::string_view where, const char* what) noexcept
    {
        try
        {
            spdlog::warn("ECS: {} failed: {}", where, what ? what : "unknown exception");
        }
        catch (...)
        {
            // Do nothing
        }
    }

    World::World(events::EventBus& bus) : bus_(bus)
    {
        registry_.on_destroy<ActorRef>().connect < &World::OnActorRefDestroyed > (*this);
    }

    World::~World()
    {
        levelSub_.Reset();
        subs_.clear();
        relays_.clear();
        registry_.on_destroy<ActorRef>().disconnect < &World::OnActorRefDestroyed > (*this);
    }

    bool World::OnOwnerThread() const
    {
        return owner_ == std::thread::id{} || owner_ == std::this_thread::get_id();
    }

    void World::Bind()
    {
        owner_ = std::this_thread::get_id();
        levelSub_.Reset();
        levelSub_ = bus_.Subscribe<events::LevelLoad>(
            [this](const events::LevelLoad& e)
            {
                if (!OnOwnerThread())
                {
                    // No game-thread dispatcher set: don't touch the registry from here
                    if (!e.finished) Defer([](World& w) { w.Clear(); });
                    else Defer([](World& w) { w.SyncActors(); });
                    return;
                }
                if (!e.finished) Clear();
                else Defer([](World& w) { w.SyncActors(); });
            },
            {.priority = 1000, .where = events::Where::GameThread, .owner = "ECS world"});
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Frame
    // -----------------------------------------------------------------------------------------------------------------
    void World::Run(Phase phase, float dt)
    {
        assert(OnOwnerThread());
        assert(!running_ && "World::Run is not reentrant");
        if (phase == Phase::PreTick) Housekeeping();

        running_ = true;
        auto& list = phases_[Index(phase)];
        for (std::size_t i = 0; i < list.size(); ++i)
        {
            // The list doesn't change while running_ (adds are pending, removes are flags)
            System& s = *list[i];
            if (s.removed || s.disabled.load(std::memory_order_relaxed)) continue;
            const auto t0 = std::chrono::steady_clock::now();
            bool failed = false;
            try
            {
                s.fn(*this, dt);
            } catch (const std::exception& e)
            {
                failed = true;
                ReportFailure(s.options.name, e.what());
            } catch (...)
            {
                failed = true;
                ReportFailure(s.options.name, nullptr);
            }
            const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).
                    count();
            s.nanoseconds.fetch_add(static_cast<std::uint64_t>(ns), std::memory_order_relaxed);
            s.calls.fetch_add(1, std::memory_order_relaxed);
            if (!failed)
            {
                s.consecutiveFailures = 0;
            } else
            {
                s.failures.fetch_add(1, std::memory_order_relaxed);
                if (++s.consecutiveFailures >= kMaxConsecutiveFailures)
                {
                    s.disabled.store(true);
                    spdlog::error("ECS: system {} ({}) disabled after {} consecutive failures", s.options.name,
                                  s.options.owner.empty() ? "?" : s.options.owner, kMaxConsecutiveFailures);
                }
            }
        }
        running_ = false;
        FlushPending();
        if (clearPending_)
        {
            clearPending_ = false;
            Clear();
        }
    }

    void World::Housekeeping()
    {
        Drain();
        if (syncInterval_ != 0 && ++sinceSync_ >= syncInterval_)
        {
            sinceSync_ = 0;
            try
            {
                SyncActors();
            } catch (const std::exception& e)
            {
                ReportFailure("actor sync", e.what());
            } catch (...)
            {
                ReportFailure("actor sync", nullptr);
            }
        }
        try
        {
            dispatcher_.update();
        } catch (const std::exception& e)
        {
            // Listeners registered through ModScope never throw; this is for raw sinks
            ReportFailure("event dispatch", e.what());
        } catch (...)
        {
            ReportFailure("event dispatch", nullptr);
        }
    }

    void World::Defer(std::function < void(World &) > fn)
    {
        std::lock_guard<std::mutex> l(deferLock_);
        deferred_.push_back(std::move(fn));
    }

    void World::Drain()
    {
        std::vector < std::function<void(World &)> > work;
        {
            std::lock_guard<std::mutex> l(deferLock_);
            work.swap(deferred_);
        }
        for (auto& fn: work)
        {
            try
            {
                fn(*this);
            } catch (const std::exception& e)
            {
                ReportFailure("deferred work", e.what());
            } catch (...)
            {
                ReportFailure("deferred work", nullptr);
            }
        }
    }

    void World::Clear()
    {
        assert(OnOwnerThread());
        if (running_)
        {
            clearPending_ = true;
            return;
        }
        Emit(WorldCleared{generation_});
        registry_.clear(); // OnActorRefDestroyed fires for every actor entity
        actors_.clear();
        ++generation_;
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Actors
    // -----------------------------------------------------------------------------------------------------------------

    entt::entity World::Track(void* actor, std::string_view className)
    {
        assert(OnOwnerThread());
        if (!actor) return entt::null;
        if (auto it = actors_.find(actor); it != actors_.end())
        {
            it->second.seen = stamp_;
            return it->second.entity;
        }
        const entt::entity e = registry_.create();
        registry_.emplace<ActorRef>(e, actor);
        if (!className.empty()) registry_.emplace<ActorClass>(e, std::string(className));
        actors_.emplace(actor, ActorEntry{e, stamp_});
        Emit(ActorTracked{e, actor});
        return e;
    }

    void World::Untrack(void* actor)
    {
        assert(OnOwnerThread());
        if (auto it = actors_.find(actor); it != actors_.end()) registry_.destroy(it->second.entity);
    }

    void World::OnActorRefDestroyed(entt::registry& registry, entt::entity entity)
    {
        // Runs for every way an actor entity can die (Untrack, Clear, DestroyOwnedBy, a direct registry.destroy)
        void* actor = registry.get<ActorRef>(entity).actor;
        Emit(ActorUntracked{entity, actor});
        actors_.erase(actor);
    }

    entt::entity World::Find(void* actor) const
    {
        const auto it = actors_.find(actor);
        return it == actors_.end() ? entt::entity{entt::null} : it->second.entity;
    }

    void * World::ActorOf(entt::entity entity) const
    {
        if (!registry_.valid(entity)) return nullptr;
        const auto* ref = registry_.try_get<ActorRef>(entity);
        return ref ? ref->actor : nullptr;
    }

    void World::SetActorSource(ActorSource source)
    {
        source_ = std::move(source);
    }

    void World::SyncActors()
    {
        assert(OnOwnerThread());
        stale_.clear();
        if (source_.enumerate)
        {
            ++stamp_;
            source_.enumerate([this](void* actor, std::string_view className)
            {
                if (!actor || (source_.alive && !source_.alive(actor))) return;
                Track(actor, className); // Known actors just get their stamp refreshed
            });
            for (const auto& [actor, entry]: actors_)
                if (entry.seen != stamp_) stale_.push_back(actor);
        } else if (source_.alive)
        {
            for (const auto& [actor, entry]: actors_)
                if (!source_.alive(actor)) stale_.push_back(actor);
        } else
        {
            return;
        }
        for (void* actor: stale_) Untrack(actor);
        stale_.clear();
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Entities
    // -----------------------------------------------------------------------------------------------------------------

    entt::entity World::Create(std::string_view owner)
    {
        assert(OnOwnerThread());
        const entt::entity e = registry_.create();
        if (!owner.empty()) registry_.emplace<Owner>(e, std::string(owner));
        return e;
    }

    std::size_t World::DestroyOwnedBy(std::string_view owner)
    {
        assert(OnOwnerThread());
        std::vector<entt::entity> doomed;
        for (auto [e, o]: registry_.view<Owner>().each())
            if (o.id == owner) doomed.push_back(e);
        for (entt::entity e: doomed)
            if (registry_.valid(e)) registry_.destroy(e);
        return doomed.size();
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Systems
    // -----------------------------------------------------------------------------------------------------------------

    void World::Insert(std::shared_ptr<System> system)
    {
        auto& list = phases_[Index(system->phase)];
        const auto at = std::find_if(list.begin(), list.end(), [&](const std::shared_ptr<System>& x)
        {
            return x->options.priority < system->options.priority;
        });
        list.insert(at, std::move(system));
    }

    void World::CompactLocked()
    {
        if (running_) return; // FlushPending() compacts at the end of the phase
        const auto gone = [](const std::shared_ptr<System>& s) { return s->removed; };
        for (auto& list: phases_) list.erase(std::remove_if(list.begin(), list.end(), gone), list.end());
        pending_.erase(std::remove_if(pending_.begin(), pending_.end(), gone), pending_.end());
    }

    void World::FlushPending()
    {
        std::lock_guard<std::mutex> l(sysLock_);
        for (auto& s: pending_)
            if (!s->removed) Insert(std::move(s));
        pending_.clear();
        CompactLocked();
    }

    SystemId World::AddSystem(Phase phase, SystemFn fn, SystemOptions options)
    {
        assert(OnOwnerThread());
        auto s = std::make_shared<System>();
        s->phase = phase;
        s->fn = std::move(fn);
        s->options = std::move(options);
        std::lock_guard<std::mutex> l(sysLock_);
        s->id = nextSystemId_++;
        if (s->options.name.empty()) s->options.name = "system#" + std::to_string(s->id);
        const SystemId id = s->id;
        if (running_) pending_.push_back(std::move(s));
        else Insert(std::move(s));
        return id;
    }

    bool World::RemoveSystem(SystemId id)
    {
        assert(OnOwnerThread());
        std::lock_guard<std::mutex> l(sysLock_);
        bool found = false;
        const auto mark = [&](std::vector<std::shared_ptr<System> >& list)
        {
            for (auto& s: list)
                if (s->id == id && !s->removed)
                {
                    s->removed = true;
                    found = true;
                }
        };
        for (auto& list: phases_) mark(list);
        mark(pending_);
        if (found) CompactLocked();
        return found;
    }

    std::size_t World::RemoveSystemsOwnedBy(std::string_view owner)
    {
        assert(OnOwnerThread());
        std::lock_guard<std::mutex> l(sysLock_);
        std::size_t count = 0;
        const auto mark = [&](std::vector<std::shared_ptr<System> >& list)
        {
            for (auto& s: list)
                if (!s->removed && s->options.owner == owner)
                {
                    s->removed = true;
                    ++count;
                }
        };
        for (auto& list: phases_) mark(list);
        mark(pending_);
        if (count) CompactLocked();
        return count;
    }

    bool World::SetSystemEnabled(SystemId id, bool enabled)
    {
        std::lock_guard<std::mutex> l(sysLock_);
        for (auto& list: phases_)
            for (auto& s: list)
                if (s->id == id && !s->removed)
                {
                    s->disabled.store(!enabled);
                    s->consecutiveFailures = 0;
                    return true;
                }
        return false;
    }

    std::vector<SystemStats> World::Snapshot() const
    {
        std::lock_guard<std::mutex> l(sysLock_);
        std::vector<SystemStats> out;
        for (const auto& list: phases_)
        {
            for (const auto& s: list)
            {
                if (s->removed) continue;
                SystemStats st;
                st.id = s->id;
                st.name = s->options.name;
                st.owner = s->options.owner;
                st.phase = s->phase;
                st.calls = s->calls.load(std::memory_order_relaxed);
                st.failures = s->failures.load(std::memory_order_relaxed);
                st.milliseconds = static_cast<double>(s->nanoseconds.load(std::memory_order_relaxed)) / 1e6;
                st.disabled = s->disabled.load(std::memory_order_relaxed);
                out.push_back(std::move(st));
            }
        }
        return out;
    }
}
