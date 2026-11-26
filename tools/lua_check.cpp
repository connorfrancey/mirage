#include "runtime/mods/semver.h"

#include <lua.h>
#include <lauxlib.h>

#include <iostream>
#include <iterator>
#include <string>
#include <string_view>

int main(int argc, char** argv)
{
    if (argc == 5 && std::string_view(argv[1]) == "--manifest") {
        using namespace mirage::semver;
        std::string error;
        if (!Version::Parse(argv[2], &error)) { std::cout << "version\t" << error; return 1; }
        const auto range = Range::Parse(argv[3], &error);
        if (!range) { std::cout << "mirage\t" << error; return 1; }
        const auto loader = Version::Parse(argv[4], &error);
        if (!loader) { std::cout << "mirage\tInvalid loader version: " << error; return 1; }
        if (!range->Matches(*loader)) { std::cout << "mirage\tRequires " << argv[3] << ", loader is " << argv[4]; return 1; }
        return 0;
    }
    if (argc != 1) return 2;
    const std::string source{std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>()};
    auto* lua = luaL_newstate();
    if (!lua) return 2;
    const bool valid = luaL_loadbufferx(lua, source.data(), source.size(), "=source", "t") == LUA_OK;
    if (!valid) std::cout << lua_tostring(lua, -1);
    lua_close(lua);
    return valid ? 0 : 1;
}
