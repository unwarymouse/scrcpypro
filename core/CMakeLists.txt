add_library(scrcpy_core STATIC
    include/sp/DeviceRecord.h
    include/sp/DeviceStore.h
    include/sp/IVideoSurface.h
    include/sp/SessionOptions.h
    include/sp/Version.h
    include/sp/VideoFrame.h
    src/SessionOptions.cpp
    include/sp/protocol/Constants.h
    include/sp/protocol/ControlMessage.h
    include/sp/protocol/DeviceMessage.h
    include/sp/protocol/FrameHeader.h
    include/sp/video/Decoder.h
    include/sp/video/FrameMailbox.h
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
    src/protocol/Constants.cpp
    src/protocol/ControlMessage.cpp
    src/protocol/DeviceMessage.cpp
    src/protocol/FrameHeader.cpp
    include/sp/adb/AdbClient.h
    include/sp/adb/AdbParse.h
    src/adb/AdbClient.cpp
    src/adb/AdbParse.cpp
    src/video/Decoder.cpp
    src/video/FrameMailbox.cpp
)
target_include_directories(scrcpy_core PUBLIC include)
target_link_libraries(scrcpy_core PUBLIC Qt6::Core Qt6::Gui Qt6::Network Qt6::Concurrent FFmpeg::FFmpeg)
    include/sp/net/Socket.h
    src/VideoFrame.cpp
    src/net/Socket.cpp
)
target_include_directories(scrcpy_core PUBLIC include)
target_link_libraries(scrcpy_core PUBLIC Qt6::Core Qt6::Network Qt6::Concurrent FFmpeg::FFmpeg)
if(WIN32)
    target_link_libraries(scrcpy_core PUBLIC ws2_32)
endif()
