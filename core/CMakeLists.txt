add_library(scrcpy_core STATIC
    include/sp/IVideoSurface.h
    include/sp/SessionOptions.h
    include/sp/Version.h
    include/sp/VideoFrame.h
    src/SessionOptions.cpp
    src/VideoFrame.cpp
)
target_include_directories(scrcpy_core PUBLIC include)
target_link_libraries(scrcpy_core PUBLIC Qt6::Core Qt6::Network Qt6::Concurrent FFmpeg::FFmpeg)
