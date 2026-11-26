# ======================================================================================================================
# Utils
message(STATUS "Configuring utility dependencies...")
# ======================================================================================================================

include_guard(GLOBAL)

# simdutf: Unicode validation and transcoding (UTF-8/16/32, Latin-1) with SIMD
CPMAddPackage(
        NAME simdutf
        GITHUB_REPOSITORY simdutf/simdutf
        GIT_TAG ${SIMDUTF_VERSION}
        OPTIONS
        "SIMDUTF_TESTS OFF"
        "SIMDUTF_BENCHMARKS OFF"
        "SIMDUTF_TOOLS OFF"
        "SIMDUTF_ICONV OFF"
        "BUILD_TESTING OFF"
)

# fast_float: exact from_chars for number types, 4x to 10x faster than strtod (util/float_util.h: numbers from text)
CPMAddPackage(
        NAME fast_float
        GITHUB_REPOSITORY fastfloat/fast_float
        GIT_TAG ${FASTFLOAT_VERSION}
        OPTIONS
        "FASTFLOAT_TEST OFF"
)
target_link_libraries(${PROJECT_NAME} PRIVATE FastFloat::fast_float)

# unordered_dense: open-addressing hash maps (values in one vector) where lookups are the hot part: the mesh builder's
# edge map (render/mesh.cpp: 2x faster builds). Not the TAS page tables: measured, no gain. Header only. Unlike std::,
# an insert or erase moves the other entries: no reference into the map may be kept across one.
CPMAddPackage(
        NAME unordered_dense
        GITHUB_REPOSITORY martinus/unordered_dense
        GIT_TAG ${UNORDERED_DENSE_VERSION}
        DOWNLOAD_ONLY YES
)
if(NOT TARGET unordered_dense::unordered_dense)   # MirageHook may have fetched it first (then _ADDED is off)
    add_library(unordered_dense INTERFACE)
    target_include_directories(unordered_dense SYSTEM INTERFACE ${unordered_dense_SOURCE_DIR}/include)
    add_library(unordered_dense::unordered_dense ALIAS unordered_dense)
endif()
target_link_libraries(${PROJECT_NAME} PRIVATE unordered_dense::unordered_dense)
