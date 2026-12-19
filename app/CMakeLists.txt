qt_add_executable(scrcpy_pro WIN32 src/main.cpp)
if(WIN32)
    target_sources(scrcpy_pro PRIVATE scrcpy_pro.rc)
    # The RC dependency scan sees #include lines only, not the ICON file: without this a new
    # scrcpy_pro.ico (tools/make_icon.py) left the old icon in the exe until a clean build.
    set_source_files_properties(scrcpy_pro.rc PROPERTIES OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/scrcpy_pro.ico")
endif()
target_link_libraries(scrcpy_pro PRIVATE scrcpy_ui)

# The app finds adb/ and scrcpy-server/ beside its executable, so the install tree keeps them in one
# app folder: the prefix itself on Windows (a flat bundle, see tools/deploy_windows.ps1), a private
# lib/scrcpy_pro/ elsewhere so adb/ never lands in bin/ beside a system adb.
include(GNUInstallDirs)
if(WIN32)
    set(_sp_default_app_dir ".")
    set(_sp_default_doc_dir ".")
else()
    set(_sp_default_app_dir "${CMAKE_INSTALL_LIBDIR}/scrcpy_pro")
    set(_sp_default_doc_dir "${CMAKE_INSTALL_DOCDIR}")
endif()
set(SP_INSTALL_APP_DIR "${_sp_default_app_dir}" CACHE STRING "Install directory of the executable and its adb/, scrcpy-server/")
set(SP_INSTALL_DOC_DIR "${_sp_default_doc_dir}" CACHE STRING "Install directory of LICENSE and THIRD_PARTY_NOTICES.txt")

install(TARGETS scrcpy_pro RUNTIME DESTINATION "${SP_INSTALL_APP_DIR}")
if(UNIX AND NOT APPLE)
    # The install drops the build tree's RPATH: a Qt or FFmpeg outside the system library folders
    # (a Qt online-installer kit, a private prefix) must stay findable from the installed binary.
    set_target_properties(scrcpy_pro PROPERTIES INSTALL_RPATH_USE_LINK_PATH TRUE)
endif()
install(FILES "${PROJECT_SOURCE_DIR}/LICENSE" "${PROJECT_SOURCE_DIR}/THIRD_PARTY_NOTICES.txt"
        DESTINATION "${SP_INSTALL_DOC_DIR}")
# The licence texts THIRD_PARTY_NOTICES.txt refers to (LGPL-3.0, GPL-3.0, Apache-2.0).
install(DIRECTORY "${PROJECT_SOURCE_DIR}/licenses/" DESTINATION "${SP_INSTALL_DOC_DIR}/licenses"
        FILES_MATCHING PATTERN "*.txt")
if(UNIX AND NOT APPLE)
    # The freedesktop icon theme folders; tools/linux/install_launcher.sh copies them from there.
    foreach(_sp_icon_size 16 24 32 48 64 128 256)
        install(FILES "${PROJECT_SOURCE_DIR}/ui/resources/icons/scrcpy_pro_${_sp_icon_size}.png"
                DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/${_sp_icon_size}x${_sp_icon_size}/apps"
                RENAME scrcpy_pro.png)
    endforeach()
endif()

include(BundleTools)
sp_bundle_tools(scrcpy_pro "${SP_INSTALL_APP_DIR}")
