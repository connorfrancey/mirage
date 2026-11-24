#pragma once

#include <string>

namespace mirage::ecs
{
    /// @brief Non-owning reference to a game actor (opaque here; the SDK layer casts it back).
    /// Valid only while the entity exists: the world destroys the entity when the actor goes away.
    struct ActorRef
    {
        void* actor = nullptr;
    };

    /// @brief The actor's UE3 class name, when the tracker knew it.
    struct ActorClass
    {
        std::string name;
    };

    /// @brief Which mod created the entity; entities with an owner are destroyed when that mod unloads.
    struct Owner
    {
        std::string id;
    };
}