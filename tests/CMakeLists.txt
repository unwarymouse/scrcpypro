# One Qt Test executable per test file, run by ctest headless with a timeout.
#
#   sp_add_test(<name> <src>... [UI])
#
# Links Qt6::Test + scrcpy_core (+ scrcpy_ui with UI), defines TESTS_DIR="<abs path of tests/>",
# and sets QT_QPA_PLATFORM=offscreen (a missing platform plugin hangs forever) plus, on Windows,
# PATH = Qt bin + FFMPEG_BIN_DIR + the configure-time PATH so the DLLs resolve, and
# QT_QPA_FONTDIR = the Windows font folder.

add_custom_target(test_all
    COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure --timeout 180
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    USES_TERMINAL)

set(SP_TEST_ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
if(WIN32)
    file(TO_NATIVE_PATH "${QT6_INSTALL_PREFIX}/${QT6_INSTALL_BINS}" _qt_bin_dir)
    file(TO_NATIVE_PATH "${FFMPEG_BIN_DIR}" _ffmpeg_bin_dir)
    # ENVIRONMENT is a ;-list, so the semicolons inside PATH must be escaped.
    string(REPLACE ";" "\\;" _escaped_path "${_qt_bin_dir};${_ffmpeg_bin_dir};$ENV{PATH}")
    list(APPEND SP_TEST_ENVIRONMENT "PATH=${_escaped_path}")
    # The offscreen platform looks for fonts in <Qt>/lib/fonts (absent) and warns on the first text
    # it draws; point it at the system fonts so UI tests are quiet and render real Consolas/Arial.
    file(TO_CMAKE_PATH "$ENV{WINDIR}/Fonts" _win_fonts)
    list(APPEND SP_TEST_ENVIRONMENT "QT_QPA_FONTDIR=${_win_fonts}")
endif()

function(sp_add_test name)
    cmake_parse_arguments(PARSE_ARGV 1 arg "UI" "" "")
    add_executable(${name} ${arg_UNPARSED_ARGUMENTS})
    target_link_libraries(${name} PRIVATE Qt6::Test scrcpy_core)
    if(arg_UI)
        target_link_libraries(${name} PRIVATE scrcpy_ui)
    endif()
    target_compile_definitions(${name} PRIVATE TESTS_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME ${name} COMMAND ${name})
    set_tests_properties(${name} PROPERTIES TIMEOUT 120 ENVIRONMENT "${SP_TEST_ENVIRONMENT}")
    add_dependencies(test_all ${name})
endfunction()

sp_add_test(smoke_test smoke_test.cpp)
sp_add_test(session_options_test session_options_test.cpp)
sp_add_test(protocol_test protocol_test.cpp)
sp_add_test(adb_test adb_test.cpp)
sp_add_test(decoder_test decoder_test.cpp)
sp_add_test(socket_test socket_test.cpp)
sp_add_test(device_store_test device_store_test.cpp)
sp_add_test(settings_test settings_test.cpp)
sp_add_test(discovery_test discovery_test.cpp)
sp_add_test(external_session_test external_session_test.cpp)
sp_add_test(console_test console_test.cpp UI)
sp_add_test(stream_reader_test stream_reader_test.cpp)
sp_add_test(video_view_test video_view_test.cpp UI)
sp_add_test(sidebar_test sidebar_test.cpp UI)
sp_add_test(server_deployer_test server_deployer_test.cpp)
