# FindFFmpeg
# ----------
# Provides the INTERFACE target FFmpeg::FFmpeg (libavcodec, libavformat, libavutil, libswscale).
#
# SP_THIRD_PARTY_DIR (cache, PATH) is the folder holding the downloaded SDKs (ffmpeg/,
# platform-tools-<os>/, scrcpy-server/; see docs/research/toolchain.md). It is resolved here, the
# first project module to run, and BundleTools.cmake and the tests reuse it. Default:
#   1. <source>/third_party when it contains ffmpeg/ (the main checkout),
#   2. else $ENV{SCRCPY_PRO_THIRD_PARTY} (git worktrees share the main checkout's downloads; never
#      junction third_party/ into a worktree),
#   3. else empty: a Windows configure stops with a message naming both options.
#
# Windows: FFMPEG_ROOT points at a shared FFmpeg build with include/, lib/*.lib and bin/*.dll.
#          It defaults to ${SP_THIRD_PARTY_DIR}/ffmpeg when that directory exists.
#          FFMPEG_BIN_DIR (cache) is set to ${FFMPEG_ROOT}/bin for tests and deployment.
# Elsewhere (FFMPEG_ROOT empty): pkg-config.

if(NOT SP_THIRD_PARTY_DIR)   # unset, or left empty by an earlier configure that failed
    set(_sp_third_party "")
    if(IS_DIRECTORY "${CMAKE_SOURCE_DIR}/third_party/ffmpeg")
        set(_sp_third_party "${CMAKE_SOURCE_DIR}/third_party")
    elseif(DEFINED ENV{SCRCPY_PRO_THIRD_PARTY} AND NOT "$ENV{SCRCPY_PRO_THIRD_PARTY}" STREQUAL "")
        file(TO_CMAKE_PATH "$ENV{SCRCPY_PRO_THIRD_PARTY}" _sp_third_party)
    endif()
    set(SP_THIRD_PARTY_DIR "${_sp_third_party}" CACHE PATH
        "Downloaded SDKs (ffmpeg/, platform-tools-<os>/, scrcpy-server/)" FORCE)
    unset(_sp_third_party)
endif()
if(SP_THIRD_PARTY_DIR)
    # Absolute and forward slashes: the tests embed it in a C string literal.
    file(TO_CMAKE_PATH "${SP_THIRD_PARTY_DIR}" _sp_third_party)
    get_filename_component(_sp_third_party "${_sp_third_party}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
    set(SP_THIRD_PARTY_DIR "${_sp_third_party}" CACHE PATH
        "Downloaded SDKs (ffmpeg/, platform-tools-<os>/, scrcpy-server/)" FORCE)
    unset(_sp_third_party)
    if(NOT IS_DIRECTORY "${SP_THIRD_PARTY_DIR}")
        message(FATAL_ERROR "SP_THIRD_PARTY_DIR=${SP_THIRD_PARTY_DIR} is not a directory")
    endif()
elseif(WIN32 AND NOT FFMPEG_ROOT)
    message(FATAL_ERROR
        "Third-party SDKs not found. Either download them into ${CMAKE_SOURCE_DIR}/third_party "
        "(see docs/research/toolchain.md), or, in a git worktree, set the environment variable "
        "SCRCPY_PRO_THIRD_PARTY to the main checkout's third_party folder (for example "
        "$env:SCRCPY_PRO_THIRD_PARTY = 'Q:\\claude_code\\scrcpy_pro\\third_party') or pass "
        "-DSP_THIRD_PARTY_DIR=<dir>. Never junction third_party/ into a worktree.")
endif()

if(WIN32 AND NOT DEFINED FFMPEG_ROOT AND SP_THIRD_PARTY_DIR AND IS_DIRECTORY "${SP_THIRD_PARTY_DIR}/ffmpeg")
    set(FFMPEG_ROOT "${SP_THIRD_PARTY_DIR}/ffmpeg" CACHE PATH "FFmpeg root (include/, lib/, bin/)")
endif()

include(FindPackageHandleStandardArgs)

if(FFMPEG_ROOT)
    find_path(FFMPEG_INCLUDE_DIR libavcodec/avcodec.h
        PATHS "${FFMPEG_ROOT}/include" NO_DEFAULT_PATH)
    set(_ffmpeg_required_vars FFMPEG_INCLUDE_DIR)
    set(_ffmpeg_libraries "")
    foreach(_component IN ITEMS avcodec avformat avutil swscale)
        find_library(FFMPEG_${_component}_LIBRARY NAMES ${_component}
            PATHS "${FFMPEG_ROOT}/lib" NO_DEFAULT_PATH)
        list(APPEND _ffmpeg_required_vars FFMPEG_${_component}_LIBRARY)
        list(APPEND _ffmpeg_libraries "${FFMPEG_${_component}_LIBRARY}")
    endforeach()
    set(FFMPEG_BIN_DIR "${FFMPEG_ROOT}/bin" CACHE PATH "Directory holding the FFmpeg runtime DLLs")

    find_package_handle_standard_args(FFmpeg REQUIRED_VARS ${_ffmpeg_required_vars})

    if(FFmpeg_FOUND AND NOT TARGET FFmpeg::FFmpeg)
        add_library(FFmpeg::FFmpeg INTERFACE IMPORTED)
        set_target_properties(FFmpeg::FFmpeg PROPERTIES
            INTERFACE_INCLUDE_DIRECTORIES "${FFMPEG_INCLUDE_DIR}"
            INTERFACE_LINK_LIBRARIES "${_ffmpeg_libraries}")
    endif()
    unset(_ffmpeg_required_vars)
    unset(_ffmpeg_libraries)
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavcodec libavformat libavutil libswscale)

    find_package_handle_standard_args(FFmpeg REQUIRED_VARS FFMPEG_LIBRARIES)

    if(FFmpeg_FOUND AND NOT TARGET FFmpeg::FFmpeg)
        add_library(FFmpeg::FFmpeg INTERFACE IMPORTED)
        set_target_properties(FFmpeg::FFmpeg PROPERTIES
            INTERFACE_LINK_LIBRARIES PkgConfig::FFMPEG)
    endif()
endif()
