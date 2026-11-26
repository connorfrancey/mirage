include_guard(GLOBAL)

message(STATUS "Mirage: configuring diagnostics dependencies")

if(MIRAGE_WITH_TRACY)

    CPMAddPackage(
            NAME Tracy
            GITHUB_REPOSITORY wolfpld/tracy
            GIT_TAG v0.15.0
            OPTIONS
                "TRACY_ENABLE ON"
                "TRACY_ON_DEMAND ON"
                "TRACY_NO_EXIT OFF"
    )

endif()

# Crash handling can use a separate platform-specific implementation.
# Keep the implementation independent of the profiling dependency.