include_guard(GLOBAL)

message(STATUS "Mirage: configuring core dependencies")

find_package(Threads REQUIRED)

# Doxygen
find_package(Doxygen REQUIRED doxygen)

# glaze
CPMAddPackage(
        NAME glaze
        GITHUB_REPOSITORY stephenberry/glaze
        GIT_TAG ${GLAZE_VERSION}
        OPTIONS
            "glaze_BUILD_TESTS OFF"
            "glaze_BUILD_EXAMPLES OFF"
)

# Staged build, stages 0-2 (MIRAGE_BARE): only what a stage adds is downloaded and linked
if(MIRAGE_BARE)
    target_sources(imgui PRIVATE ${imgui_SOURCE_DIR}/imgui_demo.cpp)   # ImGui::ShowDemoWindow
    if(MIRAGE_STAGE GREATER_EQUAL MIRAGE_STAGE_LOGGING)
        set(_need_spdlog ON)
    endif()
    if(MIRAGE_STAGE GREATER_EQUAL MIRAGE_STAGE_THEMES)
        set(_need_themes ON)
    endif()
else()
    set(_need_spdlog ON)
    set(_need_themes ON)
endif()

# Mathematics
CPMAddPackage(
        NAME glm
        GITHUB_REPOSITORY g-truc/glm
        GIT_TAG 1.0.3
        OPTIONS
            "GLM_BUILD_TESTS OFF"
            "GLM_BUILD_INSTALL OFF"
)

# Logging (spdlog on the external fmt) is cmake/dependencies/Logging.cmake's: added here first, CPM would keep
# spdlog's bundled fmt and the link would see every fmt function twice.

CPMAddPackage(
        NAME platform_folders
        GITHUB_REPOSITORY sago007/PlatformFolders
        GIT_TAG 4.3.0
)

# enkiTS: lightweight work-stealing C++ task scheduler (core/tasks ParallelFor & parallel workloads)
CPMAddPackage(
        NAME enkiTS
        GITHUB_REPOSITORY dougbinks/enkiTS
        GIT_TAG ${ENKITS_VERSION}
        DOWNLOAD_ONLY YES
)
if(enkiTS_ADDED)
    add_library(enkiTS STATIC
            ${enkiTS_SOURCE_DIR}/src/TaskScheduler.cpp
            ${enkiTS_SOURCE_DIR}/src/TaskScheduler.h
    )
    target_include_directories(enkiTS SYSTEM PUBLIC ${enkiTS_SOURCE_DIR}/src)
    target_link_libraries(enkiTS PUBLIC Threads::Threads)
    add_library(enkiTS::enkiTS ALIAS enkiTS)
endif()

message(STATUS "Mirage: core dependencies configured")