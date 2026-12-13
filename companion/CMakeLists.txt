# MirageCompanion: the 64-bit process beside the 32-bit game (see src/main.cpp). A separate project: the game DLL is x86,
# this is x64. Configure with `cmake -S companion -B companion/build -A x64`. The loader starts MirageCompanion.exe from
# the mod folder when it finds it there.
cmake_minimum_required(VERSION 3.25)
project(MirageCompanion LANGUAGES CXX)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "MirageCompanion is 64-bit: configure with -A x64")
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(MirageCompanion src/main.cpp)
target_compile_definitions(MirageCompanion PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
# The wire layout, shared with the loader: one header, compiled for both bitnesses
target_include_directories(MirageCompanion PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../loader/include)
if(MSVC)
    target_compile_options(MirageCompanion PRIVATE /W4 /permissive- /utf-8)
endif()
