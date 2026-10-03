# Qt Widgets layer. It has no sources yet and CMake refuses a STATIC library without any,
# so it starts as an INTERFACE library; the first task that adds a ui/src/*.cpp turns this
# into add_library(scrcpy_ui STATIC <sources>) with target_include_directories(PUBLIC include)
# and PUBLIC links.
add_library(scrcpy_ui INTERFACE)
target_link_libraries(scrcpy_ui INTERFACE Qt6::Widgets Qt6::OpenGLWidgets scrcpy_core)
