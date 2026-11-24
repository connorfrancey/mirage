#include "features/misc/object_inspector_model.h"
#include "runtime/changes.h"

#include <gtest/gtest.h>

#include <limits>

namespace inspector = mirage::inspector;

TEST(ObjectInspector, OutlineBoundsRejectInvalidExtentsAndEncloseMultipleComponents)
{
    inspector::OutlineBounds bounds;
    bounds.Include({}, {});
    bounds.Include({}, {-1, 1, 1});
    bounds.Include({std::numeric_limits<float>::infinity(), 0, 0}, {1, 1, 1});
    EXPECT_FALSE(bounds.valid);

    bounds.Include({10, 20, 30}, {1, 2, 3});
    bounds.Include({20, 10, 40}, {2, 1, 4});
    ASSERT_TRUE(bounds.valid);
    EXPECT_EQ(bounds.low.x, 9.f);
    EXPECT_EQ(bounds.low.y, 9.f);
    EXPECT_EQ(bounds.low.z, 27.f);
    EXPECT_EQ(bounds.high.x, 22.f);
    EXPECT_EQ(bounds.high.y, 22.f);
    EXPECT_EQ(bounds.high.z, 44.f);
}

TEST(ObjectInspector, RejectsUnavailableAndOverflowingLayouts)
{
    EXPECT_TRUE(inspector::FitsExtent(24, 12, 4, 3));
    EXPECT_FALSE(inspector::FitsExtent(24, 12, 4, 4));
    EXPECT_FALSE(inspector::FitsExtent(24, 25, 1, 1));
    EXPECT_FALSE(inspector::FitsExtent(24, 0, 0, 1));
    EXPECT_FALSE(inspector::FitsExtent(24, 4, 4, SIZE_MAX));
}

TEST(ObjectInspector, RefusesAReusedSlotWithADifferentObjectName)
{
    EXPECT_TRUE(inspector::EqualIdentity(5, 100, 2, 5, 100, 2));
    EXPECT_FALSE(inspector::EqualIdentity(5, 100, 2, 5, 100, 3));
    EXPECT_FALSE(inspector::EqualIdentity(5, 100, 2, 6, 100, 2));
}

TEST(ObjectInspector, FiltersNamesAndFormatsKnownAndUnknownEnumValues)
{
    EXPECT_TRUE(inspector::Matches("GroundSpeed", "speed"));
    EXPECT_FALSE(inspector::Matches("Location", "gravity"));
    EXPECT_EQ(inspector::EnumLabel(1, {"Walking", "Falling"}), "Falling");
    EXPECT_EQ(inspector::EnumLabel(255, {"Walking", "Falling"}), "255");
}

TEST(ObjectInspector, UndoRestoresTheStackInReverseAndSkipsDestroyedTargets)
{
    namespace changes = mirage::changes;
    const std::string owner = "mirage.object-inspector.unit-test";
    int value = 3;
    bool alive = true;
    ASSERT_GT(changes::Begin(owner, "Edit first value"), 0);
    EXPECT_TRUE(changes::RecordUndo("GroundSpeed", [&] {
        if (!alive) return false;
        value = 3;
        return true;
    }));
    value = 4;
    changes::End();
    const int last = changes::Begin(owner, "Edit again");
    ASSERT_GT(last, 0);
    EXPECT_TRUE(changes::RecordUndo("GroundSpeed", [&] {
        value = 4;
        return true;
    }));
    value = 5;
    changes::End();
    EXPECT_EQ(changes::Revert(owner, last).restored, 1);
    EXPECT_EQ(value, 4);
    alive = false;
    EXPECT_EQ(changes::RevertAndForget(owner).gone, 1);
    EXPECT_TRUE(changes::List(owner).empty());
    EXPECT_EQ(value, 4);
}

TEST(ObjectInspector, GeneratesTypedPathsAndLuaUsesOneBasedIndexes)
{
    using inspector::Language;
    using inspector::Target;
    EXPECT_EQ(inspector::Snippet(Target::Pawn, Language::Lua, {}, "Location.Z"),
        "local object = mirage.pawn()\nlocal value = object and object[\"Location\"][\"Z\"]");
    EXPECT_EQ(inspector::LuaPath("StreamingLevels[2].PackageName"), "[\"StreamingLevels\"][3][\"PackageName\"]");
    EXPECT_EQ(inspector::Snippet(Target::World, Language::Cpp, {}, "WorldGravityZ"),
        "auto object = mirage::Object::World();\nauto value = object.Get<float>(\"WorldGravityZ\");");
    EXPECT_EQ(inspector::Snippet(Target::Named, Language::CSharp, "Actor Test.\"A\"", "Name"),
        "var obj = GameObject.Find(\"Actor Test.\\\"A\\\"\");\nvar value = obj.Get(\"Name\");");
    EXPECT_NE(inspector::Snippet(Target::Named, Language::Lua, {}, "GroundSpeed", "float", "Engine.Pawn", "TestPawn")
        .find("if #hits == 1 then return hits[1] end"), std::string::npos);
    EXPECT_NE(inspector::Snippet(Target::Named, Language::CSharp, {}, "GroundSpeed", "float", "Engine.Pawn", "TestPawn")
        .find("GameObject.FindActor(\"Engine.Pawn\", \"TestPawn\")"), std::string::npos);
}
