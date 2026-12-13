# mirage_sdkgen: writes the Mirage SDK (C++ headers, LuaLS stubs, decompiled script) from the game's packages and the
# engine-only layouts the in-game self-test saved (Mirage, step 3). Built with -DMIRAGE_BUILD_SDKGEN=ON; run with
# `mirage sdk` or `mirage_sdkgen --config tools/sdkgen/sdkgen.toml`.

add_executable(mirage_sdkgen
        main.cpp
        config.cpp
        model.cpp
        emit_cpp.cpp
        emit_lua.cpp
        emit_script.cpp
        compare.cpp
        # The layout code the self-test proves against the engine: the generator uses the same, not a copy
        ${CMAKE_SOURCE_DIR}/loader/src/runtime/world/computed_layout.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/runtime/world/layout_json.cpp)

target_include_directories(mirage_sdkgen PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/loader/src)
target_link_libraries(mirage_sdkgen PRIVATE
        UnrealLib::Linker UnrealLib::Decompiler fmt::fmt glaze::glaze toml11::toml11)
target_compile_features(mirage_sdkgen PRIVATE cxx_std_20)
if(MSVC)
  target_compile_options(mirage_sdkgen PRIVATE /W4 /utf-8 /bigobj)
endif()
set_target_properties(mirage_sdkgen PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# The generated SDK, once written (the menu links it from the top-level CMakeLists when it moves off the old SDK):
# building it compiles every layout check, so `cmake --build --target mirage_sdk` proves a fresh generation
if(EXISTS ${CMAKE_SOURCE_DIR}/sdk/CMakeLists.txt AND NOT TARGET mirage_sdk)
  add_subdirectory(${CMAKE_SOURCE_DIR}/sdk ${CMAKE_BINARY_DIR}/sdk)
endif()

# mirage_index: every export of every cooked package as TSV (`mirage index` loads it into SQLite to search)
add_executable(mirage_index index.cpp)
target_link_libraries(mirage_index PRIVATE UnrealLib::Linker)
if(MSVC)
  target_compile_options(mirage_index PRIVATE /W4 /utf-8)
endif()
set_target_properties(mirage_index PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# mirage_assets: the textures, sounds, meshes, animations and materials with their details, and previews of them
# (`mirage assets` builds the catalog and browses it)
add_executable(mirage_assets assets.cpp)
target_link_libraries(mirage_assets PRIVATE UnrealLib::Linker UnrealLib::Assets UnrealLib::T3D UnrealLib::Compiler)
target_compile_features(mirage_assets PRIVATE cxx_std_20)
if(MSVC)
  target_compile_options(mirage_assets PRIVATE /W4 /utf-8)
endif()
set_target_properties(mirage_assets PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# mirage_respack: offline resource pack (.mrp / .mrpd) builder, inspector, and verifier (`mirage pack ...`)
# Named mirage_respack to avoid colliding with archive/CMakeLists.txt's existing mirage_pack (MPAF) target.
add_executable(mirage_respack
        pack.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/runtime/content/resource_pack.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/runtime/content/texture_files.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/runtime/content/model_files.cpp
        ${CMAKE_SOURCE_DIR}/loader/src/runtime/content/stb_impl.cpp)
target_include_directories(mirage_respack PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/loader/src)
target_compile_definitions(mirage_respack PRIVATE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(mirage_respack PRIVATE UnrealLib::UnrealLib stb_headers glaze::glaze)
target_compile_features(mirage_respack PRIVATE cxx_std_20)
if(MSVC)
  target_compile_options(mirage_respack PRIVATE /W4 /utf-8)
endif()
set_target_properties(mirage_respack PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# OpenCV (-DMIRAGE_OPENCV=ON): only the modules a texture tool needs. Everything else (apps, tests, video, GUI, Java,
# Python, 3rd-party codecs we do not use) is off, so the first configure builds a few modules, not the whole library.
if(MIRAGE_OPENCV)
  CPMAddPackage(
          NAME opencv
          GITHUB_REPOSITORY opencv/opencv
          GIT_TAG ${OPENCV_VERSION}
          OPTIONS
          "BUILD_LIST core,imgproc,imgcodecs"
          "BUILD_SHARED_LIBS OFF"
          "BUILD_TESTS OFF" "BUILD_PERF_TESTS OFF" "BUILD_EXAMPLES OFF" "BUILD_DOCS OFF" "BUILD_opencv_apps OFF"
          "BUILD_JAVA OFF" "BUILD_opencv_python3 OFF" "BUILD_PROTOBUF OFF" "WITH_FFMPEG OFF" "WITH_OPENCL OFF"
          "WITH_IPP OFF" "WITH_ITT OFF" "WITH_PROTOBUF OFF" "WITH_OPENEXR OFF" "WITH_TIFF OFF" "WITH_WEBP OFF"
          "WITH_JASPER OFF" "WITH_OPENJPEG OFF" "OPENCV_GENERATE_PKGCONFIG OFF")
  target_include_directories(mirage_respack SYSTEM PRIVATE
          ${opencv_SOURCE_DIR}/include ${opencv_SOURCE_DIR}/modules/core/include
          ${opencv_SOURCE_DIR}/modules/imgproc/include ${opencv_SOURCE_DIR}/modules/imgcodecs/include
          ${opencv_BINARY_DIR})
  target_link_libraries(mirage_respack PRIVATE opencv_core opencv_imgproc opencv_imgcodecs)
  target_compile_definitions(mirage_respack PRIVATE MIRAGE_HAS_OPENCV=1)
endif()
