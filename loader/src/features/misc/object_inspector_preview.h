#pragma once

#include "render/math.h"
#include "render/mesh.h"

#include <cstdint>
#include <string>
#include <vector>

namespace mirage::inspector
{
	inline constexpr std::uint32_t kSelectionColor = 0xFF49E6FF;

	struct PreviewAsset
	{
		std::string path;
		bool skeletal = false;
		bool operator==(const PreviewAsset&) const = default;
	};

	struct PreviewModel
	{
		std::vector<rmath::Vec3> positions;
		std::vector<std::uint32_t> indices;
		std::vector<rmesh::Vertex> edges;
		rmath::Vec3 center;
		float diameter = 0.f;
		std::string error;
	};

	// Worker thread. Takes only the cooked asset's path and returns owned geometry.
	PreviewModel LoadPreview(const PreviewAsset& asset);

	class PreviewCanvas
	{
	public:
		void Draw(const PreviewModel& model);
		void Reset();

	private:
		struct Point { float x, y, depth; };
		struct Face { std::uint32_t a, b, c, color; float depth; };
		float yaw_ = 0.65f, pitch_ = -0.35f, zoom_ = 1.f;
		float width_ = 0.f, height_ = 0.f;
		std::vector<Point> points_;
		std::vector<Face> faces_;
	};
}
