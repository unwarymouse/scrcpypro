# Qt Widgets layer: theme, fonts, console, toasts, tray, video view, main window.
# Keep the source list alphabetical (parallel tasks add to it; merges stay a plain union).
add_library(scrcpy_ui STATIC
    include/sp/ui/ConsoleWidget.h
    include/sp/ui/DeviceRow.h
    include/sp/ui/Fonts.h
    include/sp/ui/SettingsDialog.h
    include/sp/ui/Sidebar.h
    include/sp/ui/Theme.h
    include/sp/ui/Toast.h
    include/sp/ui/TrayController.h
    src/ConsoleWidget.cpp
    src/DeviceRow.cpp
    src/Fonts.cpp
    src/SettingsDialog.cpp
    src/Sidebar.cpp
    src/Theme.cpp
    src/Toast.cpp
    src/TrayController.cpp
)
target_include_directories(scrcpy_ui PUBLIC include)
target_link_libraries(scrcpy_ui PUBLIC Qt6::Widgets Qt6::OpenGLWidgets scrcpy_core)
