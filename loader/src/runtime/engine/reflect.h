#pragma once
/** @file
 * @ingroup mirage_scripting
 * @brief Game-thread property lookup over objects, structures and call buffers.
 */
// Game objects by name (Mirage, step 6): a property of an object, a member of a struct in it, a parameter of a call,
// found through the engine's own UProperty objects and a dotted path ("Location.Z", "Velocity", "Controller").
//
//     reflect::Value v = reflect::Resolve(pawn->Class, pawn, "Location.Z");
//     float z = reflect::GetFloat(v);
//     reflect::SetFloat(v, z + 100.f);
//
// What the menu's mods reach game objects with (MirageApi object_* / call_*, the `mirage` Lua table). Game thread.

#include "runtime/world/layout.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include <string_view>

namespace Classes
{
    class UObject;
    class UStruct;
    class UClass;
    class UField;
}

namespace mirage::reflect
{
    struct Member
    {
        std::string name;
        layout::Kind kind = layout::Kind::Unknown;
        std::uint32_t offset = 0, elementSize = 0, arrayDim = 1, boolMask = 0;
        std::uint64_t flags = 0;
        const Classes::UField* declaration = nullptr;
        Classes::UStruct* structType = nullptr; // Struct: its UScriptStruct
        Classes::UClass* objectClass = nullptr; // Object, Class, Component: the class it holds
        std::shared_ptr<const Member> inner; // Array: what one element is (its offset 0)
    };

    // A dynamic array (TArray) as the engine keeps it
    struct ArrayHeader
    {
        std::uint8_t* data;
        std::int32_t count, max;
    };

    // The property `name` of `type` or a struct/class it extends (cached per type). nullptr if there is none.
    const Member * Find(Classes::UStruct* type, std::string_view name);

    // Every property of `type` and what it extends (cached per type, like Find), in no particular order. Game thread.
    std::vector<const Member *> List(Classes::UStruct* type);

    /// @ingroup mirage_scripting
    /// @brief Borrowed reflected member and resolved address.
    /// @warning Valid only while the underlying storage and reflection cache entry are alive.
    struct Value
    {
        const Member* member = nullptr;
        std::uint8_t* address = nullptr;
        std::string error; // Why the path doesn't resolve
        explicit operator bool() const { return member && address; }
    };

    // `base` is an instance of `type` (an object and its class, a call's parameters and its function). A part of the
    // path may index an array, 0-based: "StreamingLevels[2].PackageName" (a dynamic array, checked against its count),
    // "Foo[3]" (a static one). An array without an index is the array itself (ArrayCount); a static one stays its
    // first element for everything else, as before.
    /// @brief Resolve a property path against live storage and type metadata.
    /// @param type Declaring layout or a derived class.
    /// @param base Storage for an instance of the supplied layout.
    /// @param path Dotted path with optional zero-based array subscripts.
    /// @return Borrowed value on success or a value with an error message.
    /// @note Game thread only.
    Value Resolve(Classes::UStruct* type, void* base, std::string_view path);

    // Reading and writing a value of the kind the member has. Get on another kind gives 0 / "" / nullptr; Set on
    // another kind does nothing and returns false.
    std::int32_t GetInt(const Value& v); // Int, Byte, Bool (0/1)
    float GetFloat(const Value& v); // Float (Int and Byte converted)
    Classes::UObject * GetObj(const Value& v); // Object, Class, Component, Interface
    std::string GetText(const Value& v); // Name, Str (and a number as text)
    std::int32_t ArrayCount(const Value& v); // Array: its elements; a static array (Foo[4]): its size; else 0
    bool SetInt(const Value& v, std::int32_t x); // Int, Byte (0-255), Bool
    bool SetFloat(const Value& v, float x);

    bool SetObj(const Value& v, Classes::UObject* x);

    bool SetText(const Value& v, std::string_view x); // Name only (a string's memory belongs to the engine)

    // Forgets the members found so far: classes of a level's packages go with the level. On a level load.
    void ClearCache();

    // The path cache (Resolve): each path parsed once, each segment with an inline cache of its last type's member.
    // Off: every call parses the path (the self-test measures one against the other).
    void SetPathCache(bool on);

    struct PathCacheStats
    {
        std::size_t paths = 0;
        std::uint64_t hits = 0, misses = 0, inlineHits = 0; // Paths found / parsed; segments that skipped the lookup
    };

    PathCacheStats GetPathCacheStats();

    std::string NameOf(const Classes::UObject* object); // "TdPlayerPawn_0"
    std::string ClassNameOf(const Classes::UObject* object); // "TdPlayerPawn"
}
