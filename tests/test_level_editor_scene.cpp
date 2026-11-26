// The level editor's scene graph (features/misc/level_editor/scene.h): ids, parents, repair and tree order.

#include "features/misc/level_editor/scene.h"

#include <gtest/gtest.h>

#include <set>
#include <string>
#include <vector>

namespace
{
	namespace scene = level_editor::scene;

	struct Entry
	{
		std::string id, parent;
	};

	std::string Id(char c) { return std::string(32, c); }
}

TEST(LevelEditorScene, NewIdsAreValidAndDistinct)
{
	std::set<std::string> ids;
	for (int i = 0; i < 1000; ++i) {
		const std::string id = scene::NewId();
		EXPECT_TRUE(scene::IsId(id)) << id;
		ids.insert(id);
	}
	EXPECT_EQ(ids.size(), 1000u);
	EXPECT_FALSE(scene::IsId(""));
	EXPECT_FALSE(scene::IsId(std::string(32, 'G')));
	EXPECT_FALSE(scene::IsId(std::string(31, 'a')));
}

TEST(LevelEditorScene, RepairGivesIdsAndClearsBadParents)
{
	std::vector<Entry> e = {
		{"", ""},					// No id
		{Id('a'), ""},
		{Id('a'), Id('a')},			// A repeated id (it gets a new one, and stays under the first 'a')
		{Id('b'), Id('f')},			// A parent that doesn't exist
		{Id('c'), Id('a')},			// Fine: under the first 'a'
	};
	EXPECT_TRUE(scene::Repair(e));
	std::set<std::string> ids;
	for (const Entry& x : e) {
		EXPECT_TRUE(scene::IsId(x.id));
		ids.insert(x.id);
	}
	EXPECT_EQ(ids.size(), e.size());
	EXPECT_EQ(e[1].id, Id('a'));
	EXPECT_NE(e[2].id, Id('a'));
	EXPECT_EQ(e[2].parent, Id('a'));
	EXPECT_TRUE(e[3].parent.empty());
	EXPECT_EQ(e[4].parent, Id('a'));
	EXPECT_FALSE(scene::Repair(e));		// Already consistent
}

TEST(LevelEditorScene, RepairBreaksCycles)
{
	std::vector<Entry> e = {{Id('a'), Id('b')}, {Id('b'), Id('c')}, {Id('c'), Id('a')}, {Id('d'), Id('c')}};
	EXPECT_TRUE(scene::Repair(e));
	for (const Entry& x : e) EXPECT_FALSE(scene::IsAncestor(e, x.id, x.id));
	EXPECT_EQ(scene::TreeOrder(e).size(), e.size());	// Every entry reachable from a root again
}

TEST(LevelEditorScene, AncestorsAndDescendants)
{
	// a > b > c, a > d, e
	const std::vector<Entry> e = {{Id('a'), ""}, {Id('b'), Id('a')}, {Id('c'), Id('b')}, {Id('d'), Id('a')}, {Id('e'), ""}};
	EXPECT_TRUE(scene::IsAncestor(e, Id('a'), Id('c')));
	EXPECT_TRUE(scene::IsAncestor(e, Id('b'), Id('c')));
	EXPECT_FALSE(scene::IsAncestor(e, Id('c'), Id('a')));
	EXPECT_FALSE(scene::IsAncestor(e, Id('a'), Id('a')));
	EXPECT_FALSE(scene::IsAncestor(e, Id('a'), Id('e')));
	EXPECT_EQ(scene::Descendants(e, Id('a')), (std::vector<int>{1, 2, 3}));
	EXPECT_TRUE(scene::Descendants(e, Id('e')).empty());
}

TEST(LevelEditorScene, TreeOrderIsDepthFirstInFileOrder)
{
	// File order: d (under a), a, e, b (under a), c (under b)
	const std::vector<Entry> e = {{Id('d'), Id('a')}, {Id('a'), ""}, {Id('e'), ""}, {Id('b'), Id('a')}, {Id('c'), Id('b')}};
	std::vector<int> depth;
	const std::vector<int> order = scene::TreeOrder(e, &depth);
	EXPECT_EQ(order, (std::vector<int>{1, 0, 3, 4, 2}));		// a, d, b, c, e
	EXPECT_EQ(depth, (std::vector<int>{0, 1, 1, 2, 0}));
}
