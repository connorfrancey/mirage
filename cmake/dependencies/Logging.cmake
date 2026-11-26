# =================================================================================================
# Logging: fmt, spdlog, zstd
# =================================================================================================
include_guard(GLOBAL)

if(_need_spdlog)
    # spdlog on a separate fmt: UnrealLib links fmt::fmt too, and spdlog's bundled copy would define the same symbols
    CPMAddPackage(
            NAME fmt
            GITHUB_REPOSITORY fmtlib/fmt
            GIT_TAG ${FMT_VERSION}
            OPTIONS
            "FMT_INSTALL OFF"
            "FMT_TEST OFF"
            "FMT_DOC OFF"
            "FMT_MODULE OFF"
    )
    CPMAddPackage(
            NAME spdlog
            GITHUB_REPOSITORY gabime/spdlog
            GIT_TAG ${SPDLOG_VERSION}
            OPTIONS
            "SPDLOG_INSTALL OFF"
            "SPDLOG_FMT_EXTERNAL ON"
    )

    # zstd: compresses the previous session's log into logs/.old/ (log.cpp) and the TAS's memory snapshots
    # (tas/snapshot.cpp). Built by hand: zstd's own CMake project is large and sets its own runtime-library
    # flags. The target keeps its old name; it has the decompressor too.
    CPMAddPackage(
            NAME zstd
            GITHUB_REPOSITORY facebook/zstd
            GIT_TAG ${ZSTD_VERSION}
            DOWNLOAD_ONLY YES
    )
    if(zstd_ADDED)
        file(GLOB zstd_SOURCES CONFIGURE_DEPENDS
                ${zstd_SOURCE_DIR}/lib/common/*.c
                ${zstd_SOURCE_DIR}/lib/compress/*.c
                ${zstd_SOURCE_DIR}/lib/decompress/*.c
        )
        add_library(zstd_compress STATIC ${zstd_SOURCES})
        target_include_directories(zstd_compress SYSTEM PUBLIC ${zstd_SOURCE_DIR}/lib)
        target_compile_definitions(zstd_compress PRIVATE ZSTD_DISABLE_ASM XXH_NAMESPACE=ZSTD_)
    endif()
endif()