#pragma once
// Material layers (step 51): a mod gives a level's meshes its own material instances from data, no code. A layer is
// materials/<map>.toml in the mod's folder ("materials/edge_p.toml" for the Prologue):
//
//     [[material]]
//     actor = "StaticMeshActor_12"           # an actor of the level by its object name, or an entry of the mod's own
//                                            # level layer (levels/<map>.toml) by its name
//     element = 0                            # optional: the mesh's material element (default 0)
//     parent = "EngineMaterials.LevelColorationUnlitMaterial"  # optional: the material the instance is of (default:
//                                            # the element's material now)
//     [material.scalar]                      # optional: scalar parameters
//     Opacity = 0.5
//     [material.vector]                      # optional: vector parameters, [R, G, B] or [R, G, B, A]
//     Color = [1.0, 0.0, 0.0, 1.0]
//     [material.texture]                     # optional: texture parameters: an image of the mod ("textures/x.png",
//     "Diffuse Texture" = "textures/red.png" # built in the background like mirage.texture) or a game texture's path
//
// Each entry makes a MaterialInstanceConstant, sets its parameters and puts it on the element of the actor's first
// mesh component. Applied once the level has loaded (after its mod textures are built); a level load applies it again.
// Undone (the element's material before put back) when the mod unloads, before a hot reload or a changed file applies
// it again. An entry naming what isn't there is skipped and listed. Game thread.

#include <string>
#include <vector>

namespace mirage::material_layers
{
    // Every engine tick (game thread): applies, re-applies and undoes as levels and mods change
    void Tick();

    // A level finished loading: the next tick applies the new level's layers
    void OnLevelLoaded();

    // The mod's materials taken off now (its unload)
    void Remove(const std::string& modId);

    struct Entry
    {
        std::string mod;
        std::string what;       // "StaticMeshActor_12[0] <- MaterialInstanceConstant_3 of crate_Material_0"
        std::string problem;    // Why it was skipped ("" when applied)
    };

    // The current level's entries, applied and skipped. Game thread.
    std::vector<Entry> List();
}
