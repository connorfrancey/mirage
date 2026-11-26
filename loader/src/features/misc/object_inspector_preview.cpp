#include "features/misc/object_inspector_preview.h"

#include "core/tasks.h"
#include "paths.h"
#include "runtime/content/file_redirect.h"
#include "runtime/content/packages.h"

#include <UnrealLib/Assets/SkeletalMesh.hpp>
#include <UnrealLib/Assets/StaticMesh.hpp>
#include <UnrealLib/Linker/Linker.hpp>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <exception>

namespace mirage::inspector
{
	namespace
	{
		constexpr std::size_t kMaxVertices = 65536;
		constexpr std::size_t kMaxIndices = 3 * 12000;

		template<class Vertices, class Indices, class Position>
		bool CopyLod(PreviewModel& out, const Vertices& vertices, const Indices& indices, Position position)
		{
			if (vertices.empty() || vertices.size() > kMaxVertices || indices.empty() ||
				indices.size() > kMaxIndices || indices.size() % 3) return false;
			PreviewModel built;
			built.positions.resize(vertices.size());
			built.indices.reserve(indices.size());
			std::vector<bool> used(vertices.size());
			rmath::Vec3 lo{}, hi{};
			for (const auto i : indices) {
				if (i >= vertices.size()) return false;
				if (!used[i]) {
					const auto p = position(vertices[i]);
					if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) ||
						std::max({std::abs(p.x), std::abs(p.y), std::abs(p.z)}) >= 1e7f) return false;
					if (built.indices.empty()) lo = hi = p;
					lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
					hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
					built.positions[i] = p;
					used[i] = true;
				}
				built.indices.push_back(i);
			}
			built.center = (hi + lo) * 0.5f;
			built.diameter = rmath::Length(hi - lo);
			if (!std::isfinite(built.diameter) || built.diameter <= 1e-4f) return false;
			out = std::move(built);
			return true;
		}
	}

	PreviewModel LoadPreview(const PreviewAsset& asset)
	{
		using namespace UnrealLib;
		PreviewModel out;
		try {
			const auto dot = asset.path.find('.');
			if (dot == std::string::npos) {
				out.error = "This model has no cooked package path.";
				return out;
			}
			// A preview must never cause a new package redirect or wait for the engine's overlay builders.
			files::Bypass bypass;
			LoadOptions options;
			options.read_depends = false;
			options.limits.max_file_size = 160ull * 1024 * 1024;
			options.limits.max_decompressed_size = options.limits.max_file_size;
			Linker linker(options);
			linker.add_search_path(paths::Dir() / "models", false);
			linker.add_search_path(packages::CookedDir());
			if (tasks::Cancelled()) return out;
			const auto name = asset.path.substr(0, dot);
			const auto source = linker.find_package_file(name);
			const auto* package = linker.find_package(name);
			const auto entry = package ? package->find_export(asset.path.substr(dot + 1)) : std::nullopt;
			if (!entry) {
				out.error = "This model could not be found in its cooked package.";
				return out;
			}
			const ObjectRef ref{package, *entry};
			const auto vec = [](const auto& v) { return rmath::Vec3{v.x, v.y, v.z}; };
			if (asset.skeletal) {
				const auto mesh = Assets::read_skeletal_mesh(linker, ref);
				for (const auto& lod : mesh.lods)
					if (CopyLod(out, lod.vertices, lod.indices, [&](const auto& v) { return vec(v.position); })) break;
			} else {
				const auto mesh = Assets::read_static_mesh(linker, ref);
				for (const auto& lod : mesh.lods)
					if (CopyLod(out, lod.positions, lod.indices, vec)) break;
			if (!out.indices.empty() && !tasks::Cancelled() && source && !files::Redirects(*source)) {
					rmesh::MeshData lines;
					rmesh::Builder builder(lines);
					builder.SetStyle({kSelectionColor, false, true, kSelectionColor});
					builder.Mesh(out.positions, std::vector<int>(out.indices.begin(), out.indices.end()));
					out.edges = std::move(lines.lines);
				}
			}
			if (out.indices.empty()) out.error = "This model has no usable detail level within the preview budget.";
		} catch (const std::exception&) {
			out.error = "The cooked mesh could not be read.";
		}
		return out;
	}

	void PreviewCanvas::Reset()
	{
		yaw_ = 0.65f;
		pitch_ = -0.35f;
		zoom_ = 1.f;
		width_ = height_ = 0.f;
	}

	void PreviewCanvas::Draw(const PreviewModel& model)
	{
		const ImVec2 size = {std::max(1.f, ImGui::GetContentRegionAvail().x),
			std::max(160.f, ImGui::GetContentRegionAvail().y)};
		ImGui::InvisibleButton("##orbit", size);
		const auto top = ImGui::GetItemRectMin();
		const auto bottom = ImGui::GetItemRectMax();
		auto* draw = ImGui::GetWindowDrawList();
		draw->AddRectFilled(top, bottom, IM_COL32(18, 23, 31, 255));

		const auto& io = ImGui::GetIO();
		bool moved = width_ != size.x || height_ != size.y;
		if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
			yaw_ = std::remainder(yaw_ + io.MouseDelta.x * 0.01f, 2.f * rmath::kPi);
			pitch_ = std::clamp(pitch_ + io.MouseDelta.y * 0.01f, -1.55f, 1.55f);
			moved = moved || io.MouseDelta.x != 0.f || io.MouseDelta.y != 0.f;
		}
		if (ImGui::IsItemHovered() && io.MouseWheel != 0.f) {
			zoom_ = std::clamp(zoom_ * std::pow(1.15f, io.MouseWheel), 0.4f, 4.f);
			moved = true;
		}
		if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
			Reset();
			moved = true;
		}
		if (moved) {
			width_ = size.x;
			height_ = size.y;
			const auto rotation = rmath::RotationMatrix(static_cast<int>(pitch_ * (32768.f / rmath::kPi)),
				static_cast<int>(yaw_ * (32768.f / rmath::kPi)), 0);
			const float scale = std::min(width_, height_) * 0.87f * zoom_ / model.diameter;
			points_.resize(model.positions.size());
			for (std::size_t i = 0; i < model.positions.size(); ++i) {
				const auto p = rmath::TransformPoint(rotation, model.positions[i] - model.center);
				points_[i] = {p.y * scale, -p.z * scale, p.x};
			}
			faces_.clear();
			faces_.reserve(model.indices.size() / 3);
			for (std::size_t i = 0; i < model.indices.size(); i += 3) {
				const auto a = model.indices[i], b = model.indices[i + 1], c = model.indices[i + 2];
				const auto normal = rmath::Normalize(rmath::Cross(model.positions[b] - model.positions[a],
					model.positions[c] - model.positions[a]));
				const auto n = rmath::TransformPoint(rotation, normal);
				const float light = 0.32f + 0.68f * std::abs(rmath::Dot(n, {-0.78f, 0.31f, 0.54f}));
				const auto color = IM_COL32(static_cast<int>(145 * light), static_cast<int>(200 * light),
					static_cast<int>(229 * light), 255);
				faces_.push_back({a, b, c, color, (points_[a].depth + points_[b].depth + points_[c].depth) / 3.f});
			}
			std::sort(faces_.begin(), faces_.end(), [](const Face& a, const Face& b) { return a.depth > b.depth; });
		}
		const auto point = [&](std::uint32_t i) {
			return ImVec2{top.x + width_ * 0.5f + points_[i].x, top.y + height_ * 0.5f + points_[i].y};
		};
		draw->PushClipRect(top, bottom, true);
		const auto flags = draw->Flags;
		draw->Flags &= ~ImDrawListFlags_AntiAliasedFill;
		for (const auto& face : faces_) draw->AddTriangleFilled(point(face.a), point(face.b), point(face.c), face.color);
		draw->Flags = flags;
		draw->PopClipRect();
	}
}
