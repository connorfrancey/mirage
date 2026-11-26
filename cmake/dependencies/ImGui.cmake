# ======================================================================================================================
# ImGui and its extensions / addons
# ======================================================================================================================

CPMAddPackage(
        NAME imgui
        GITHUB_REPOSITORY ocornut/imgui
        GIT_TAG ${IMGUI_VERSION}
        DOWNLOAD_ONLY YES
)
if(imgui_ADDED)
    add_library(imgui STATIC
            ${imgui_SOURCE_DIR}/imgui.cpp
            ${imgui_SOURCE_DIR}/imgui_draw.cpp
            ${imgui_SOURCE_DIR}/imgui_tables.cpp
            ${imgui_SOURCE_DIR}/imgui_widgets.cpp
            ${imgui_SOURCE_DIR}/backends/imgui_impl_dx9.cpp
            ${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp
    )
    target_include_directories(imgui SYSTEM PUBLIC
            ${imgui_SOURCE_DIR}
            ${imgui_SOURCE_DIR}/backends
    )
    # dwmapi: imgui_impl_win32 links it with #pragma comment(lib), which MinGW ignores
    target_link_libraries(imgui PUBLIC d3d9 dwmapi)
endif()


# ======================================================================================================================
# Script Editor
# ======================================================================================================================

if(MIRAGE_SCRIPT_EDITOR)
    # ImGuiColorTextEdit (goossens' fork): the script editor's code editor widget (features/misc/script_editor.cpp):
    # Lua highlighting, line numbers, find and replace, markers. No CMake project: built here against our ImGui, with only
    # the Lua language definition compiled in.
    CPMAddPackage(
            NAME ImGuiColorTextEdit
            GITHUB_REPOSITORY goossens/ImGuiColorTextEdit
            GIT_TAG ${IMGUICOLORTEXTINPUT_GIT_COMMIT}
            DOWNLOAD_ONLY YES
    )
    if(ImGuiColorTextEdit_ADDED)
        add_library(imgui_color_text_edit STATIC ${ImGuiColorTextEdit_SOURCE_DIR}/TextEditor.cpp)
        target_include_directories(imgui_color_text_edit SYSTEM PUBLIC ${ImGuiColorTextEdit_SOURCE_DIR})
        target_compile_definitions(imgui_color_text_edit PUBLIC TEXTEDITOR_INCLUDE_LUA)
        target_link_libraries(imgui_color_text_edit PUBLIC imgui)
    endif()

    # imgui_markdown: Markdown drawn with ImGui. Header only (the implementation is in the header).
    CPMAddPackage(
            NAME imgui_markdown
            GITHUB_REPOSITORY enkisoftware/imgui_markdown
            GIT_TAG ${IMGUI_MARKDOWN_GIT_COMMIT}
            DOWNLOAD_ONLY YES
    )
    if(imgui_markdown_ADDED)
        add_library(imgui_markdown INTERFACE)
        target_include_directories(imgui_markdown SYSTEM INTERFACE ${imgui_markdown_SOURCE_DIR})
        target_link_libraries(imgui_markdown INTERFACE imgui)
    endif()
endif()

# imgui_stdlib: ImGui::InputText for std::string (ImReflect and VisualNodeSystem use it)
add_library(imgui_stdlib STATIC ${imgui_SOURCE_DIR}/misc/cpp/imgui_stdlib.cpp)
target_include_directories(imgui_stdlib SYSTEM PUBLIC ${imgui_SOURCE_DIR}/misc/cpp)
target_link_libraries(imgui_stdlib PUBLIC imgui)

if (MIRAGE_KISMET_EDITOR)
    # VisualNodeSystem: the Kismet editor's node graph (features/misc/kismet_editor.cpp). Its own CMake project sets
    # global flags and builds its own ImGui, so it is built here against ours, without the execution-flow nodes.
    CPMAddPackage(
            NAME VisualNodeSystem
            GITHUB_REPOSITORY Azzinoth/VisualNodeSystem
            GIT_TAG ${VISUAL_NODE_SYSTEM_GIT_COMMIT}
            DOWNLOAD_ONLY YES
    )
    if(VisualNodeSystem_ADDED)
        set(_vns ${VisualNodeSystem_SOURCE_DIR})
        # VisualNodeSystem.cpp includes a version header its build generates
        execute_process(COMMAND ${CMAKE_COMMAND}
                -D PROJECT_VERSION_PREFIX=VISUAL_NODE_SYSTEM_ -D PROJECT_VERSION_MAJOR=0 -D PROJECT_VERSION_MINOR=3
                -D PROJECT_VERSION_PATCH=0 -D PROJECT_VERSION_DIR=${_vns}/VersionInfo
                -P ${_vns}/VersionInfo/UpdateProjectVersion.cmake)
        add_library(visual_node_system STATIC
                ${_vns}/VisualNodeSystem.cpp ${_vns}/GroupComment.cpp ${_vns}/VisualNodeFactory.cpp
                ${_vns}/VisualNode.cpp ${_vns}/VisualNodeSocket.cpp ${_vns}/VisualNodeCore.cpp
                ${_vns}/SubSystems/TextInputPopup.cpp
                ${_vns}/SubSystems/VisualNodeArea/VisualNodeArea.cpp
                ${_vns}/SubSystems/VisualNodeArea/VisualNodeAreaLogic.cpp
                ${_vns}/SubSystems/VisualNodeArea/VisualNodeAreaInput.cpp
                ${_vns}/SubSystems/VisualNodeArea/VisualNodeAreaRendering.cpp
                ${_vns}/StandardNodes/BoundaryNodes/SocketMirrorNode.cpp
                ${_vns}/StandardNodes/BoundaryNodes/LinkNode/LinkNode.cpp
                ${_vns}/StandardNodes/BoundaryNodes/SubAreaNode/SubAreaNode.cpp
                ${_vns}/StandardNodes/BoundaryNodes/SubAreaNode/SubAreaInputNode.cpp
                ${_vns}/StandardNodes/BoundaryNodes/SubAreaNode/SubAreaOutputNode.cpp
                ${_vns}/ThirdParty/jsoncpp/json_reader.cpp
                ${_vns}/ThirdParty/jsoncpp/json_value.cpp
                ${_vns}/ThirdParty/jsoncpp/json_writer.cpp
        )
        target_include_directories(visual_node_system SYSTEM PUBLIC ${_vns} ${_vns}/ThirdParty)
        target_include_directories(visual_node_system PRIVATE ${_vns}/ThirdParty/jsoncpp)
        target_link_libraries(visual_node_system PUBLIC imgui imgui_stdlib)
        target_compile_definitions(visual_node_system PUBLIC IMGUI_DEFINE_MATH_OPERATORS)   # Its headers use ImVec2's operators
        target_compile_definitions(visual_node_system PRIVATE NOMINMAX)                     # It includes windows.h
        target_compile_options(visual_node_system PRIVATE $<$<CXX_COMPILER_ID:MSVC,Clang>:-w>)   # Third-party warnings
    endif()
endif()


# IconFontCppHeaders: ICON_FA_* names for Font Awesome 6's codepoints (the font is embedded by cmake/Fonts.cmake)
CPMAddPackage(
        NAME IconFontCppHeaders
        GITHUB_REPOSITORY juliettef/IconFontCppHeaders
        GIT_TAG ${ICONFONTCPPHEADERS_GIT_COMMIT}
        DOWNLOAD_ONLY YES
)
if(IconFontCppHeaders_ADDED)
    add_library(icon_font_headers INTERFACE)
    target_include_directories(icon_font_headers SYSTEM INTERFACE ${IconFontCppHeaders_SOURCE_DIR})
endif()

# ImReflect: ImGui inputs drawn for a struct from its members (IMGUI_REFLECT(Type, a, b) then ImReflect::Input). Its
# single header bundles visit_struct and magic_enum; std::string members need ImGui's imgui_stdlib, built here.
CPMAddPackage(
        NAME ImReflect
        GITHUB_REPOSITORY Sven-vh/ImReflect
        GIT_TAG ${IMREFLECT_GIT_COMMIT}
        DOWNLOAD_ONLY YES
)
if(ImReflect_ADDED)
    add_library(imreflect INTERFACE)
    target_include_directories(imreflect SYSTEM INTERFACE ${ImReflect_SOURCE_DIR}/single_header)
    target_link_libraries(imreflect INTERFACE imgui imgui_stdlib)
endif()

# imgui-flame-graph: a flame graph widget (profiling)
if(MIRAGE_PROFILING)
    CPMAddPackage(
            NAME imgui_flame_graph
            GITHUB_REPOSITORY bwrsandman/imgui-flame-graph
            GIT_TAG ${IMGUI_FLAMEGRAPH_GIT_COMMIT}
            DOWNLOAD_ONLY YES
    )
    if(imgui_flame_graph_ADDED)
        add_library(imgui_flame_graph STATIC ${imgui_flame_graph_SOURCE_DIR}/imgui_widget_flamegraph.cpp)
        target_include_directories(imgui_flame_graph SYSTEM PUBLIC ${imgui_flame_graph_SOURCE_DIR})
        target_link_libraries(imgui_flame_graph PUBLIC imgui)
        target_compile_definitions(imgui_flame_graph PRIVATE IMGUI_DEFINE_MATH_OPERATORS)   # It uses ImVec2's + and -
    endif()
endif()

# imgui_club: ImGui extras by its author; the memory editor among them. Header only.
CPMAddPackage(
        NAME imgui_club
        GITHUB_REPOSITORY ocornut/imgui_club
        GIT_TAG ${IMGUI_CLUB_GIT_COMMIT}
        DOWNLOAD_ONLY YES
)
if(imgui_club_ADDED)
    add_library(imgui_club INTERFACE)
    target_include_directories(imgui_club SYSTEM INTERFACE ${imgui_club_SOURCE_DIR})
    target_link_libraries(imgui_club INTERFACE imgui)
endif()