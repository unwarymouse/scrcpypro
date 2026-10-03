qt_add_executable(scrcpy_pro WIN32 src/main.cpp)
target_link_libraries(scrcpy_pro PRIVATE scrcpy_ui)
