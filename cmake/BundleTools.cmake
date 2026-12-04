# BundleTools
# -----------
# sp_bundle_tools(<target> <install-dir>)
#
# Stages the runtime tools the app looks up next to its executable:
#   <exe dir>/adb/adb(.exe) (+ AdbWinApi.dll, AdbWinUsbApi.dll on Windows)  AdbClient::locateBundledAdb()
#   <exe dir>/scrcpy-server/scrcpy-server-v<ver>                           AppController bundledServerPath()
# once as POST_BUILD copies beside the built <target> and once as install() rules below <install-dir>
# (the directory the executable is installed to), so the build tree and `cmake --install` agree.
#
# The sources come from ${SP_THIRD_PARTY_DIR} (resolved by FindFFmpeg.cmake: <source>/third_party or
# $ENV{SCRCPY_PRO_THIRD_PARTY}; downloaded, not committed; see docs/research/toolchain.md).
# A missing piece is reported at configure time and skipped, so a bare checkout still configures.

# The server version lives in one place: core/include/sp/Version.h (sp::kServerVersion). It is read at
# configure time, so a version bump must re-run the configure step.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/core/include/sp/Version.h")
file(STRINGS "${PROJECT_SOURCE_DIR}/core/include/sp/Version.h" _sp_server_version_line
     REGEX "kServerVersion = \"[0-9.]+\"")
string(REGEX MATCH "\"([0-9.]+)\"" _sp_server_version_match "${_sp_server_version_line}")
if(NOT CMAKE_MATCH_1)
    message(FATAL_ERROR "BundleTools: kServerVersion not found in core/include/sp/Version.h")
endif()
set(SP_SERVER_VERSION "${CMAKE_MATCH_1}")
unset(_sp_server_version_line)
unset(_sp_server_version_match)

# _sp_stage(<target> <install-dir> <subdir> PROGRAMS <files...> FILES <files...>)
# Copies every listed file into <exe dir>/<subdir>/ after each link and installs it to <install-dir>/<subdir>.
function(_sp_stage target install_dir subdir)
    cmake_parse_arguments(PARSE_ARGV 3 arg "" "" "PROGRAMS;FILES")
    set(dest "$<TARGET_FILE_DIR:${target}>/${subdir}")
    if(install_dir STREQUAL ".")
        set(install_dest "${subdir}")   # "./adb" would trip CMP0177 (DESTINATION normalisation)
    else()
        set(install_dest "${install_dir}/${subdir}")
    endif()
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${dest}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${arg_PROGRAMS} ${arg_FILES} "${dest}"
        COMMENT "Staging ${subdir}/ beside ${target}"
        VERBATIM)
    if(arg_PROGRAMS)
        install(PROGRAMS ${arg_PROGRAMS} DESTINATION "${install_dest}")
    endif()
    if(arg_FILES)
        install(FILES ${arg_FILES} DESTINATION "${install_dest}")
    endif()
endfunction()

function(sp_bundle_tools target install_dir)
    if(NOT SP_THIRD_PARTY_DIR)
        message(STATUS "Bundled adb and scrcpy-server: SP_THIRD_PARTY_DIR is empty; nothing staged")
        return()
    endif()
    set(third_party "${SP_THIRD_PARTY_DIR}")

    # adb: the executable, the DLLs it loads, and its licence notice.
    if(WIN32)
        set(tools "${third_party}/platform-tools-windows")
        set(programs "${tools}/adb.exe")
        set(files "${tools}/AdbWinApi.dll" "${tools}/AdbWinUsbApi.dll" "${tools}/NOTICE.txt")
    elseif(APPLE)
        set(tools "${third_party}/platform-tools-darwin")
        set(programs "${tools}/adb")
        set(files "${tools}/NOTICE.txt")
    else()
        set(tools "${third_party}/platform-tools-linux")
        set(programs "${tools}/adb")
        set(files "${tools}/NOTICE.txt")
    endif()
    set(adb_complete TRUE)
    foreach(file IN LISTS programs files)
        if(NOT EXISTS "${file}")
            set(adb_complete FALSE)
        endif()
    endforeach()
    if(adb_complete)
        _sp_stage(${target} "${install_dir}" adb PROGRAMS ${programs} FILES ${files})
    else()
        message(STATUS "Bundled adb: ${tools} incomplete; the app will lack adb/ and fall back to adb on PATH")
    endif()

    # scrcpy-server: the jar (no extension) the app pushes to the device.
    set(server "${third_party}/scrcpy-server/scrcpy-server-v${SP_SERVER_VERSION}")
    if(EXISTS "${server}")
        _sp_stage(${target} "${install_dir}" scrcpy-server FILES "${server}")
    else()
        message(STATUS "Bundled scrcpy-server: ${server} missing; in-app tabs will not start")
    endif()
endfunction()
