include_guard(GLOBAL)

message(STATUS "Mirage: configuring diagnostics dependencies")

# Tracy: profiler client, only with MIRAGE_TRACY (loader/src/core/profile.h). Set up for a DLL injected into the game:
#   TRACY_DELAYED_INIT, TRACY_MANUAL_LIFETIME  started and stopped by the menu (prof::Start/Stop), not by static
#                                              constructors: those run in DllMain under the loader lock, and the
#                                              profiler's threads must be gone before the DLL unloads
#   TRACY_ON_DEMAND                            nothing is collected until the profiler connects
#   TRACY_ONLY_LOCALHOST                       the game doesn't listen on the network
#   TRACY_NO_CRASH_HANDLER                     the menu's own crash logger (diag.cpp) stays the one in charge
#   TRACY_NO_SYSTEM_TRACING                    no ETW (needs admin, and traces the whole system)
#   TRACY_NO_SAMPLING                          no call stack sampling (needs admin, 64-bit only)
if(MIRAGE_TRACY)
    CPMAddPackage(
            NAME tracy
            GITHUB_REPOSITORY wolfpld/tracy
            GIT_TAG ${TRACY_VERSION}
            SYSTEM YES
            OPTIONS
                "TRACY_ENABLE ON"
                "TRACY_DELAYED_INIT ON"
                "TRACY_MANUAL_LIFETIME ON"
                "TRACY_ON_DEMAND ON"
                "TRACY_ONLY_LOCALHOST ON"
                "TRACY_NO_CRASH_HANDLER ON"
                "TRACY_NO_SYSTEM_TRACING ON"
                "TRACY_NO_SAMPLING ON"
                "TRACY_STATIC ON"
    )
    target_link_libraries(${PROJECT_NAME} PRIVATE Tracy::TracyClient)
endif()

# hwinfo: hardware details hw:: (core/hardware.h) doesn't read: RAM modules, disks, mainboard, battery, GPU through
# WMI and DXGI. Only with MIRAGE_PROFILING (the diagnostics framework's system information). Set up for the game:
#   HWINFO_STATIC                 linked into Mirage.dll, no hwinfo DLL next to it
#   HWINFO_GPU_BACKENDS OFF       never loads NVML, CUDA, Level Zero or OpenCL into the game's process
#   HWINFO_CMAKE_BINARY_DIR       its generated pci.ids headers in a folder of its own, not in Mirage's generated/
# Query it off the game and render threads: WMI calls take tens of milliseconds and initialise COM on the caller.
if(MIRAGE_PROFILING)
    CPMAddPackage(
            NAME hwinfo
            GITHUB_REPOSITORY lfreist/hwinfo
            GIT_TAG ${HWINFO_GIT_COMMIT}
            SYSTEM YES
            OPTIONS
                "HWINFO_STATIC ON"
                "HWINFO_SHARED OFF"
                "HWINFO_GPU_BACKENDS OFF"
                "BUILD_TESTING OFF"           # Its tests fetch their own googletest, clashing with ours
                "BUILD_EXAMPLES OFF"
                "HWINFO_CMAKE_BINARY_DIR ${CMAKE_BINARY_DIR}/_hwinfo"
    )
    target_link_libraries(${PROJECT_NAME} PRIVATE lfreist-hwinfo::hwinfo)
endif()

# Crash handling can use a separate platform-specific implementation.
# Keep the implementation independent of the profiling dependency.
