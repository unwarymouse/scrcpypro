# Qt Widgets layer (namespace sp::ui): theme, fonts, console, toasts, tray, video view, sidebar, main window.
# Keep the source list alphabetical (parallel tasks add to it; merges stay a plain union).
# Shaders and the app icon are embedded through resources/ui.qrc (AUTORCC); VideoView and Theme
# call Q_INIT_RESOURCE(ui) because the linker drops an unreferenced resource object from a static library.
add_library(scrcpy_ui STATIC
    include/sp/ui/AdbTasks.h
    include/sp/ui/AppController.h
    include/sp/ui/AudioOutput.h
    include/sp/ui/AppPaths.h
    include/sp/ui/ConsoleWidget.h
    include/sp/ui/DeviceDirectory.h
    include/sp/ui/DeviceOptionsDialog.h
    include/sp/ui/DeviceRow.h
    include/sp/ui/DualSessionPage.h
    include/sp/ui/ExternalSessionManager.h
    include/sp/ui/FloatingSessionWindow.h
    include/sp/ui/Fonts.h
    include/sp/ui/FrameMapper.h
    include/sp/ui/HidKeyMap.h
    include/sp/ui/KeyMap.h
    include/sp/ui/LayoutDialog.h
    include/sp/ui/MainWindow.h
    include/sp/ui/NativeSessionManager.h
    include/sp/ui/OptionsPanel.h
    include/sp/ui/PairDialog.h
    include/sp/ui/SessionTab.h
    include/sp/ui/SettingsDialog.h
    include/sp/ui/Sidebar.h
    include/sp/ui/StatsOverlay.h
    include/sp/ui/Theme.h
    include/sp/ui/Toast.h
    include/sp/ui/TrayController.h
    include/sp/ui/VideoView.h
    include/sp/ui/WirelessSwitcher.h
    include/sp/ui/YuvToRgb.h
    resources/ui.qrc
    src/AdbTasks.cpp
    src/AppController.cpp
    src/AudioOutput.cpp
    src/AppPaths.cpp
    src/ConsoleWidget.cpp
    src/DeviceDirectory.cpp
    src/DeviceOptionsDialog.cpp
    src/DeviceRow.cpp
    src/DualSessionPage.cpp
    src/ExternalSessionManager.cpp
    src/FloatingSessionWindow.cpp
    src/Fonts.cpp
    src/FrameMapper.cpp
    src/HidKeyMap.cpp
    src/KeyMap.cpp
    src/LayoutDialog.cpp
    src/MainWindow.cpp
    src/NativeSessionManager.cpp
    src/OptionsPanel.cpp
    src/PairDialog.cpp
    src/SessionTab.cpp
    src/SettingsDialog.cpp
    src/Sidebar.cpp
    src/StatsOverlay.cpp
    src/Theme.cpp
    src/Toast.cpp
    src/TrayController.cpp
    src/VideoView.cpp
    src/WirelessSwitcher.cpp
    src/YuvToRgb.cpp
)
target_include_directories(scrcpy_ui PUBLIC include)
target_link_libraries(scrcpy_ui PUBLIC Qt6::Widgets Qt6::OpenGLWidgets Qt6::Multimedia scrcpy_core)
