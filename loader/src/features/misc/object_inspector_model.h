#pragma once

#include "render/math.h"

#include <cstddef>
#include <cstdint>
#include <algorithm>
#include <cctype>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace mirage::inspector
{
	inline std::string Lower(std::string s)
	{
		std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return s;
	}

	inline bool Matches(std::string_view text, const std::string& lowerFilter)
	{
		return lowerFilter.empty() || Lower(std::string(text)).find(lowerFilter) != std::string::npos;
	}

	inline std::string EnumLabel(unsigned value, const std::vector<std::string>& names)
	{
		return value < names.size() ? names[value] : std::to_string(value);
	}
	inline bool FitsExtent(std::size_t capacity, std::size_t offset, std::size_t stride, std::size_t count)
	{
		return offset <= capacity && stride && count && count <= (capacity - offset) / stride;
	}

	struct OutlineBounds
	{
		rmath::Vec3 low, high;
		bool valid = false;

		void Include(rmath::Vec3 center, rmath::Vec3 half)
		{
			const auto sane = [](float x) { return std::isfinite(x) && std::abs(x) < 1e7f; };
			if (!sane(center.x) || !sane(center.y) || !sane(center.z) || !sane(half.x) || !sane(half.y) ||
				!sane(half.z) || std::min({half.x, half.y, half.z}) < 0.f || std::max({half.x, half.y, half.z}) == 0.f)
				return;
			const auto lo = center - half, hi = center + half;
			if (!valid) {
				low = lo;
				high = hi;
				valid = true;
				return;
			}
			low = {std::min(low.x, lo.x), std::min(low.y, lo.y), std::min(low.z, lo.z)};
			high = {std::max(high.x, hi.x), std::max(high.y, hi.y), std::max(high.z, hi.z)};
		}
	};

	inline bool EqualIdentity(std::uint32_t slot, std::int32_t index, std::int32_t number, std::uint32_t otherSlot,
		std::int32_t otherIndex, std::int32_t otherNumber)
	{
		return slot == otherSlot && index == otherIndex && number == otherNumber;
	}

	inline std::string Quote(std::string_view input)
	{
		std::string result = "\"";
		for (char c : input) {
			switch (c) {
			case '\\': result += "\\\\"; break;
			case '"': result += "\\\""; break;
			case '\n': result += "\\n"; break;
			case '\r': result += "\\r"; break;
			case '\t': result += "\\t"; break;
			default: result += c; break;
			}
		}
		return result + '"';
	}

	enum class Target { Named, Pawn, Controller, World };
	enum class Language { Lua, CSharp, Cpp };

	inline std::string LuaPath(std::string_view path)
	{
		std::string result;
		while (!path.empty()) {
			const auto end = path.find_first_of(".[");
			const auto part = path.substr(0, end);
			if (!part.empty()) result += '[' + Quote(part) + ']';
			if (end == std::string_view::npos) break;
			if (path[end] == '.') { path.remove_prefix(end + 1); continue; }
			const auto close = path.find(']', end);
			if (close == std::string_view::npos || close == end + 1) return {};
			std::uint64_t index = 0;
			for (const char digit : path.substr(end + 1, close - end - 1)) {
				if (digit < '0' || digit > '9' || index > std::numeric_limits<std::uint32_t>::max() / 10) return {};
				index = index * 10 + (digit - '0');
			}
			result += '[' + std::to_string(index + 1) + ']';
			path.remove_prefix(close + 1);
		}
		return result;
	}

	inline std::string Snippet(Target target, Language language, std::string_view fullName, std::string_view property,
		std::string_view cppType = "float", std::string_view actorClass = {}, std::string_view tag = {})
	{
		const auto index = static_cast<std::size_t>(target);
		const std::string name = Quote(fullName), path = Quote(property);
		const bool tagged = !actorClass.empty() && !tag.empty();
		const std::string cls = Quote(actorClass), actorTag = Quote(tag);
		if (language == Language::Lua) {
			const char* const globals[]{"", "mirage.pawn()", "mirage.controller()", "mirage.world()"};
			const std::string access = LuaPath(property);
			if (access.empty()) return {};
			const std::string find = tagged ? "(function() local hits = mirage.actors{class = " + cls + ", tag = " + actorTag +
				"}; if #hits == 1 then return hits[1] end end)()" : "mirage.find(" + name + ")";
			return "local object = " + (index ? std::string(globals[index]) : find) +
				"\nlocal value = object and object" + access;
		}
		if (language == Language::CSharp) {
			const char* const globals[]{"", "GameObject.Player", "GameObject.Controller", "GameObject.World"};
			const std::string find = tagged ? "GameObject.FindActor(" + cls + ", " + actorTag + ")" : "GameObject.Find(" + name + ")";
			return "var obj = " + (index ? std::string(globals[index]) : find) +
				";\nvar value = obj.Get(" + path + ");";
		}
		const char* const globals[]{"", "mirage::Object::Pawn()", "mirage::Object::Controller()", "mirage::Object::World()"};
		const std::string find = tagged ? "[] { MirageActorQuery q{}; q.size = sizeof q; q.class_name = " + cls +
			"; q.tag = " + actorTag + "; MirageObject* match = nullptr; return mirage::Object(mirage::Api().actors_query(&q, &match, 1) == 1 ? match : nullptr); }()" :
			"mirage::Object::Find(" + name + ")";
		return "auto object = " + (index ? std::string(globals[index]) : find) +
			";\nauto value = object.Get<" + std::string(cppType) + ">(" + path + ");";
	}
}
