# ======================================================================================================================
# Platform
# ======================================================================================================================

# Mirror's Edge is a 32-bit Windows process
#if(NOT WIN32)
#    message(FATAL_ERROR "${PROJECT_NAME} is Windows-only.")
#endif()
#if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
#    message(FATAL_ERROR "Mirror's Edge is 32-bit. Use an x86 toolchain/preset (cmake -A Win32 / x86-debug).")
#endif()

set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>") # static CRT

option(MIRAGE_USE_LLD "Link Windows MSVC targets with LLVM lld-link when available" ON)
if(MSVC AND MIRAGE_USE_LLD AND NOT CMAKE_TOOLCHAIN_FILE)
    find_program(MIRAGE_LLD_LINK NAMES lld-link lld-link.exe)
    if(MIRAGE_LLD_LINK)
        set(CMAKE_LINKER "${MIRAGE_LLD_LINK}" CACHE FILEPATH "Linker" FORCE)
        set(CMAKE_LINKER_TYPE LLD)
        # lld-link does not use MSVC incremental .ilk files; disable /INCREMENTAL in Debug to avoid warnings
        foreach(_flags CMAKE_EXE_LINKER_FLAGS_DEBUG CMAKE_SHARED_LINKER_FLAGS_DEBUG CMAKE_MODULE_LINKER_FLAGS_DEBUG)
            if(DEFINED ${_flags})
                string(REGEX REPLACE "/[Ii][Nn][Cc][Rr][Ee][Mm][Ee][Nn][Tt][Aa][Ll](:[Yy][Ee][Ss])?" "/INCREMENTAL:NO" ${_flags} "${${_flags}}")
            endif()
        endforeach()
        message(STATUS "mirage: using lld-link (${MIRAGE_LLD_LINK})")
    else()
        message(WARNING "mirage: MIRAGE_USE_LLD=ON but lld-link was not found on PATH; falling back to link.exe")
    endif()
endif()
