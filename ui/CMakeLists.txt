# Qt Widgets layer: theme, fonts, console, toasts, tray, video view, main window.
# Keep the source list alphabetical (parallel tasks add to it; merges stay a plain union).
add_library(scrcpy_ui STATIC
    include/sp/ui/ConsoleWidget.h
    include/sp/ui/Fonts.h
    include/sp/ui/Theme.h
    include/sp/ui/Toast.h
    include/sp/ui/TrayController.h
    src/ConsoleWidget.cpp
    src/Fonts.cpp
    src/Theme.cpp
    src/Toast.cpp
    src/TrayController.cpp
# Qt Widgets layer (namespace sp::ui). Shaders are embedded through resources/ui.qrc (AUTORCC);
# VideoView calls Q_INIT_RESOURCE(ui) because the linker drops an unreferenced resource object
# from a static library.
add_library(scrcpy_ui STATIC
    include/sp/ui/FrameMapper.h
    include/sp/ui/KeyMap.h
    include/sp/ui/VideoView.h
    include/sp/ui/YuvToRgb.h
    src/FrameMapper.cpp
    src/KeyMap.cpp
    src/VideoView.cpp
    src/YuvToRgb.cpp
    resources/ui.qrc
)
target_include_directories(scrcpy_ui PUBLIC include)
target_link_libraries(scrcpy_ui PUBLIC Qt6::Widgets Qt6::OpenGLWidgets scrcpy_core)
