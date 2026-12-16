// A converted model built into a package holding one StaticMesh (model_files.h)
#include "runtime/content/model_files.h"

#include "runtime/content/texture_files.h"

#include <UnrealLib/Assets/SkeletalMesh.hpp>
#include <UnrealLib/Assets/StaticMesh.hpp>
#include <UnrealLib/Linker/Linker.hpp>
#include <UnrealLib/Linker/ReflectionSchema.hpp>
#include <UnrealLib/Objects/ObjectHeader.hpp>
#include <UnrealLib/Package/Package.hpp>
#include <UnrealLib/Properties/PropertyTag.hpp>
#include <UnrealLib/Properties/PropertyValue.hpp>
#include <UnrealLib/Serialization/BinaryWriter.hpp>
#include <UnrealLib/Writer/PackageWriter.hpp>

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <fstream>
#include <map>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <variant>

namespace mirage::models
{
    namespace
    {
        using namespace UnrealLib;
        using namespace UnrealLib::Assets;

        constexpr std::uint64_t kMeshFlags = 0x000F000400000000ull; // As the game's StaticMesh exports store them
        constexpr std::uint64_t kBodyFlags = 0x0007000000000000ull; // ... and their RB_BodySetup subobjects
        constexpr std::uint32_t kPackageFlags = 0x00000009u; // AllowDownload | Cooked
        constexpr std::size_t kMaxChunkBones = 75; // The GPU skin shader's bone matrices
        constexpr std::size_t kMaxVertices = 32767; // Twice that (the shadow copies) in 16-bit indices

        std::uint32_t Pack(float x, float y, float z, std::uint8_t w)
        {
            const auto c = [](float f)
            {
                return static_cast<std::uint32_t>(std::lround((std::clamp(f, -1.0f, 1.0f) + 1.0f) * 127.5f));
            };
            return c(x) | (c(y) << 8) | (c(z) << 16) | (static_cast<std::uint32_t>(w) << 24);
        }

        // An import of `path` ("Package.Group.Name", class `cls` of `clsPackage`), its outers as Package imports
        ObjectIndex ImportPath(PackageModel& model, const std::string& path, const std::string& clsPackage,
                               const std::string& cls)
        {
            ObjectIndex outer{};
            std::size_t start = 0;
            for (;;)
            {
                const std::size_t dot = path.find('.', start);
                const std::string part = path.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
                const bool last = dot == std::string::npos;
                const std::string kind = last ? cls : "Package";
                const std::string kindPackage = last ? clsPackage : "Core";
                if (const auto found = model.find_import(kind, outer, part)) outer = *found;
                else outer = model.add_import(kindPackage, kind, outer, part);
                if (last) return outer;
                start = dot + 1;
            }
        }

        // The class ("Material", "MaterialInstanceConstant") of a game material, empty if there's none at `path`
        std::string MaterialClass(Linker& linker, const std::string& path)
        {
            const std::size_t dot = path.find('.');
            if (dot == std::string::npos) return {};
            try
            {
                const Package* p = linker.find_package(path.substr(0, dot));
                if (!p) return {};
                const auto e = p->find_export(path.substr(dot + 1));
                if (!e) return {};
                const std::string cls = p->class_name(*e);
                return cls.find("Material") != std::string::npos ? cls : std::string{};
            } catch (const std::exception&)
            {
                return {};
            }
        }

        // The mesh's farthest vertex along each of the 26 directions (x, y, z each -1, 0 or +1, not all 0), each place once
        std::vector<Vec3> HullPoints(const StaticMesh& mesh)
        {
            const StaticMeshLod& lod = mesh.lods.front();
            const std::size_t n = std::min(lod.positions.size(), static_cast<std::size_t>(lod.num_vertices));
            // Not the shadow copies
            std::vector<std::size_t> picked;
            for (int d = 0; d < 27; ++d)
            {
                const float dx = static_cast<float>(d % 3 - 1), dy = static_cast<float>(d / 3 % 3 - 1), dz = static_cast
                        <float>(d / 9 - 1);
                if (dx == 0 && dy == 0 && dz == 0) continue;
                std::size_t best = 0;
                float reach = -FLT_MAX;
                for (std::size_t i = 0; i < n; ++i)
                {
                    const Vec3& p = lod.positions[i];
                    const float along = p.x * dx + p.y * dy + p.z * dz;
                    if (along > reach) reach = along, best = i;
                }
                picked.push_back(best);
            }
            std::vector<Vec3> points; // Each place once (split vertices share places)
            for (const std::size_t i: picked)
            {
                const Vec3& p = lod.positions[i];
                if (std::none_of(points.begin(), points.end(), [&](const Vec3& q)
                {
                    return q.x == p.x && q.y == p.y && q.z == p.z;
                }))
                    points.push_back(p);
            }
            return points;
        }

        // The mesh's rigid body, a subobject of it as the game's are (BodyGeometry; the native data holds no cooked copy,
        // like the game's own: an empty PreCachedPhysData). The export's data, header to native data.
        std::vector<std::byte> BodySetupData(PackageModel& model, Linker& linker, const StaticMesh& mesh,
                                             const FName& none,
                                             std::int32_t netIndex)
        {
            BinaryWriter w(model.summary.context());
            ObjectHeader header;
            header.net_index = netIndex;
            ObjectHeaderInput input;
            input.object_flags = kBodyFlags;
            write_object_header(w, header, input);
            write_properties(w, {BodyGeometry(model, linker, mesh)}, none);
            w.write_i32(0); // PreCachedPhysData: none
            return w.take();
        }

        Property BoolProperty(PackageModel& model, const char* name, bool value)
        {
            Property p;
            p.name = name;
            p.value.value = value;
            PropertyTag tag;
            tag.name = model.make_name(name);
            tag.type_name = model.make_name("BoolProperty");
            tag.type = PropertyType::Bool;
            tag.bool_value = value;
            p.tag = tag;
            return p;
        }

        // The shadow volume's edges: each pair of vertices once, with the triangle on each side (-1: an open edge)
        std::vector<std::byte> Edges(const std::vector<std::uint16_t>& indices)
        {
            struct Edge
            {
                std::int32_t v[2];
                std::int32_t f[2];
            };
            std::vector<Edge> edges;
            std::map<std::pair<int, int>, std::size_t> open; // (from, to) -> the edge waiting for its reverse
            for (std::size_t t = 0; t < indices.size() / 3; ++t)
                for (int k = 0; k < 3; ++k)
                {
                    const int a = indices[t * 3 + k], b = indices[t * 3 + (k + 1) % 3];
                    if (const auto it = open.find({b, a}); it != open.end() && edges[it->second].f[1] < 0)
                    {
                        edges[it->second].f[1] = static_cast<std::int32_t>(t);
                        open.erase(it);
                        continue;
                    }
                    open[{a, b}] = edges.size();
                    edges.push_back({{a, b}, {static_cast<std::int32_t>(t), -1}});
                }
            std::vector<std::byte> out(edges.size() * sizeof(Edge));
            std::memcpy(out.data(), edges.data(), out.size());
            return out;
        }

        StaticMesh Mesh(const MeshData& data, const std::string& name, const MaterialFor& material)
        {
            const std::size_t n = data.vertices.size();
            StaticMesh mesh;
            mesh.name = name;
            mesh.internal_version = 16;
            mesh.trailing_float = 0.0f;
            StaticMeshLod lod;
            lod.num_vertices = static_cast<std::int32_t>(n);
            lod.num_uv_sets = 2; // The texture's and the light map's (LightMapCoordinateIndex 1): the same here
            lod.full_precision_uvs = true;
            lod.uvs.assign(2, std::vector<Vec2>(n * 2));
            for (int copy = 0; copy < 2; ++copy) // The vertices, then their shadow-volume copies
                for (std::size_t i = 0; i < n; ++i)
                {
                    const MeshVertex& v = data.vertices[i];
                    lod.positions.push_back({v.position[0], v.position[1], v.position[2]});
                    lod.packed_tangents.push_back(Pack(v.tangent[0], v.tangent[1], v.tangent[2], 128));
                    lod.packed_normals.push_back(
                        Pack(v.normal[0], v.normal[1], v.normal[2], v.tangent[3] < 0 ? 0 : 255));
                    lod.colors.push_back(Color{255, 255, 255, 255});
                    lod.shadow_extrusion.push_back(static_cast<float>(copy));
                    for (auto& set: lod.uvs) set[copy * n + i] = {v.uv[0], v.uv[1]};
                }
            for (const std::uint32_t i: data.indices) lod.indices.push_back(static_cast<std::uint16_t>(i));
            lod.edges = Edges(lod.indices);
            lod.num_edges = static_cast<std::int32_t>(lod.edges.size() / 16);
            lod.shadow_triangle_double_sided.assign(data.indices.size() / 3, 0);

            std::vector<MeshSection> sections = data.sections;
            if (sections.empty()) sections.push_back({0, static_cast<std::uint32_t>(data.indices.size() / 3), ""});
            for (std::size_t s = 0; s < sections.size(); ++s)
            {
                const MeshSection& in = sections[s];
                StaticMeshSection out;
                out.material = material(s, in.material);
                out.enable_collision = out.old_enable_collision = out.enable_shadow_casting = true;
                out.first_index = static_cast<std::int32_t>(in.firstIndex);
                out.num_triangles = static_cast<std::int32_t>(in.triangles);
                std::uint32_t lo = UINT32_MAX, hi = 0;
                for (std::uint32_t i = in.firstIndex; i < in.firstIndex + in.triangles * 3; ++i)
                {
                    lo = std::min(lo, data.indices[i]);
                    hi = std::max(hi, data.indices[i]);
                }
                out.min_vertex = in.triangles ? static_cast<std::int32_t>(lo) : 0;
                out.max_vertex = in.triangles ? static_cast<std::int32_t>(hi) : 0;
                out.material_index = static_cast<std::int32_t>(s);
                if (in.triangles) out.fragments.push_back({out.first_index, out.num_triangles});
                lod.sections.push_back(out);
            }

            Vec3 lo{FLT_MAX, FLT_MAX, FLT_MAX}, hi{-FLT_MAX, -FLT_MAX, -FLT_MAX};
            for (std::size_t i = 0; i < n; ++i)
            {
                const Vec3& p = lod.positions[i];
                lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
                hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
            }
            mesh.bounds.origin = {(lo.x + hi.x) / 2, (lo.y + hi.y) / 2, (lo.z + hi.z) / 2};
            mesh.bounds.box_extent = {(hi.x - lo.x) / 2, (hi.y - lo.y) / 2, (hi.z - lo.z) / 2};
            float radius = 0;
            for (std::size_t i = 0; i < n; ++i)
            {
                const Vec3& p = lod.positions[i];
                const float dx = p.x - mesh.bounds.origin.x, dy = p.y - mesh.bounds.origin.y, dz =
                        p.z - mesh.bounds.origin.z;
                radius = std::max(radius, std::sqrt(dx * dx + dy * dy + dz * dz));
            }
            mesh.bounds.sphere_radius = radius;
            mesh.lods.push_back(std::move(lod));
            build_kdop(mesh);
            return mesh;
        }
    }

    Property BodyGeometry(PackageModel& model, Linker& linker, const StaticMesh& mesh)
    {
        ReflectionSchema schema(linker);
        for (const char* name: {"Core", "Engine"})
            if (const Package* p = linker.find_package(name)) schema.add_package(*p);
        const auto type = schema.find_property("RB_BodySetup", "AggGeom");
        if (!type) throw std::runtime_error("RB_BodySetup.AggGeom isn't in the game's Engine package");
        const std::vector<Vec3> hull = HullPoints(mesh);
        std::string corners;
        for (std::size_t i = 0; i < hull.size(); ++i)
        {
            char v[128];
            std::snprintf(v, sizeof v, "%s(X=%.6f,Y=%.6f,Z=%.6f)", i ? "," : "", hull[i].x, hull[i].y, hull[i].z);
            corners += v;
        }
        PropertyParseOptions options;
        options.make_name = [&](std::string_view s) { return model.make_name(s); };
        options.resolve_object = [](std::string_view) -> std::optional<ObjectIndex> { return std::nullopt; };
        options.schema = &schema;
        Property geometry;
        geometry.name = "AggGeom";
        geometry.value = parse_property_value("(ConvexElems=((VertexData=(" + corners + "))))", *type, options);
        geometry.tag = make_property_tag("AggGeom", 0, *type, options.make_name);
        return geometry;
    }

    UnrealLib::Assets::StaticMesh MakeStaticMesh(const MeshData& data, const std::string& name,
                                                 const MaterialFor& material)
    {
        if (data.vertices.empty() || data.indices.empty()) throw std::runtime_error("the model has no triangles");
        if (data.vertices.size() > kMaxVertices)
            throw std::runtime_error(
                "the model has " + std::to_string(data.vertices.size()) + " vertices; a game mesh holds at most " +
                std::to_string(kMaxVertices) + " (split it)");
        return Mesh(data, name, material);
    }

    UnrealLib::Assets::SkeletalMesh MakeSkeletalMesh(const MeshData& data,
                                                     const UnrealLib::Assets::SkeletalMesh& original,
                                                     const UnrealLib::AssetRules& rules)
    {
        using namespace UnrealLib::Assets;
        if (data.vertices.empty() || data.indices.empty()) throw std::runtime_error("the model has no triangles");
        if (data.bones.empty()) throw std::runtime_error(
            "the model has no bones: a skeletal mesh is replaced by a skinned model");
        if (original.skeleton.empty() || original.skeleton.size() > 255) throw std::runtime_error(
            "the original's skeleton isn't one the game draws");
        const std::size_t uvSets = static_cast<std::size_t>(std::max(1, int{rules.skeletal_chunk_uv_sets}));

        // The model's bones are the original's, by name (any case)
        const auto same = [](const std::string& x, const std::string& y)
        {
            return x.size() == y.size() && std::equal(x.begin(), x.end(), y.begin(), [](char p, char q)
            {
                return std::tolower(static_cast<unsigned char>(p)) == std::tolower(static_cast<unsigned char>(q));
            });
        };
        std::vector<std::int16_t> boneOf(data.bones.size(), -1);
        for (std::size_t b = 0; b < data.bones.size(); ++b)
            for (std::size_t k = 0; k < original.skeleton.size(); ++k)
                if (same(original.skeleton[k].name, data.bones[b])) boneOf[b] = static_cast<std::int16_t>(k);

        struct Influence
        {
            std::int16_t bone = 0;
            std::uint8_t weight = 0;
        };
        // A vertex's influences: weights to 255 in all (the largest takes what rounding leaves), strongest first
        const auto influences = [&](std::size_t v)
        {
            const MeshSkin& s = data.skin[v];
            float sum = 0;
            for (const float w: s.weight) sum += std::max(w, 0.f);
            std::vector<std::pair<float, std::int16_t> > in;
            for (int k = 0; k < 4; ++k)
            {
                if (!(s.weight[k] > 0.f)) continue;
                if (boneOf[s.bone[k]] < 0)
                    throw std::runtime_error(
                        "bone '" + data.bones[s.bone[k]] + "' isn't one of the original's (" + original.name + ")");
                in.emplace_back(s.weight[k] / sum, boneOf[s.bone[k]]);
            }
            if (in.empty()) throw std::runtime_error("vertex " + std::to_string(v) + " has no bone");
            std::sort(in.begin(), in.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
            std::vector<Influence> out;
            int total = 0;
            for (const auto& [w, bone]: in)
            {
                const int q = static_cast<int>(std::lround(w * 255.f));
                if (q > 0) out.push_back({bone, static_cast<std::uint8_t>(q)});
                total += q;
            }
            if (out.empty()) out.push_back({in.front().second, 0});
            out.front().weight = static_cast<std::uint8_t>(out.front().weight + 255 - total);
            return out;
        };

        SkeletalMesh mesh = original;
        mesh.per_poly_collision.clear(); // Per-bone collision of the original's triangles
        SkeletalLod lod;
        lod.num_uv_sets = 1;
        lod.full_precision_uvs = false;

        std::vector<MeshSection> sections = data.sections;
        if (sections.empty()) sections.push_back({0, static_cast<std::uint32_t>(data.indices.size() / 3), ""});
        const std::size_t originalSections = original.lods.empty() ? 0 : original.lods.front().sections.size();
        for (std::size_t s = 0; s < sections.size(); ++s)
        {
            const MeshSection& in = sections[s];
            // The section's vertices (its own copies: a chunk's vertices are a range), rigid ones first
            std::map<std::uint32_t, std::uint32_t> newIndex;
            std::vector<std::uint32_t> order;
            for (std::uint32_t i = in.firstIndex; i < in.firstIndex + in.triangles * 3; ++i)
                if (newIndex.emplace(data.indices[i], 0).second) order.push_back(data.indices[i]);
            std::vector<std::vector<Influence> > skin(order.size());
            for (std::size_t k = 0; k < order.size(); ++k) skin[k] = influences(order[k]);
            std::vector<std::size_t> sorted(order.size());
            for (std::size_t k = 0; k < sorted.size(); ++k) sorted[k] = k;
            std::stable_partition(sorted.begin(), sorted.end(), [&](std::size_t k) { return skin[k].size() == 1; });

            SkeletalChunk chunk;
            chunk.first_vertex = static_cast<std::int32_t>(lod.vertices.size());
            for (const std::size_t k: sorted)
            {
                const MeshVertex& v = data.vertices[order[k]];
                newIndex[order[k]] = static_cast<std::uint32_t>(lod.vertices.size());
                for (const Influence& f: skin[k])
                    if (std::find(chunk.bone_map.begin(), chunk.bone_map.end(), f.bone) == chunk.bone_map.end()) chunk.
                            bone_map.push_back(f.bone);
                chunk.max_influences = std::max(chunk.max_influences, static_cast<std::int32_t>(skin[k].size()));
                (skin[k].size() == 1 ? chunk.rigid_vertices : chunk.soft_vertices)++;

                SkinnedVertex out;
                out.position = {v.position[0], v.position[1], v.position[2]};
                out.packed_tangent = Pack(v.tangent[0], v.tangent[1], v.tangent[2], 128);
                out.packed_normal = Pack(v.normal[0], v.normal[1], v.normal[2], v.tangent[3] < 0 ? 0 : 255);
                out.uv[0] = {v.uv[0], v.uv[1]};
                for (std::size_t f = 0; f < 4; ++f)
                {
                    out.bones[f] = skin[k][std::min(f, skin[k].size() - 1)].bone; // Unused: the first's bone, weight 0
                    out.weights[f] = f < skin[k].size() ? skin[k][f].weight : 0;
                }
                lod.vertices.push_back(out);
            }
            if (chunk.bone_map.size() > kMaxChunkBones)
                throw std::runtime_error(
                    "a section uses " + std::to_string(chunk.bone_map.size()) + " bones; the game skins at most " +
                    std::to_string(kMaxChunkBones) + " a section (split it)");

            // The chunk's CPU copies (the game skins some meshes on the CPU from them, the first-person arms among them):
            // position, tangents X, Y (the binormal) and Z, the UV sets, then the bone (rigid) or 4 bones and 4 weights
            BinaryWriter rigid, soft;
            for (std::size_t n = 0; n < sorted.size(); ++n)
            {
                const MeshVertex& v = data.vertices[order[sorted[n]]];
                const SkinnedVertex& g = lod.vertices[static_cast<std::size_t>(chunk.first_vertex) + n];
                const bool isRigid = skin[sorted[n]].size() == 1;
                BinaryWriter& w = isRigid ? rigid : soft;
                for (const float c: v.position) w.write_f32(c);
                const float sign = v.tangent[3] < 0 ? -1.f : 1.f;
                const float* t = v.tangent;
                const float* z = v.normal;
                const float y[3] = {
                    sign * (z[1] * t[2] - z[2] * t[1]), sign * (z[2] * t[0] - z[0] * t[2]),
                    sign * (z[0] * t[1] - z[1] * t[0])
                };
                w.write_u32(g.packed_tangent);
                w.write_u32(Pack(y[0], y[1], y[2], 128));
                w.write_u32(g.packed_normal);
                for (std::size_t u = 0; u < uvSets; ++u)
                {
                    w.write_f32(v.uv[0]);
                    w.write_f32(v.uv[1]);
                }
                const auto local = [&](std::int16_t bone)
                {
                    return static_cast<std::uint8_t>(
                        std::find(chunk.bone_map.begin(), chunk.bone_map.end(), bone) - chunk.bone_map.begin());
                };
                if (isRigid) w.write_u8(local(g.bones[0]));
                else
                {
                    for (const std::int16_t b: g.bones) w.write_u8(local(b));
                    for (const std::uint8_t wt: g.weights) w.write_u8(wt);
                }
            }
            chunk.stored_rigid_vertices = static_cast<std::size_t>(chunk.rigid_vertices);
            chunk.stored_soft_vertices = static_cast<std::size_t>(chunk.soft_vertices);
            chunk.stored_rigid_bytes = rigid.take();
            chunk.stored_soft_bytes = soft.take();

            SkeletalSection section;
            section.material_index = originalSections
                                         ? original.lods.front().sections[std::min(s, originalSections - 1)].
                                         material_index
                                         : 0;
            section.chunk_index = static_cast<std::int16_t>(lod.chunks.size());
            section.first_index = static_cast<std::int32_t>(lod.indices.size());
            section.num_triangles = static_cast<std::int32_t>(in.triangles);
            for (std::uint32_t i = in.firstIndex; i < in.firstIndex + in.triangles * 3; ++i) lod.indices.push_back(
                newIndex[data.indices[i]]);
            for (const std::int16_t b: chunk.bone_map)
                if (std::find(lod.active_bones.begin(), lod.active_bones.end(), b) == lod.active_bones.end()) lod.
                        active_bones.push_back(b);
            lod.sections.push_back(section);
            lod.chunks.push_back(std::move(chunk));
        }
        const std::size_t n = lod.vertices.size();
        if (n > 65535) throw std::runtime_error(
            "the model has " + std::to_string(n) + " vertices; a skeletal mesh holds at most 65535 (split it)");

        // As the game's: the shadow indices a copy of the indices, every triangle double-sided for shadows, the edges, every
        // bone required, the source point index of each vertex (itself)
        std::vector<std::uint16_t> indices16(lod.indices.begin(), lod.indices.end());
        lod.shadow_indices = indices16;
        lod.shadow_triangle_double_sided.assign(lod.indices.size() / 3, 1);
        lod.edges = Edges(indices16);
        lod.num_edges = static_cast<std::int32_t>(lod.edges.size() / 16);
        for (std::size_t b = 0; b < original.skeleton.size(); ++b) lod.required_bones.push_back(
            static_cast<std::uint8_t>(b));
        lod.num_vertices = static_cast<std::int32_t>(n);
        lod.raw_point_indices.element_count = static_cast<std::int32_t>(n);
        BinaryWriter points;
        for (std::size_t i = 0; i < n; ++i) points.write_u16(static_cast<std::uint16_t>(i));
        lod.raw_point_index_bytes = points.take();

        Vec3 lo{FLT_MAX, FLT_MAX, FLT_MAX}, hi{-FLT_MAX, -FLT_MAX, -FLT_MAX};
        for (const SkinnedVertex& v: lod.vertices)
        {
            lo = {std::min(lo.x, v.position.x), std::min(lo.y, v.position.y), std::min(lo.z, v.position.z)};
            hi = {std::max(hi.x, v.position.x), std::max(hi.y, v.position.y), std::max(hi.z, v.position.z)};
        }
        mesh.bounds.origin = {(lo.x + hi.x) / 2, (lo.y + hi.y) / 2, (lo.z + hi.z) / 2};
        mesh.bounds.box_extent = {(hi.x - lo.x) / 2, (hi.y - lo.y) / 2, (hi.z - lo.z) / 2};
        float radius = 0;
        for (const SkinnedVertex& v: lod.vertices)
        {
            const float dx = v.position.x - mesh.bounds.origin.x, dy = v.position.y - mesh.bounds.origin.y, dz =
                    v.position.z - mesh.bounds.origin.z;
            radius = std::max(radius, std::sqrt(dx * dx + dy * dy + dz * dz));
        }
        mesh.bounds.sphere_radius = radius;
        // The model at every level of detail the original has (its LODInfo stays, one entry a level)
        mesh.lods.assign(std::max<std::size_t>(1, original.lods.size()), lod);
        return mesh;
    }

    namespace
    {
        // The model's own materials: each section the file gives no game material but textures of its own, as a
        // MaterialInstanceConstant of a lit game material (kTexturedParent) with them as its diffuse, normal and specular
        // maps; the textures and instances are exports of `model` named after the mesh. Write appends each texture's
        // native data (its mips inline, so at the export's package offset) once the package's layout is known.
        class OwnMaterials
        {
        public:
            OwnMaterials(PackageModel& model, Linker& linker, ReflectionSchema& schema, FName none)
                : model_(model), linker_(linker), schema_(schema), none_(none)
            {
                options_.make_name = [this](std::string_view text) { return model_.make_name(text); };
                options_.resolve_object = [this](std::string_view text) -> std::optional<ObjectIndex>
                {
                    const auto it = refs_.find(text);
                    return it == refs_.end() ? std::nullopt : std::optional<ObjectIndex>(it->second);
                };
                options_.schema = &schema_;
            }

            // A cooked export's bytes: its header and `properties`
            std::vector<std::byte> ExportData(const std::vector<Property>& properties) const
            {
                BinaryWriter w(model_.summary.context());
                ObjectHeader header;
                header.net_index = 0; // Cooked packages: the export's index
                ObjectHeaderInput input;
                input.object_flags = kMeshFlags;
                write_object_header(w, header, input);
                write_properties(w, properties, none_);
                return w.take();
            }

            // Section -> its material instance, for each of `data`'s sections with textures and no game material
            std::map<std::size_t, ObjectIndex> Add(const MeshData& data, const std::string& meshName)
            {
                std::map<std::size_t, ObjectIndex> textured;
                for (std::size_t s = 0; s < data.sections.size(); ++s)
                {
                    const MeshSection& section = data.sections[s];
                    if ((section.image.empty() && section.normal.empty() && section.specular.empty() && section.
                         roughness.empty()) || !MaterialClass(linker_, section.material).empty()) continue;
                    if (MaterialClass(linker_, kTexturedParent).empty())
                        throw std::runtime_error(
                            std::string("the game material textured models use, ") + kTexturedParent +
                            ", wasn't found");
                    const std::string suffix = "_" + std::to_string(s);
                    std::string values;
                    const auto value = [&](const char* parameter, const std::string& texture)
                    {
                        values += std::string(values.empty() ? "" : ",") + "(ParameterName=\"" + parameter +
                                "\",ParameterValue=" + texture + ")";
                    };
                    try
                    {
                        using textures::Pixels;
                        if (!section.image.empty()) value(kTexturedParameter,
                                                          AddTexture(section.image, meshName + "_Texture" + suffix,
                                                                     Pixels::AsStored));
                        if (!section.normal.empty()) value(kNormalParameter,
                                                           AddTexture(section.normal, meshName + "_Normal" + suffix,
                                                                      Pixels::FlipGreen));
                        if (!section.specular.empty()) value(kSpecularParameter,
                                                             AddTexture(section.specular,
                                                                        meshName + "_Specular" + suffix,
                                                                        Pixels::AsStored));
                        else if (!section.roughness.empty())
                            value(kSpecularParameter,
                                  AddTexture(section.roughness, meshName + "_Specular" + suffix, Pixels::Gloss));
                    } catch (const std::exception& ex)
                    {
                        throw std::runtime_error(
                            "material " + std::to_string(s) + " ('" + section.material + "')'s texture: " + ex.what());
                    }
                    ExportEntry mic;
                    mic.class_index = ImportPath(model_, "Engine.MaterialInstanceConstant", "Core", "Class");
                    mic.object_name = model_.make_name(meshName + "_Material" + suffix);
                    mic.object_flags = kMeshFlags;
                    const ObjectIndex material = model_.add_export(std::move(mic), {});
                    const std::string parentText = std::string("Material'") + kTexturedParent + "'";
                    refs_[parentText] = ImportPath(model_, kTexturedParent, "Engine", "Material");
                    model_.export_data[material.export_index()] =
                            ExportData({
                                Make("MaterialInstanceConstant", "Parent", parentText),
                                Make("MaterialInstanceConstant", "TextureParameterValues", "(" + values + ")")
                            });
                    textured[s] = material;
                }
                return textured;
            }

            // Each texture's native data after its properties; `bases` holds each export's package offset
            void Write(const SerializationContext& ctx, const std::vector<std::uint64_t>& bases)
            {
                for (const Texture& t: textures_)
                {
                    auto& texData = model_.export_data[t.index.export_index()];
                    texData.resize(t.header);
                    const std::vector<std::byte> native = textures::TextureData(
                        ctx, t.encoded, bases[t.index.export_index()] + t.header);
                    texData.insert(texData.end(), native.begin(), native.end());
                }
            }

            // A texture export of image `file` (its bytes) named `name`, its colours as stored: the object text naming it
            std::string AddImage(const std::string& file, const std::string& name)
            {
                return AddTexture(file, name, textures::Pixels::AsStored);
            }

        private:
            struct Texture
            {
                ObjectIndex index;
                textures::Encoded encoded;
                std::size_t header = 0; // The export's bytes before its native data
            };

            Property Make(const char* owner, const char* name, const std::string& text, std::int32_t index = 0)
            {
                const auto type = schema_.find_property(owner, name);
                if (!type) throw std::runtime_error(
                    std::string(owner) + "." + name + " isn't in the game's Engine package");
                Property p;
                p.name = name;
                p.array_index = index;
                p.value = parse_property_value(text, *type, options_);
                p.tag = make_property_tag(name, index, *type, options_.make_name);
                return p;
            }

            // A texture export of `file` (the model's bytes) named `name`; a normal map is stored as the game's are
            // (DXT1, not sRGB, TC_Normalmap, unpacked from [0, 1] to [-1, 1])
            std::string AddTexture(const std::string& file, const std::string& name, textures::Pixels pixels)
            {
                const bool normal = pixels == textures::Pixels::FlipGreen;
                Texture t;
                const auto* bytes = reinterpret_cast<const std::byte *>(file.data());
                t.encoded = textures::EncodeImage(std::vector<std::byte>(bytes, bytes + file.size()),
                                                  file.compare(0, 4, "DDS ") == 0,
                                                  PixelFormat::DXT1, pixels);
                ExportEntry tex;
                tex.class_index = ImportPath(model_, "Engine.Texture2D", "Core", "Class");
                tex.object_name = model_.make_name(name);
                tex.object_flags = kMeshFlags;
                t.index = model_.add_export(std::move(tex), {});
                const textures::Mip& top = t.encoded.mips.front();
                std::vector<Property> properties = {
                    Make("Texture2D", "SizeX", std::to_string(top.width)),
                    Make("Texture2D", "SizeY", std::to_string(top.height)),
                    Make("Texture2D", "Format", std::string(to_string(t.encoded.format))),
                    Make("Texture2D", "MipTailBaseIdx", std::to_string(t.encoded.mips.size() - 1)),
                    Make("Texture2D", "NeverStream", "True")
                };
                if (normal)
                {
                    properties.push_back(Make("Texture2D", "SRGB", "False"));
                    for (std::int32_t i = 0; i < 3; ++i) properties.push_back(
                        Make("Texture2D", "UnpackMin", "-1.0", i));
                    properties.push_back(Make("Texture2D", "CompressionSettings", "TC_Normalmap"));
                    properties.push_back(Make("Texture2D", "LODGroup", "TEXTUREGROUP_WorldNormalMap"));
                }
                model_.export_data[t.index.export_index()] = ExportData(properties);
                t.header = model_.export_data[t.index.export_index()].size();
                refs_["Texture2D'" + name + "'"] = t.index;
                textures_.push_back(std::move(t));
                return "Texture2D'" + name + "'";
            }

            PackageModel& model_;
            Linker& linker_;
            ReflectionSchema& schema_;
            FName none_;
            PropertyParseOptions options_;
            std::map<std::string, ObjectIndex, std::less<> > refs_; // The object texts the properties name
            std::vector<Texture> textures_;
        };
    }
    namespace
    {
        // A new package named `packageName`, its summary the game's Engine package's
        PackageModel NewPackage(const Package& engine, const std::string& packageName)
        {
            PackageModel model;
            model.name = packageName;
            model.summary = engine.summary();
            model.summary.package_flags = kPackageFlags;
            model.summary.name_count = 0;
            model.summary.export_count = 0;
            model.summary.import_count = 0;
            model.summary.generations = {GenerationInfo{}};
            const std::size_t h = std::hash<std::string>{}(packageName);
            model.summary.guid = Guid{
                static_cast<std::uint32_t>(h), static_cast<std::uint32_t>(h >> 16) ^ 0x4D697261u,
                static_cast<std::uint32_t>(packageName.size()) * 2654435761u, 0x6853654Du
            };
            return model;
        }

        // `bytes` to `out` through a temporary file, so a reader never sees half a package. "" or the error.
        std::string WriteFile(const std::vector<std::byte>& bytes, const std::filesystem::path& out)
        {
            std::error_code ec;
            std::filesystem::create_directories(out.parent_path(), ec);
            const std::filesystem::path temp = out.string() + ".tmp";
            {
                std::ofstream file(temp, std::ios::binary);
                file.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
                if (!file) return "can't write " + temp.string();
            }
            std::filesystem::rename(temp, out, ec);
            return ec ? "can't write " + out.string() + ": " + ec.message() : std::string();
        }

        // Each export's package offset (`bases`), found by writing the package: inline bulk data stores its own offset,
        // so `fill` writes the exports' data for the offsets known so far, twice. The package's bytes.
        std::vector<std::byte> Layout(PackageModel& model, const std::string& packageName,
                                      const std::function<void(const std::vector<std::uint64_t>&)>& fill)
        {
            std::vector<std::byte> bytes;
            std::vector<std::uint64_t> bases(model.exports.size(), 0);
            for (int pass = 0; pass < 2; ++pass)
            {
                fill(bases);
                bytes = write_package(model);
                Package check;
                check.load_from_memory(std::vector<std::byte>(bytes), packageName);
                for (std::size_t i = 0; i < bases.size(); ++i)
                    bases[i] = static_cast<std::uint64_t>(check.exports()[i].serial_offset);
            }
            return bytes;
        }
    }

    bool BuildPackage(UnrealLib::Linker& linker, const MeshData& data, const std::string& meshName,
                      const std::filesystem::path& out,
                      std::string* error, const std::string& defaultMaterial)
    {
        const auto fail = [&](const std::string& why)
        {
            if (error) *error = why;
            return false;
        };
        try
        {
            const Package* engine = linker.find_package("Engine");
            if (!engine) return fail("the game's Engine package wasn't found");
            const std::string packageName = out.stem().string();
            PackageModel model = NewPackage(*engine, packageName);
            const FName none = model.make_name("None");
            (void) model.make_name(packageName);
            const ObjectIndex meshClass = ImportPath(model, "Engine.StaticMesh", "Core", "Class");
            ReflectionSchema schema(linker);
            for (const char* name: {"Core", "Engine"})
                if (const Package* p = linker.find_package(name)) schema.add_package(*p);

            // The exports: the mesh first, its body, then each textured section's texture and material instance
            ExportEntry e;
            e.class_index = meshClass;
            e.object_name = model.make_name(meshName);
            e.object_flags = kMeshFlags;
            const ObjectIndex index = model.add_export(std::move(e), {});
            ExportEntry body;
            body.class_index = ImportPath(model, "Engine.RB_BodySetup", "Core", "Class");
            body.outer = index;
            body.object_name = model.make_name("RB_BodySetup_0");
            body.object_flags = kBodyFlags;
            const ObjectIndex bodyIndex = model.add_export(std::move(body), {});

            // Each section with textures of its own: a material instance of them (OwnMaterials)
            OwnMaterials own(model, linker, schema, none);
            const std::map<std::size_t, ObjectIndex> textured = own.Add(data, meshName);

            // Each section's material: the game material its file names, else its own texture's, else the default
            StaticMesh mesh = MakeStaticMesh(data, meshName, [&](std::size_t s, const std::string& name)
            {
                if (const auto it = textured.find(s); it != textured.end()) return it->second;
                std::string material = name, cls = MaterialClass(linker, material);
                if (cls.empty())
                {
                    material = defaultMaterial;
                    cls = MaterialClass(linker, material);
                    if (cls.empty()) cls = "Material";
                }
                return ImportPath(model, material, "Engine", cls);
            });
            model.export_data[bodyIndex.export_index()] = BodySetupData(model, linker, mesh, none, 1);
            mesh.body_setup = bodyIndex;
            model.summary.generations.back().net_object_count = static_cast<std::int32_t>(model.exports.size());
            // The player and traces collide with the triangles (the kDOP tree), rigid bodies with the body's shape
            const std::vector<std::byte> meshHeader = own.ExportData({
                BoolProperty(model, "UseSimpleLineCollision", false),
                BoolProperty(model, "UseSimpleBoxCollision", false),
                BoolProperty(model, "UseSimpleRigidBodyCollision", true)
            });
            const SerializationContext ctx = model.summary.context();
            const std::vector<std::byte> bytes = Layout(model, packageName, [&](const std::vector<std::uint64_t>& bases)
            {
                auto& meshData = model.export_data[index.export_index()];
                meshData = meshHeader;
                const std::vector<std::byte> payload = write_static_mesh(
                    mesh, ctx, bases[index.export_index()] + meshHeader.size());
                meshData.insert(meshData.end(), payload.begin(), payload.end());
                own.Write(ctx, bases);
            });
            const std::string written = WriteFile(bytes, out);
            return written.empty() ? true : fail(written);
        } catch (const std::exception& ex)
        {
            return fail(ex.what());
        }
    }

    bool BuildTexturePackage(UnrealLib::Linker& linker, const std::vector<std::byte>& image,
                             const std::string& textureName, const std::filesystem::path& out, std::string* error)
    {
        const auto fail = [&](const std::string& why)
        {
            if (error) *error = why;
            return false;
        };
        try
        {
            const Package* engine = linker.find_package("Engine");
            if (!engine) return fail("the game's Engine package wasn't found");
            const std::string packageName = out.stem().string();
            PackageModel model = NewPackage(*engine, packageName);
            const FName none = model.make_name("None");
            (void) model.make_name(packageName);
            ReflectionSchema schema(linker);
            for (const char* name: {"Core", "Engine"})
                if (const Package* p = linker.find_package(name)) schema.add_package(*p);
            OwnMaterials own(model, linker, schema, none);
            own.AddImage(std::string(reinterpret_cast<const char *>(image.data()), image.size()), textureName);
            model.summary.generations.back().net_object_count = static_cast<std::int32_t>(model.exports.size());
            const SerializationContext ctx = model.summary.context();
            const std::vector<std::byte> bytes = Layout(model, packageName, [&](const std::vector<std::uint64_t>& bases)
            {
                own.Write(ctx, bases);
            });
            const std::string written = WriteFile(bytes, out);
            return written.empty() ? true : fail(written);
        } catch (const std::exception& ex)
        {
            return fail(ex.what());
        }
    }

    namespace
    {
        // Moves what an export of `source` refers to into `model`: names re-made in its name table, objects as imports
        // of `source`'s (outers included; `source`'s own exports under a Package import of its name)
        struct Mover
        {
            const Package& source;
            PackageModel& model;

            FName Name(const FName& name) { return model.make_name(source.names().to_string(name)); }

            ObjectIndex Object(ObjectIndex index)
            {
                if (index.is_null()) return {};
                std::string cls, clsPackage;
                ObjectIndex outer = source.outer(index);
                if (index.is_import())
                {
                    const ImportEntry& e = source.imports()[index.import_index()];
                    cls = source.names().to_string(e.class_name);
                    clsPackage = source.names().to_string(e.class_package);
                    outer = Object(outer);
                } else
                {
                    cls = source.class_name(index);
                    const ObjectIndex c = source.exports()[index.export_index()].class_index;
                    clsPackage = c.is_null() ? "Core" : c.is_export() ? source.name() : source.object_name(source.outer(c));
                    if (outer.is_null())
                    {
                        const auto found = model.find_import("Package", {}, source.name());
                        outer = found ? *found : model.add_import("Core", "Package", {}, source.name());
                    } else outer = Object(outer);
                }
                const std::string name = source.object_name(index);
                if (const auto found = model.find_import(cls, outer, name)) return *found;
                return model.add_import(clsPackage, cls, outer, name);
            }

            void Value(PropertyValue& v)
            {
                std::visit([&]<typename T>(T& x)
                {
                    if constexpr (std::is_same_v<T, NameValue> || std::is_same_v<T, EnumValue>) x.value = Name(x.value);
                    else if constexpr (std::is_same_v<T, ObjectValue>) x.value = Object(x.value);
                    else if constexpr (std::is_same_v<T, DelegateValue>)
                    {
                        x.object = Object(x.object);
                        x.function = Name(x.function);
                    } else if constexpr (std::is_same_v<T, StructValue>)
                    {
                        for (Property& p: x.fields) Properties(p);
                    } else if constexpr (std::is_same_v<T, ArrayValue>)
                    {
                        // Undecoded bytes may hold names or objects of `source`: they can't be moved blind
                        if (!x.decoded() && x.count > 0) throw std::runtime_error("an array of unknown elements");
                        for (PropertyValue& e: x.elements) Value(e);
                    } else if constexpr (std::is_same_v<T, RawValue>)
                    {
                        if (!x.bytes.empty()) throw std::runtime_error("a value of unknown structure");
                    }
                }, v.value);
            }

            void Properties(Property& p)
            {
                if (p.tag)
                {
                    p.tag->name = Name(p.tag->name);
                    p.tag->type_name = Name(p.tag->type_name);
                    if (p.tag->struct_name) p.tag->struct_name = Name(*p.tag->struct_name);
                    if (p.tag->enum_name) p.tag->enum_name = Name(*p.tag->enum_name);
                }
                try
                {
                    Value(p.value);
                } catch (const std::exception& e)
                {
                    throw std::runtime_error("property " + p.name + ": " + e.what());
                }
            }
        };
    }

    bool BuildSkeletalPackage(Linker& linker, const std::filesystem::path& source, const std::string& meshPath,
                              const MeshData& data, const std::filesystem::path& out, std::string* error)
    {
        const auto fail = [&](const std::string& why)
        {
            if (error) *error = why;
            return false;
        };
        try
        {
            const Package& pkg = linker.load(source);
            if (pkg.context().file_version >= 567) return fail("only Mirror's Edge's package version (536) is written");
            const auto found = pkg.find_export(meshPath);
            if (!found || pkg.class_name(*found) != "SkeletalMesh")
                return fail("no SkeletalMesh " + meshPath + " in " + source.filename().string());
            const ObjectRef ref{&pkg, *found};
            const SkeletalMesh original = read_skeletal_mesh(linker, ref);
            SkeletalMesh mesh = MakeSkeletalMesh(data, original, pkg.profile().assets);
            // With the classes' reflection, so arrays (Sockets) decode and their objects can be moved
            ReflectionSchema schema(linker);
            for (const char* name: {"Core", "Engine"})
                if (const Package* p = linker.find_package(name)) schema.add_package(*p);
            std::vector<Property> properties = linker.read_properties(ref, &schema).properties;

            const std::string packageName = out.stem().string();
            PackageModel model;
            model.name = packageName;
            model.summary = pkg.summary();
            model.summary.package_flags = kPackageFlags;
            model.summary.name_count = 0;
            model.summary.export_count = 0;
            model.summary.import_count = 0;
            model.summary.generations = {GenerationInfo{}};
            const std::size_t h = std::hash<std::string>{}(packageName);
            model.summary.guid = Guid{
                static_cast<std::uint32_t>(h), static_cast<std::uint32_t>(h >> 16) ^ 0x4D697261u,
                static_cast<std::uint32_t>(packageName.size()) * 2654435761u, 0x5368654Du
            };
            const FName none = model.make_name("None");
            (void) model.make_name(packageName);

            Mover move{pkg, model};
            for (ObjectIndex& m: mesh.materials) m = move.Object(m);
            for (Property& p: properties) move.Properties(p);

            const std::uint64_t flags = pkg.exports()[found->export_index()].object_flags;
            ExportEntry e;
            e.class_index = ImportPath(model, "Engine.SkeletalMesh", "Core", "Class");
            e.object_name = model.make_name(pkg.object_name(*found));
            e.object_flags = flags;
            const ObjectIndex index = model.add_export(std::move(e), {});
            // A section with textures of its own shows them (OwnMaterials), the rest keep the original's material
            OwnMaterials own(model, linker, schema, none);
            for (const auto& [s, material]: own.Add(data, pkg.object_name(*found)))
            {
                mesh.materials.push_back(material);
                for (auto& lod: mesh.lods)
                    if (s < lod.sections.size())
                        lod.sections[s].material_index =
                                static_cast<decltype(lod.sections[s].material_index)>(mesh.materials.size() - 1);
            }
            model.summary.generations.back().net_object_count = static_cast<std::int32_t>(model.exports.size());

            BinaryWriter w(model.summary.context());
            ObjectHeaderInput input;
            input.object_flags = flags;
            write_object_header(w, ObjectHeader{}, input);
            write_properties(w, properties, none);
            const std::vector<std::byte> header = w.take();
            const SerializationContext ctx = model.summary.context();
            // Inline bulk data stores its package offset: written once to learn where each export lands, then again
            std::vector<std::byte> bytes;
            std::vector<std::uint64_t> bases(model.exports.size(), 0);
            for (int pass = 0; pass < 2; ++pass)
            {
                auto& exportData = model.export_data[index.export_index()];
                exportData = header;
                const auto native = write_skeletal_mesh(mesh, ctx, pkg.profile().assets,
                                                        [&](std::string_view t) { return model.make_name(t); },
                                                        bases[index.export_index()] + header.size());
                exportData.insert(exportData.end(), native.begin(), native.end());
                own.Write(ctx, bases);
                bytes = write_package(model);
                Package check;
                check.load_from_memory(std::vector<std::byte>(bytes), packageName);
                for (std::size_t i = 0; i < bases.size(); ++i)
                    bases[i] = static_cast<std::uint64_t>(check.exports()[i].serial_offset);
            }
            std::error_code ec;
            std::filesystem::create_directories(out.parent_path(), ec);
            const std::filesystem::path temp = out.string() + ".tmp";
            {
                std::ofstream file(temp, std::ios::binary);
                file.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
                if (!file) return fail("can't write " + temp.string());
            }
            std::filesystem::rename(temp, out, ec);
            if (ec) return fail("can't write " + out.string() + ": " + ec.message());
            return true;
        } catch (const std::exception& ex)
        {
            return fail(ex.what());
        }
    }
}
