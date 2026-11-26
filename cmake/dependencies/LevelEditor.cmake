# ======================================================================================================================
# Dependencies for the level editor
# ======================================================================================================================

include_guard(GLOBAL)

if(MIRAGE_LEVEL_EDITOR)
    message(STATUS "Configuring dependencies for the level editor")

    # ImGuizmo: transform gizmos. Built here against our ImGui (its own project could bring another ImGui).
    CPMAddPackage(
            NAME imguizmo
            GITHUB_REPOSITORY CedricGuillemet/ImGuizmo
            GIT_TAG ${IMGUIZMO_VERSION}
            DOWNLOAD_ONLY YES
    )
    if(imguizmo_ADDED)
        add_library(imguizmo STATIC ${imguizmo_SOURCE_DIR}/src/ImGuizmo.cpp)
        target_include_directories(imguizmo SYSTEM PUBLIC ${imguizmo_SOURCE_DIR}/src)
        target_link_libraries(imguizmo PUBLIC imgui)
        target_compile_options(imguizmo PRIVATE $<$<CXX_COMPILER_ID:MSVC,Clang>:-w>)   # Third-party warnings
    endif()

    # https://github.com/lateshift/imgui-hotbox was tried here: it is an application with its own vendored ImGui,
    # ImGuizmo and Dawn (git submodules, ~12 GB recursive), not a header library, so it isn't fetched.
endif()
