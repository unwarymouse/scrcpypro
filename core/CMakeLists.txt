add_library(scrcpy_core STATIC
    include/sp/DeviceRecord.h
    include/sp/DeviceStore.h
    include/sp/IVideoSurface.h
    include/sp/SessionOptions.h
    include/sp/Settings.h
    include/sp/Version.h
    include/sp/VideoFrame.h
    src/DeviceRecord.cpp
    src/DeviceStore.cpp
    src/JsonFile.cpp
    src/JsonFile.h
    src/SessionOptions.cpp
    src/Settings.cpp
    src/VideoFrame.cpp
)
target_include_directories(scrcpy_core PUBLIC include)
target_link_libraries(scrcpy_core PUBLIC Qt6::Core Qt6::Network Qt6::Concurrent FFmpeg::FFmpeg)
