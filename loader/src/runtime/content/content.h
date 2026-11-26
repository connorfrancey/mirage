#pragma once
// Content mods (Mirage, step 7): what a mod changes in the game as data, no code. Its content folders (mod.toml
// `content = ["content"]`) may hold:
//
//   defaults.toml   property overrides: one table per object, its properties by dotted path
//
//       ["TdGame.Default__TdPawn"]          # an object by path: a class's default object here (new pawns get it)
//       MaxStepHeight = 60.0
//       ["TdPawn TdGame.Default__TdPawn"]   # or by full name ("Class Path"), when the path alone is ambiguous
//       ["TdGame.Default__TdPlayerPawn"]
//       instances = true                    # also every object of that class that exists (the player's pawn now)
//
//   Values are TOML booleans, integers, floats and strings (names); a table sets a struct's members.
//
//   textures/       replacement textures, one image per texture, named by the texture's full path:
//
//       textures/M_Rooftops.Textures.T_Roof_02_D.png     # PNG, TGA, BMP or JPG: encoded to the texture's format,
//       textures/B_C_01.Facade.T_Window_01.dds           # with a full mip chain; DDS: used as stored (DXT1/3/5, ARGB, L8)
//
//   meshes/         replacement meshes (step 31), one model per mesh, named by the mesh's full path, each converted
//                   first (`mirage model <file> --convert` writes the .mmesh beside it):
//
//       meshes/P_Waste.GarbageBag_01.S_GarbageBag_01.glb     # glTF, FBX or OBJ; the original's materials stay
//       meshes/CH_TKY_Crim_Fixer_1P.SK_UpperBody.glb         # a skeletal mesh: a skinned model, its bones named as
//                                                            # the original's (Faith's first-person arms here)
//
//   sounds/         replacement audio as Ogg Vorbis, named by the SoundNodeWave's full object path.
//
//   Packages holding a replaced asset open as rewritten copies (runtime/content/texture_overlays.h). Opened packages keep
//   their copy for the rest of the session.
//   A skeletal mesh already loaded (Faith's arms) is swapped in memory at once, and back when turned off (runtime/content/models.h).
//
// Applied on the game thread, re-applied after every level load (objects that came with the level), and undone
// exactly (each value's bytes as they were) when the content is turned off or the mod unloads. The game's files are
// never written.

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace mirage::content
{
    class Set; // One mod's content

    // Reads the content folders of a mod. Problems (an unreadable file, a bad value) go to `problems`; what could be
    // read is kept.
    std::shared_ptr<Set> Load(const std::string& modId, const std::vector<std::filesystem::path>& folders, std::vector<std::string>& problems);

    bool Empty(const Set& set);

    // On / off. Game thread.
    void Apply(Set& set);

    void Restore(Set& set);

    bool Applied(const Set& set);

    // Every applied set again: after a level load (new instances, objects of the level). Game thread.
    void Register(std::shared_ptr<Set> set);

    void Unregister(const Set& set);

    void ReapplyAll();

    struct Stats
    {
        int objects = 0, values = 0, missing = 0; // Values applied; missing: objects or properties not found
        int replacements = 0; // Replacement assets the content has
        std::vector<std::string> notes; // The first problems
    };

    Stats GetStats(const Set& set);
}
