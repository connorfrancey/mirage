# ======================================================================================================================
# Utils
message(STATUS "Configuring utility dependencies...")
# ======================================================================================================================

include_guard(GLOBAL)

# span-lite: nonstd::span. Header only.
CPMAddPackage(
        NAME span-lite
        GITHUB_REPOSITORY martinmoene/span-lite
        GIT_TAG ${SPAN_LITE_VERSION}
        DOWNLOAD_ONLY YES
)
if(NOT TARGET span_lite)
    add_library(span_lite INTERFACE)
    target_include_directories(span_lite SYSTEM INTERFACE ${span-lite_SOURCE_DIR}/include)
endif()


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

# libuv: an event loop for sockets, pipes, timers, file watching and child processes
CPMAddPackage(
        NAME libuv
        GITHUB_REPOSITORY libuv/libuv
        GIT_TAG ${LIBUV_VERSION}
        OPTIONS
        "LIBUV_BUILD_SHARED OFF"
        "LIBUV_BUILD_TESTS OFF"
        "LIBUV_BUILD_BENCH OFF"
        "BUILD_TESTING OFF"
)

# readerwriterqueue: a lock-free single-producer, single-consumer queue. Header only; MirageHook fetches the same version.
CPMAddPackage(
        NAME readerwriterqueue
        GITHUB_REPOSITORY cameron314/readerwriterqueue
        GIT_TAG ${READERWRITERQUEUE_VERSION}
        DOWNLOAD_ONLY YES
)
if(NOT TARGET readerwriterqueue)
    add_library(readerwriterqueue INTERFACE)
    target_include_directories(readerwriterqueue SYSTEM INTERFACE ${readerwriterqueue_SOURCE_DIR})
endif()


# Taskflow: task graphs on a work-stealing executor. Header only; its tests, examples and benchmarks aren't built.
CPMAddPackage(
        NAME taskflow
        GITHUB_REPOSITORY taskflow/taskflow
        GIT_TAG ${TASKFLOW_VERSION}
        DOWNLOAD_ONLY YES
)
if(NOT TARGET taskflow)
    add_library(taskflow INTERFACE)
    target_include_directories(taskflow SYSTEM INTERFACE ${taskflow_SOURCE_DIR})
endif()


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
