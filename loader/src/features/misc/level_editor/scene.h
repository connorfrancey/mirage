// The level editor's scene graph over a layer's entries: each entry has a stable id and the id of the entry it is
// grouped under (its parent, "" at the top). Pure functions over any entry type with `id` and `parent` strings, so they
// run without the game (tests/test_level_editor_scene.cpp).
//
// A parent groups its children: the hierarchy shows them under it, moving it moves them, deleting it lifts them to its
// own parent. Positions stay world positions in the layer file, so the runtime (which ignores id and parent) spawns
// the same level either way.
#pragma once

#include <algorithm>
#include <cstdint>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace level_editor::scene
{
	// A new id: 32 lowercase hex digits (128 random bits)
	inline std::string NewId()
	{
		static thread_local std::mt19937_64 rng{[] {
			std::random_device rd;
			return (static_cast<std::uint64_t>(rd()) << 32) ^ rd();
		}()};
		static constexpr char kHex[] = "0123456789abcdef";
		std::string id(32, '0');
		for (int half = 0; half < 2; ++half) {
			std::uint64_t bits = rng();
			for (int i = 0; i < 16; ++i, bits >>= 4) id[half * 16 + i] = kHex[bits & 0xF];
		}
		return id;
	}

	inline bool IsId(std::string_view s)
	{
		return s.size() == 32 && std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
	}

	// The index of the entry with `id` (-1: none)
	template <class E>
	int IndexOfId(const std::vector<E>& entries, std::string_view id)
	{
		if (id.empty()) return -1;
		for (int i = 0; i < static_cast<int>(entries.size()); ++i)
			if (entries[i].id == id) return i;
		return -1;
	}

	// Whether `ancestor` is `id`'s parent, its parent's parent, ... (false for the same id)
	template <class E>
	bool IsAncestor(const std::vector<E>& entries, std::string_view ancestor, std::string_view id)
	{
		int i = IndexOfId(entries, id);
		for (std::size_t steps = 0; i >= 0 && steps <= entries.size(); ++steps) {
			const std::string& parent = entries[i].parent;
			if (parent.empty()) return false;
			if (parent == ancestor) return true;
			i = IndexOfId(entries, parent);
		}
		return false;
	}

	// Made consistent, as a file from an older editor or a hand edit may not be: entries without a valid or with a
	// repeated id get a new one, and a parent naming no entry, the entry itself or a cycle is cleared. True if anything
	// changed.
	template <class E>
	bool Repair(std::vector<E>& entries)
	{
		bool changed = false;
		std::set<std::string> seen;
		for (E& e : entries)
			if (!IsId(e.id) || !seen.insert(e.id).second) {
				e.id = NewId();
				seen.insert(e.id);
				changed = true;
			}
		for (E& e : entries)
			if (!e.parent.empty() && (e.parent == e.id || IndexOfId(entries, e.parent) < 0)) {
				e.parent.clear();
				changed = true;
			}
		for (E& e : entries)
			if (!e.parent.empty() && IsAncestor(entries, e.id, e.id)) {	// In a cycle: break it here
				e.parent.clear();
				changed = true;
			}
		return changed;
	}

	// Every entry under `id` (children, their children, ...), as indices
	template <class E>
	std::vector<int> Descendants(const std::vector<E>& entries, std::string_view id)
	{
		std::vector<int> out;
		for (int i = 0; i < static_cast<int>(entries.size()); ++i)
			if (IsAncestor(entries, id, entries[i].id)) out.push_back(i);
		return out;
	}

	// The entries depth first, children after their parent in file order; `depth` gets each one's level (0: top)
	template <class E>
	std::vector<int> TreeOrder(const std::vector<E>& entries, std::vector<int>* depth = nullptr)
	{
		std::unordered_map<std::string, std::vector<int>> children;
		std::vector<int> roots;
		for (int i = 0; i < static_cast<int>(entries.size()); ++i) {
			const std::string& parent = entries[i].parent;
			if (parent.empty() || IndexOfId(entries, parent) < 0)
				roots.push_back(i);
			else
				children[parent].push_back(i);
		}
		std::vector<int> order;
		if (depth) depth->clear();
		std::vector<std::pair<int, int>> stack;		// Entry, its depth
		for (auto r = roots.rbegin(); r != roots.rend(); ++r) stack.push_back({*r, 0});
		std::vector<char> done(entries.size(), 0);
		while (!stack.empty()) {
			const auto [i, d] = stack.back();
			stack.pop_back();
			if (done[i]) continue;		// Only a cycle could bring an entry twice
			done[i] = 1;
			order.push_back(i);
			if (depth) depth->push_back(d);
			if (const auto it = children.find(entries[i].id); it != children.end())
				for (auto c = it->second.rbegin(); c != it->second.rend(); ++c) stack.push_back({*c, d + 1});
		}
		return order;
	}
}
