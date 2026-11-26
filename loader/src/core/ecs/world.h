#pragma once
/** @file
 * @ingroup mirage_core
 * @brief EnTT world: actor tracking, phased systems, and the bridge to the event bus.
 */
// The menu's ECS layer. One World owns an entt::registry and an entt::dispatcher, and is driven from the game thread.
//
//   ecs::World world;
//   world.Bind();                                         // dllmain, on the game thread: owner thread + level-load handling
//   world.SetActorSource({ .enumerate = EnumerateActors, .alive = IsActorAlive });
//   world.Forward<events::LevelLoad>();                   // bus -> ECS listeners
//   world.Relay<MyEvent>();                               // ECS -> bus
//
//   world.AddSystem(ecs::Phase::Tick, [](ecs::World& w, float dt) { ... }, {.name = "Regen", .owner = "my_mod"});
//
//   // hooks:  PlayerTick -> world.Run(Phase::PreTick / Tick / PostTick, dt)
//   //         SpawnActor -> world.Track(actor, cls)       Destroy -> world.Untrack(actor)
//
// Entities are only ever touched on the game thread. Anything from another thread goes through Defer(), which runs at
// the start of the next PreTick. Run(PreTick) also does the housekeeping: deferred work, actor sync, event dispatch.
//
// Exceptions never leave the world: a throwing system is logged and skipped (and disabled after repeated failures), a
// throwing listener of an event the world triggers itself is logged.
#include "core/ecs/components.h"
#include "core/events.h"

#include <entt/entt.hpp>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace mirage::ecs
{
    class World;

    enum class Phase : std::uint8_t { PreTick, Tick, PostTick };
    inline constexpr std::size_t kPhaseCount = 3;

    using SystemId = std::uint64_t;
    using SystemFn = std::function<void(World&, float dt)>;

    struct SystemOptions
    {
        std::string name;           // For the diagnostics and the log
        std::string owner;          // Mod id: RemoveSystemsOwnedBy() on unload
        int priority = 0;           // Higher first within a phase.
    };

    struct SystemStats
    {
        SystemId id = 0;
        std::string name, owner;
        Phase phase = Phase::Tick;
        std::uint64_t calls = 0, failures = 0;
        double milliseconds = 0.0;              // In the system, in total
        bool disabled = false;                  // Disabled due to repeated failures
    };

    /// @brief How the world learns which actors exist (the SDK layer provides it).
    struct ActorSource
    {
        using Visitor = std::function<void(void* actor, std::string_view className)>;
        /// Calls the visitor for every live actor. When set, SyncActors() makes the tracked set match it exactly.
        std::function<void(const Visitor&)> enumerate;
        /// Whether an actor is still usable (not pending destruction). Used on its own, SyncActors() only prunes.
        std::function<bool(void* actor)> alive;
    };

    // =================================================================================================================
    // Events the world triggers on its dispatcher (listeners run on the game thread)
    // =================================================================================================================
    struct ActorTracked { entt::entity entity; void* actor; };
    struct ActorUntracked { entt::entity entity; void* actor; };    // Before the entity goes: its components are still readable
    struct WorldCleared { std::uint32_t generation;};               // Before everything goes (level change): revert game-side effects here

    // =================================================================================================================
    // World class
    // =================================================================================================================
    /// @ingroup mirage_core
    /// @brief Registry, dispatcher, systems and actor tracking behind one game-thread owner.
    class World
    {
    public:
        explicit World(events::EventBus& bus);
        ~World();
        World(const World&) = delete;
        World& operator=(const World&) = delete;

        /// The calling thread becomes the owner (the game thread); level loads clear the world and resync actors.
        void Bind();

        /// One phase of a frame. PreTick also runs deferred work, the actor sync and queued events. Owner thread.
        void Run(Phase phase, float dt);
        /// Work from any thread, run at the start of the next PreTick.
        void Defer(std::function<void(World&)> fn);
        /// Every entity destroyed (WorldCleared first). Deferred to the end of the phase while one runs.
        void Clear();

        // ---- Actors (owner thread) ------------------------------------------------------------------------------
        entt::entity Track(void* actor, std::string_view className = {});
        void Untrack(void* actor);
        entt::entity Find(void* actor) const;          ///< entt::null when not tracked
        void* ActorOf(entt::entity entity) const;      ///< nullptr when not an actor entity
        void SetActorSource(ActorSource source);
        /// The tracked set made to match the source (see ActorSource). Also runs every few PreTicks.
        void SyncActors();
        void SetSyncInterval(std::uint32_t ticks) { syncInterval_ = ticks; }

        // ---- Entities (owner thread) ----------------------------------------------------------------------------
        entt::entity Create(std::string_view owner = {});
        std::size_t DestroyOwnedBy(std::string_view owner);
        entt::registry& Registry() { return registry_; }
        entt::dispatcher& Dispatcher() { return dispatcher_; }
        std::uint32_t Generation() const { return generation_; }

        // ---- Systems --------------------------------------------------------------------------------------------
        SystemId AddSystem(Phase phase, SystemFn fn, SystemOptions options = {});
        bool RemoveSystem(SystemId id);
        std::size_t RemoveSystemsOwnedBy(std::string_view owner);
        bool SetSystemEnabled(SystemId id, bool enabled);
        std::vector<SystemStats> Snapshot() const;

        // ---- The event bus --------------------------------------------------------------------------------------
        /// Bus events of type E queued on the dispatcher (delivered in PreTick, on the owner thread).
        template <class E>
        void Forward()
        {
            subs_.push_back(bus_.Subscribe<E>([this](const E& e) { dispatcher_.enqueue(e); }));
        }
        /// Dispatcher events of type E published on the bus.
        template <class E>
        void Relay()
        {
            auto listener = std::make_shared<RelayListener<E>>();
            listener->bus = &bus_;
            listener->conn = dispatcher_.sink<E>().template connect<&RelayListener<E>::On>(*listener);
            relays_.push_back(std::move(listener));
        }

    private:
        static void ReportFailure(std::string_view where, const char* what) noexcept;
        struct System;
        struct ActorEntry
        {
            entt::entity entity;
            std::uint64_t seen;             // The stamp_ of the last sync that saw it
        };
        template <class E>
        struct RelayListener
        {
            events::EventBus* bus = nullptr;
            entt::scoped_connection conn;
            void On(const E& e) { bus->Publish(e); }
        };

        template <class E>
        void Emit(const E& e)
        {
            try {
                dispatcher_.trigger(e);
            } catch (const std::exception& ex) {
                ReportFailure("event listener", ex.what());
            } catch (...) {
                ReportFailure("event listener", nullptr);
            }
        }

        bool OnOwnerThread() const;
        void Housekeeping();
        void Drain();
        void OnActorRefDestroyed(entt::registry& registry, entt::entity entity);
        void Insert(std::shared_ptr<System> system);        // sysLock_ held
        void CompactLocked();                               // sysLock_ held
        void FlushPending();

        events::EventBus& bus_;
        entt::registry registry_;
        entt::dispatcher dispatcher_;

        std::thread::id owner_;
        std::uint32_t generation_ = 0;

        std::unordered_map<void*, ActorEntry> actors_;
        std::vector<void*> stale_;                          // Scratch for SyncActors
        ActorSource source_;
        std::uint64_t stamp_ = 0;
        std::uint32_t syncInterval_ = 30, sinceSync_ = 0;

        mutable std::mutex sysLock_;
        std::vector<std::shared_ptr<System>> phases_[kPhaseCount];
        std::vector<std::shared_ptr<System>> pending_;                  // Added while a phase runs
        SystemId nextSystemId_ = 1;
        bool running_ = false;
        bool clearPending_ = false;

        std::mutex deferLock_;
        std::vector<std::function<void(World&)>> deferred_;

        events::Subscription levelSub_;
        std::vector<events::Subscription> subs_;
        std::vector<std::shared_ptr<void>> relays_;
    };
}