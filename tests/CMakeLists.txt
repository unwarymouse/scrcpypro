# One Qt Test executable per test file, run by ctest headless with a timeout.
#
#   sp_add_test(<name> <src>... [UI])
#
# Links Qt6::Test + scrcpy_core (+ scrcpy_ui with UI), defines TESTS_DIR="<abs path of tests/>",
# TESTS_PYTHON="<python interpreter>" (sys.executable of find_program(SP_PYTHON NAMES python3 python);
# runs the fake adb/scrcpy scripts) and
# SP_THIRD_PARTY_DIR="<abs path of the SDK downloads>" (see cmake/FindFFmpeg.cmake), and sets QT_QPA_PLATFORM=offscreen (a missing platform plugin hangs forever) plus, on Windows,
# PATH = Qt bin + FFMPEG_BIN_DIR + the configure-time PATH so the DLLs resolve, and
# QT_QPA_FONTDIR = the Windows font folder.

add_custom_target(test_all
    COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure --timeout 180
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    USES_TERMINAL)

# offscreen everywhere, except Qt < 6.5 on Linux: there a QOpenGLWidget in a window crashes the
# offscreen platform (QPlatformBackingStore::rhiFlush without OpenGL), so tools/linux/build.sh
# passes xcb and a display.
set(SP_TEST_QPA_PLATFORM "offscreen" CACHE STRING "QT_QPA_PLATFORM the tests run with")
set(SP_TEST_ENVIRONMENT "QT_QPA_PLATFORM=${SP_TEST_QPA_PLATFORM}")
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

find_program(SP_PYTHON NAMES python3 python)
if(NOT SP_PYTHON)
    message(FATAL_ERROR "The tests need a Python 3 interpreter (python3 or python on PATH, or -DSP_PYTHON=<exe>)")
endif()
# TESTS_PYTHON is the interpreter itself, not what PATH found: python3.exe here can be a launcher
# (Python install manager / Store alias under WindowsApps) that starts the real interpreter as a
# child, so a graceful stop or a kill reaches the launcher instead of the fake script.
execute_process(COMMAND "${SP_PYTHON}" -c "import sys; print(sys.executable)"
    RESULT_VARIABLE _sp_python_result OUTPUT_VARIABLE _sp_python_exe ERROR_QUIET
    OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT _sp_python_result EQUAL 0 OR _sp_python_exe STREQUAL "")
    message(FATAL_ERROR "${SP_PYTHON} did not run (${_sp_python_result}); pass -DSP_PYTHON=<python 3 exe>")
endif()
file(TO_CMAKE_PATH "${_sp_python_exe}" SP_TESTS_PYTHON)
message(STATUS "Tests run Python as ${SP_TESTS_PYTHON}")
unset(_sp_python_result)
unset(_sp_python_exe)

function(sp_add_test name)
    cmake_parse_arguments(PARSE_ARGV 1 arg "UI" "" "")
    add_executable(${name} ${arg_UNPARSED_ARGUMENTS})
    target_link_libraries(${name} PRIVATE Qt6::Test scrcpy_core)
    if(arg_UI)
        target_link_libraries(${name} PRIVATE scrcpy_ui)
    endif()
    target_compile_definitions(${name} PRIVATE TESTS_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
        TESTS_PYTHON="${SP_TESTS_PYTHON}" SP_THIRD_PARTY_DIR="${SP_THIRD_PARTY_DIR}")
    # QtTest writes its log to a file under the build tree. Two reasons: on this machine a QtTest
    # exe whose stdout is a pipe (ctest) prints nothing at all, so failures were invisible; and
    # discovery_test fails only when QtTest writes to that pipe (3/3 repro, cause not yet understood).
    # Read build/<preset>/Testing/logs/<name>.txt after a failure.
    set(_log_dir "${CMAKE_BINARY_DIR}/Testing/logs")
    file(MAKE_DIRECTORY "${_log_dir}")
    add_test(NAME ${name} COMMAND ${name} -o "${_log_dir}/${name}.txt,txt")
    set_tests_properties(${name} PROPERTIES TIMEOUT 120 ENVIRONMENT "${SP_TEST_ENVIRONMENT}")
    add_dependencies(test_all ${name})
endfunction()

sp_add_test(smoke_test smoke_test.cpp)
sp_add_test(session_options_test session_options_test.cpp)
sp_add_test(protocol_test protocol_test.cpp)
sp_add_test(hid_keyboard_test hid_keyboard_test.cpp)
sp_add_test(adb_test adb_test.cpp)
sp_add_test(decoder_test decoder_test.cpp)
sp_add_test(recorder_test recorder_test.cpp)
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
sp_add_test(main_window_test main_window_test.cpp UI)
sp_add_test(scrcpy_session_test scrcpy_session_test.cpp)
sp_add_test(device_integration_test device_integration_test.cpp)
sp_add_test(session_tab_test session_tab_test.cpp UI)
sp_add_test(pair_dialog_test pair_dialog_test.cpp UI)
sp_add_test(device_options_dialog_test device_options_dialog_test.cpp UI)
sp_add_test(layout_dialog_test layout_dialog_test.cpp UI)
# Gated live GUI test (SCRCPY_PRO_DEVICE + the real QPA: run the exe directly, see the file).
sp_add_test(gui_live_test gui_live_test.cpp UI)
target_compile_definitions(gui_live_test PRIVATE SP_TEST_LOG_DIR="${CMAKE_BINARY_DIR}/Testing/logs")
