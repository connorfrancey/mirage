include_guard(GLOBAL)

message(STATUS "Mirage: configuring scripting dependencies")

include_guard(GLOBAL)

message(STATUS "Mirage: configuring scripting dependencies")

if(MIRAGE_WITH_LUA)

    CPMAddPackage(
            NAME lua
            GITHUB_REPOSITORY lua/lua
            GIT_TAG v5.5.1
            DOWNLOAD_ONLY YES
    )

endif()

if(MIRAGE_WITH_MONO)
    message(STATUS "Mono integration enabled. Configure the Mono SDK/runtime separately.")
endif()