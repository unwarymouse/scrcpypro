add_library(scrcpy_core STATIC
    include/sp/IVideoSurface.h
    include/sp/Version.h
    include/sp/VideoFrame.h
    include/sp/net/Socket.h
    src/VideoFrame.cpp
    src/net/Socket.cpp
)
target_include_directories(scrcpy_core PUBLIC include)
target_link_libraries(scrcpy_core PUBLIC Qt6::Core Qt6::Network Qt6::Concurrent FFmpeg::FFmpeg)
if(WIN32)
    target_link_libraries(scrcpy_core PUBLIC ws2_32)
endif()
