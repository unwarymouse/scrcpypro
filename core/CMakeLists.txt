add_library(scrcpy_core STATIC
    include/sp/IVideoSurface.h
    include/sp/Version.h
    include/sp/VideoFrame.h
    include/sp/adb/AdbClient.h
    include/sp/adb/AdbParse.h
    src/VideoFrame.cpp
    src/adb/AdbClient.cpp
    src/adb/AdbParse.cpp
)
target_include_directories(scrcpy_core PUBLIC include)
target_link_libraries(scrcpy_core PUBLIC Qt6::Core Qt6::Network Qt6::Concurrent FFmpeg::FFmpeg)
