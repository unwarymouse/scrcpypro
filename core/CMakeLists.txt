add_library(scrcpy_core STATIC
    include/sp/DeviceRecord.h
    include/sp/DeviceStore.h
    include/sp/Discovery.h
    include/sp/IVideoSurface.h
    include/sp/SessionOptions.h
    include/sp/Settings.h
    include/sp/Version.h
    include/sp/VideoFrame.h
    include/sp/adb/AdbClient.h
    include/sp/adb/AdbParse.h
    include/sp/net/Socket.h
    include/sp/protocol/Constants.h
    include/sp/protocol/ControlMessage.h
    include/sp/protocol/DeviceMessage.h
    include/sp/protocol/FrameHeader.h
    include/sp/session/ExternalSession.h
    include/sp/session/ServerDeployer.h
    include/sp/video/Decoder.h
    include/sp/video/FrameMailbox.h
    include/sp/video/VideoStreamReader.h
    src/DeviceRecord.cpp
    src/DeviceStore.cpp
    src/Discovery.cpp
    src/JsonFile.cpp
    src/JsonFile.h
    src/SessionOptions.cpp
    src/Settings.cpp
    src/VideoFrame.cpp
    src/adb/AdbClient.cpp
    src/adb/AdbParse.cpp
    src/net/Socket.cpp
    src/protocol/Constants.cpp
    src/protocol/ControlMessage.cpp
    src/protocol/DeviceMessage.cpp
    src/protocol/FrameHeader.cpp
    src/session/ExternalSession.cpp
    src/session/ServerDeployer.cpp
    src/video/Decoder.cpp
    src/video/FrameMailbox.cpp
    src/video/VideoStreamReader.cpp
)
target_include_directories(scrcpy_core PUBLIC include)
target_link_libraries(scrcpy_core PUBLIC Qt6::Core Qt6::Gui Qt6::Network Qt6::Concurrent FFmpeg::FFmpeg)
if(WIN32)
    target_link_libraries(scrcpy_core PUBLIC ws2_32)
endif()
