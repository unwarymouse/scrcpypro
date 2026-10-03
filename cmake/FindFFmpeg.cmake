# FindFFmpeg
# ----------
# Provides the INTERFACE target FFmpeg::FFmpeg (libavcodec, libavformat, libavutil, libswscale).
#
# Windows: FFMPEG_ROOT points at a shared FFmpeg build with include/, lib/*.lib and bin/*.dll.
#          It defaults to <source>/third_party/ffmpeg when that directory exists.
#          FFMPEG_BIN_DIR (cache) is set to ${FFMPEG_ROOT}/bin for tests and deployment.
# Elsewhere (FFMPEG_ROOT empty): pkg-config.

if(NOT DEFINED FFMPEG_ROOT AND EXISTS "${CMAKE_SOURCE_DIR}/third_party/ffmpeg")
    set(FFMPEG_ROOT "${CMAKE_SOURCE_DIR}/third_party/ffmpeg" CACHE PATH "FFmpeg root (include/, lib/, bin/)")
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
