#pragma once
/** @file
 * @ingroup mirage_assets
 * @brief Convert mesh data into UnrealLib assets and cooked packages.
 */
// Models from mods (Mirage, step 31): a converted model (runtime/content/mesh_file.h) built into a package holding one
// StaticMesh, which the engine then loads like any cooked mesh (runtime/content/models.h). Engine-free: UnrealLib only, so the
// unit tests build packages too.
//
// The mesh is laid out the way the game's own are (read from them, tests/test_models.cpp): one LOD whose vertex
// streams hold every vertex twice (the second half the shadow volume's extruded copies, the shadow stream 0 then 1),
// the edges and a double-sided flag per triangle for shadow volumes, one fragment per section, InternalVersion 16, and
// a kDOP collision tree over all its triangles (UnrealLib's build_kdop), so the player and traces collide with the
// triangles themselves (UseSimpleLineCollision and UseSimpleBoxCollision off). A new mesh also gets an RB_BodySetup
// for rigid bodies (physics props): one convex element of the model's own hull points, cooked by PhysX when a body is
// made. Each section's
// material is a game material named by the file's material name ("Package.Name"); else, if the file gives the section
// a texture, normal map or specular map, a MaterialInstanceConstant of kTexturedParent with them (DXT1, every mip
// inline; a normal map's green flipped from glTF's convention to the game's; a glTF roughness map made a specular map,
// 1 - roughness) as its kTexturedParameter, kNormalParameter and kSpecularParameter, all written into the package;
// else `defaultMaterial`.

#include "runtime/content/mesh_file.h"

#include <UnrealLib/Assets/SkeletalMesh.hpp>
#include <UnrealLib/Assets/StaticMesh.hpp>

#include <filesystem>
#include <functional>
#include <string>
#include <vector>
#include <cstddef>

namespace UnrealLib
{
    class Linker;
    struct PackageModel;
    struct Property;
}

namespace mirage::models
{
    // The game material every section without one of the game's gets
    inline constexpr const char* kDefaultMaterial = "EngineMaterials.DefaultMaterial";
    // The lit game material a section's own texture is shown with, and its diffuse texture parameter: the characters'
    // generic material (diffuse, specular and normal textures; a standalone package the game loads on demand)
    inline constexpr const char* kTexturedParent = "CH_Materials.M_Generic_Diff_Spec_Norm";
    inline constexpr const char* kTexturedParameter = "Diffuse Texture";
    inline constexpr const char* kNormalParameter = "Normal Texture";
    inline constexpr const char* kSpecularParameter = "Specular Texture";

    // The ObjectIndex (in the package being written) of section `index`'s material; `name` is the file's material name
    using MaterialFor = std::function<UnrealLib::ObjectIndex(std::size_t index, const std::string& name)>;

    // `mesh` laid out the way the game's meshes are (above), its collision tree built; `material` gives each section's.
    // The properties, BodySetup and the rest are left at their defaults for the caller (a new package, or a replaced
    // mesh keeping the original's). Throws std::runtime_error for no triangles or more than 32,767 vertices.
    /// @brief Build the mesh streams and collision tree used by a cooked static mesh.
    /// @param mesh Converted model data.
    /// @param name Name of the mesh export.
    /// @param material Callback returning the package material index for each section.
    /// @return Owned UnrealLib mesh with default export properties.
    /// @throws std::runtime_error When the input contains no triangles or exceeds 32,767 vertices.
    UnrealLib::Assets::StaticMesh MakeStaticMesh(const MeshData& mesh, const std::string& name,
                                                 const MaterialFor& material);

    // `mesh`, a skinned model, as the replacement of the game's skeletal mesh `original`: the original's skeleton (the
    // model's bones are its bones, matched by name), materials (section by section), sockets and properties, so its
    // animations play on the model. Laid out as the game's are (read from Faith's first-person arms,
    // CH_TKY_Crim_Fixer_1P.SK_UpperBody, tests/test_models.cpp): a chunk a section (its bones at most 75, the GPU skin's
    // limit), rigid vertices before soft ones, the chunk's CPU copies of its vertices (the arms are skinned on the CPU
    // from them: bForceCPUSkinning), the shadow indices a copy of the indices, every triangle double-sided for shadows,
    // the edges, every bone required, weights quantized to 255 in all; the same LOD at every level the original has.
    // `rules`: the game's (the CPU copies' UV sets). Throws std::runtime_error for a bone the original doesn't have, a
    // vertex without a bone, more than 65,535 vertices or more than 75 bones in a section.
    /// @brief Build a replacement using the original mesh's skeleton, materials and properties.
    UnrealLib::Assets::SkeletalMesh MakeSkeletalMesh(const MeshData& mesh,
                                                     const UnrealLib::Assets::SkeletalMesh& original,
                                                     const UnrealLib::AssetRules& rules);

    // The AggGeom property of `mesh`'s RB_BodySetup (names made in `model`; `linker` has the game's Engine package): one
    // convex element, which PhysX cooks into the hull of its points when a body is made. The points are the model's
    // own: its farthest vertex along each of 26 directions (the axes, the face diagonals and the corners), so every point
    // is on the model's hull and the shape follows it (a sphere-ish model rolls, a wedge rests on its slope) while PhysX
    // gets few points to cook.
    UnrealLib::Property BodyGeometry(UnrealLib::PackageModel& model, UnrealLib::Linker& linker,
                                     const UnrealLib::Assets::StaticMesh& mesh);

    // `mesh` as package `packageName` (the file's stem) holding the StaticMesh `meshName` (and its sections' textures
    // and material instances), written to `out`. `linker` has the game's packages (the summary to copy, the materials).
    // False and `error` if it can't be built (more than 32,767 vertices: the game's 16-bit index buffers also hold the
    // shadow copies; a texture that isn't an image stb reads).
    bool BuildPackage(UnrealLib::Linker& linker, const MeshData& mesh, const std::string& meshName,
                      const std::filesystem::path& out,
                      std::string* error = nullptr, const std::string& defaultMaterial = kDefaultMaterial);

    /// `mesh`, a skinned model, as the replacement (MakeSkeletalMesh) of the SkeletalMesh `meshPath` ("Group.Name", no
    /// package) of the cooked package `source`, written alone to `out` as its export named after the mesh. Everything the
    /// mesh refers to (materials, physics asset, ...) stays the original package's, as imports the engine finds in memory
    /// beside the original mesh: loading it reads one mesh, not a copy of the whole package. A section the file gives
    /// textures of its own (and no game material's name) gets them instead of the original's material, as a static
    /// mesh's do (kTexturedParent, written into the package after the mesh). `linker` has the game's
    /// CookedPC as a search path. False and `error` if it can't be built (a property this can't move between packages).
    /// An image (PNG, JPEG, TGA, BMP or DDS: what stb reads) as package `out` holding one Texture2D named `textureName`,
    /// stored the way a model's textures are (DXT1, every mip inline, never streamed). `linker` has the game's packages.
    /// False and `error` if it can't be built (not an image).
    bool BuildTexturePackage(UnrealLib::Linker& linker, const std::vector<std::byte>& image,
                             const std::string& textureName, const std::filesystem::path& out,
                             std::string* error = nullptr);

    bool BuildSkeletalPackage(UnrealLib::Linker& linker, const std::filesystem::path& source, const std::string& meshPath,
                              const MeshData& mesh, const std::filesystem::path& out, std::string* error = nullptr);
}
