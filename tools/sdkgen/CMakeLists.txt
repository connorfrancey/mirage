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
  target_link_options(mirage_respack PRIVATE /LARGEADDRESSAWARE)   # 4 GB of address space: decodes 4096x4096 textures
endif()
set_target_properties(mirage_respack PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# OpenCV (-DMIRAGE_OPENCV=ON): the texture upscaler (mirage_upscale, `mirage pack upscale`). Only the modules it needs:
# core, imgproc, imgcodecs, dnn and, from opencv_contrib, dnn_superres. Everything else (apps, tests, video, GUI, Java,
# Python, codecs we do not use) is off, so the first configure builds a few modules, not the whole library. CPU only:
# no CUDA/OpenCL, which a 32-bit build cannot use anyway. Static CRT as the rest of the project.
if(MIRAGE_OPENCV)
  CPMAddPackage(
          NAME opencv_contrib
          GITHUB_REPOSITORY opencv/opencv_contrib
          GIT_TAG ${OPENCV_VERSION}
          DOWNLOAD_ONLY YES)
  set(OPENCV_EXTRA_MODULES_PATH ${opencv_contrib_SOURCE_DIR}/modules CACHE PATH "" FORCE)
  CPMAddPackage(
          NAME opencv
          GITHUB_REPOSITORY opencv/opencv
          GIT_TAG ${OPENCV_VERSION}
          OPTIONS
          "BUILD_LIST core,imgproc,imgcodecs,photo,dnn,dnn_superres"
          "BUILD_SHARED_LIBS OFF" "BUILD_WITH_STATIC_CRT ON"
          "BUILD_TESTS OFF" "BUILD_PERF_TESTS OFF" "BUILD_EXAMPLES OFF" "BUILD_DOCS OFF" "BUILD_opencv_apps OFF"
          "BUILD_JAVA OFF" "BUILD_opencv_python3 OFF" "BUILD_opencv_python2 OFF" "BUILD_opencv_java_bindings_generator OFF"
          "WITH_FFMPEG OFF" "WITH_OPENCL OFF" "WITH_IPP OFF" "WITH_ITT OFF" "WITH_OPENEXR OFF" "WITH_TIFF OFF"
          "WITH_WEBP OFF" "WITH_JASPER OFF" "WITH_OPENJPEG OFF" "WITH_CUDA OFF" "WITH_VTK OFF" "WITH_QT OFF"
          "WITH_GTK OFF" "WITH_WIN32UI OFF" "WITH_MSMF OFF" "WITH_DSHOW OFF" "OPENCV_GENERATE_PKGCONFIG OFF"
          "CV_TRACE OFF" "OPENCV_DNN_OPENCL OFF" "OPENCV_FORCE_3RDPARTY_BUILD ON")
  set(MIRAGE_OPENCV_LIBS opencv_core opencv_imgproc opencv_imgcodecs opencv_photo opencv_dnn opencv_dnn_superres)
  set(MIRAGE_OPENCV_INCLUDES
          ${opencv_SOURCE_DIR}/include ${opencv_BINARY_DIR} ${CMAKE_BINARY_DIR}
          ${opencv_SOURCE_DIR}/modules/core/include ${opencv_SOURCE_DIR}/modules/imgproc/include
          ${opencv_SOURCE_DIR}/modules/imgcodecs/include ${opencv_SOURCE_DIR}/modules/photo/include ${opencv_SOURCE_DIR}/modules/dnn/include
          ${opencv_contrib_SOURCE_DIR}/modules/dnn_superres/include)

  # mirage_upscale: a dump folder (mirage-textures.json + images) in, an upscaled one out; `mirage pack build` encodes it
  add_executable(mirage_upscale upscale.cpp)
  target_include_directories(mirage_upscale PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/loader/src)
  target_include_directories(mirage_upscale SYSTEM PRIVATE ${MIRAGE_OPENCV_INCLUDES})
  target_link_libraries(mirage_upscale PRIVATE ${MIRAGE_OPENCV_LIBS} glaze::glaze)
  target_compile_features(mirage_upscale PRIVATE cxx_std_20)
  if(MSVC)
    target_compile_options(mirage_upscale PRIVATE /W4 /utf-8)
    target_link_options(mirage_upscale PRIVATE /LARGEADDRESSAWARE)   # 4 GB instead of 2 GB of address space for big textures
  endif()
  set_target_properties(mirage_upscale PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

  if(MIRAGE_BUILD_TESTS)
    if(NOT TARGET GTest::gtest_main)
      CPMAddPackage(NAME googletest GITHUB_REPOSITORY google/googletest GIT_TAG ${GOOGLETEST_VERSION}
        OPTIONS "INSTALL_GTEST OFF" "BUILD_GMOCK OFF" "gtest_force_shared_crt OFF")
    endif()
    add_executable(mirage_upscale_tests ${CMAKE_SOURCE_DIR}/tests/test_upscale.cpp)
    target_include_directories(mirage_upscale_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_include_directories(mirage_upscale_tests SYSTEM PRIVATE ${MIRAGE_OPENCV_INCLUDES})
    target_link_libraries(mirage_upscale_tests PRIVATE ${MIRAGE_OPENCV_LIBS} GTest::gtest_main)
    target_compile_features(mirage_upscale_tests PRIVATE cxx_std_20)
    include(GoogleTest)
    gtest_discover_tests(mirage_upscale_tests)
  endif()
endif()
