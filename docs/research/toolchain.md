# scrcpy_pro toolchain (Windows 10 + Linux)

Verified 2026-10-03. A throwaway Qt 6 Widgets + FFmpeg program configured, built (Release, Ninja, MSVC), ran, was windeployqt-deployed, and ran again from a deployment folder with a minimal PATH (`C:\Windows\System32;C:\Windows`). All of it worked first time.

## 1. Result summary

| Item | Value |
|---|---|
| Qt | 6.10.3, `C:\Qt\6.10.3\msvc2022_64` (arch `win64_msvc2022_64`), modules: base + qtmultimedia (2.4 GB installed) |
| FFmpeg | `n8.1.3-20260926` (BtbN, LGPL, shared, win64) at `Q:\claude_code\scrcpy_pro\third_party\ffmpeg` |
| avcodec / avformat / avutil / swscale | 62.28.103 / 62.12.103 / 60.26.103 / 9.5.103 |
| Compiler | MSVC 19.51.36248.0 (VS 2026 v145, toolset 14.51.36231), x64 |
| CMake | 4.3.1-msvc1 (VS-bundled) |
| Ninja | 1.13.2 (`%LOCALAPPDATA%\Microsoft\WinGet\Packages\Ninja-build.Ninja_Microsoft.Winget.Source_8wekyb3d8bbwe\ninja.exe`, on PATH) |
| aqtinstall | 3.3.0 (pip) |
| adb | platform-tools 37.0.1 (adb 1.0.41, Version 37.0.1-15733141) |
| scrcpy-server | v3.3.4 |

## 2. Install commands (exactly what was run)

```powershell
pip install aqtinstall                                  # 3.3.0
python -m aqt list-qt windows desktop                   # newest listed: 6.12.0; picked 6.10.3 (latest patch of 6.10)
python -m aqt list-qt windows desktop --arch 6.10.3     # win64_msvc2022_64 is offered
python -m aqt install-qt windows desktop 6.10.3 win64_msvc2022_64 -m qtmultimedia -O C:\Qt
```

Notes: 6.10 installs into `C:\Qt\6.10.3\msvc2022_64`; the existing `C:\Qt\qtcreator-19.0.1` was left alone. QtWidgets, QtNetwork, QtConcurrent are in base. The install took about 40 s (mirror: qt.mirror.constant.com). `qtmultimedia` pulls in qtshadertools automatically. No `install-tool` was needed.

FFmpeg (versioned BtbN autobuild pinning the n8.1.3 tag, not the moving `latest`):

> **2026-10-25 update:** BtbN prunes old autobuild tags; the pinned `autobuild-2026-09-26-13-03` asset is gone (404).
> Use the rolling 8.1-branch asset instead (same library majors avcodec-62 / avformat-62 / avutil-60 / swscale-9 / swresample-6):
> `https://github.com/BtbN/FFmpeg-Builds/releases/download/latest/ffmpeg-n8.1-latest-win64-lgpl-shared-8.1.zip`
> The zip hash below therefore no longer applies; record the hash you downloaded in your own notes if it matters.


```powershell
$u='https://github.com/BtbN/FFmpeg-Builds/releases/download/autobuild-2026-09-26-13-03/ffmpeg-n8.1.3-win64-lgpl-shared-8.1.zip'
curl.exe -L -o ffmpeg.zip $u
Expand-Archive ffmpeg.zip tmp ; Copy-Item tmp\ffmpeg-n8.1.3-win64-lgpl-shared-8.1\* Q:\claude_code\scrcpy_pro\third_party\ffmpeg -Recurse
```

- zip SHA-256: `75CE8E7EA1CF95758D7840666E78342542557D620BDC6B8E95C38C8AAF52C7B8` (80,726,389 bytes)
- `ffmpeg -version` reports `n8.1.3-20260926`; `FFMPEG_VERSION` in `include/libavutil/ffversion.h` is `"n8.1.3-20260926"`.
- Layout: `ffmpeg/{bin,include,lib,doc,presets,LICENSE.txt}`. The import libs are plain `*.lib` (MSVC-compatible, no `.dll.a`); they link fine with `cl`.
- Newer lines exist on the same release page (`n9.0.2-...-9.0.zip`, and `N-xxxxx` master); n8.1.3 was chosen as the newest stable-tag build I judged conservative. Swap the URL (autobuild tag + filename) to move.
- Licence: build is `--enable-version3` without `--enable-gpl`, `--disable-libx264`, `--disable-libx265`: LICENSE.txt is LGPL v3. Shared (DLL) linking only. Native `h264` decoder is present (`avcodec_find_decoder(AV_CODEC_ID_H264)` returns "h264"). Hardware decode (d3d11va/dxva2/nvdec/amf/vpl) is built in.

### FFmpeg DLLs

`ffmpeg/bin` contains: `avcodec-62.dll avdevice-62.dll avfilter-11.dll avformat-62.dll avutil-60.dll swresample-6.dll swscale-9.dll` plus ffmpeg/ffplay/ffprobe.exe.

Minimal ship list (checked with `dumpbin /dependents`; no third-party/mingw runtime DLLs are needed):

```
avcodec-62.dll  avformat-62.dll  avutil-60.dll  swscale-9.dll  swresample-6.dll
```

(`swresample-6.dll` is required by `avcodec-62.dll`. `avdevice`/`avfilter` are not needed unless used.)

## 3. Other staged downloads (`Q:\claude_code\scrcpy_pro\third_party\`)

```
platform-tools-windows\   adb.exe etc. (37.0.1)   from https://dl.google.com/android/repository/platform-tools-latest-windows.zip
                          zip SHA-256 45F4D63113E895EBDE0C90F194099A4676B6AC653BD28D54314A9E022BBC1A99
platform-tools-linux\     adb (ELF) etc. (37.0.1) from https://dl.google.com/android/repository/platform-tools-latest-linux.zip
                          zip SHA-256 D230F13842F60F782A8645F9C813F8F845BF36089EA7289F28C48F17979313F1
scrcpy-server\scrcpy-server-v3.3.4     (jar, no extension)
```

`latest` URLs move: re-hash after re-download if the pinned adb version matters.

### scrcpy-server v3.3.4 hash verification

| Source | SHA-256 |
|---|---|
| Official release asset `scrcpy-server-v3.3.4` (github.com/Genymobile/scrcpy/releases/download/v3.3.4/, 90,980 bytes) | `8588238c9a5a00aa542906b6ec7e6d5541d9ffb9b5d0f6e1bc0e365e2303079e` |
| Published value: GitHub release asset digest API field for `scrcpy-server-v3.3.4` | `8588238c9a5a00aa542906b6ec7e6d5541d9ffb9b5d0f6e1bc0e365e2303079e` |
| Published value: release `SHA256SUMS.txt` line for `scrcpy-server-v3.3.4` | `8588238c9a5a00aa542906b6ec7e6d5541d9ffb9b5d0f6e1bc0e365e2303079e` |
| `D:\apps\scrcpy\scrcpy-server` (and the staged copy) | `8588238c9a5a00aa542906b6ec7e6d5541d9ffb9b5d0f6e1bc0e365e2303079e` |

All four match. Note: the v3.3.4 release *notes body* itself contains no hashes; the published values are in the release's `SHA256SUMS.txt` asset (and GitHub's per-asset digest). `SHA256SUMS.txt.asc` (GPG signature) was not verified.

## 4. Environment variables

None are required globally. For command-line work:

| Variable | Value | Why |
|---|---|---|
| `CMAKE_PREFIX_PATH` (or `-D`) | `C:/Qt/6.10.3/msvc2022_64` | find_package(Qt6) |
| `PATH` (run from the build tree only) | `C:\Qt\6.10.3\msvc2022_64\bin;Q:\claude_code\scrcpy_pro\third_party\ffmpeg\bin` | Qt + FFmpeg DLLs when running an undeployed exe |
| `QT_QPA_PLATFORM` | `offscreen` | headless runs/tests (deploy `plugins\platforms\qoffscreen.dll`, see gotchas) |
| (optional) `FFMPEG_ROOT` CMake cache var | `Q:/claude_code/scrcpy_pro/third_party/ffmpeg` | used by the snippet below |
| `SCRCPY_PRO_THIRD_PARTY` (worktrees only) | `Q:\claude_code\scrcpy_pro\third_party` | becomes the `SP_THIRD_PARTY_DIR` CMake cache var (see below) |

**Worktrees.** The SDK downloads live once, in the main checkout's `third_party\`. A git worktree has no `third_party\`; point it at the shared folder instead: `$env:SCRCPY_PRO_THIRD_PARTY = 'Q:\claude_code\scrcpy_pro\third_party'` for the session, or `setx SCRCPY_PRO_THIRD_PARTY Q:\claude_code\scrcpy_pro\third_party` once (new shells only). `cmake/FindFFmpeg.cmake` resolves the cache var `SP_THIRD_PARTY_DIR` as `<source>\third_party` when it contains `ffmpeg\`, else `$env:SCRCPY_PRO_THIRD_PARTY`, else stops with a message naming both; `build.ps1` passes the env var through as `-DSP_THIRD_PARTY_DIR` and prints the directory it uses. FFmpeg, the bundled adb and server jar, and the device tests all read from it. **Never junction (or symlink) `third_party\` into a worktree**: `git worktree remove --force` follows the junction and deletes the shared downloads (it happened twice).

The MSVC environment comes from `vcvars64.bat`:
`C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat`

CMake (VS bundled): `C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe`

## 5. Working CMake snippet

`CMakeLists.txt` (this is the exact verification project; C++20, Qt Widgets/Multimedia/Network/Concurrent, FFmpeg via direct import libs, no Find module needed):

```cmake
cmake_minimum_required(VERSION 3.21)
project(verify LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
find_package(Qt6 REQUIRED COMPONENTS Widgets Multimedia Network Concurrent)
set(FFMPEG_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ffmpeg" CACHE PATH "FFmpeg root")
add_executable(verify main.cpp)
target_include_directories(verify PRIVATE "${FFMPEG_ROOT}/include")
foreach(c avcodec avformat avutil swscale)
  find_library(FF_${c} NAMES ${c} PATHS "${FFMPEG_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
  target_link_libraries(verify PRIVATE ${FF_${c}})
endforeach()
target_link_libraries(verify PRIVATE Qt6::Widgets Qt6::Multimedia Qt6::Network Qt6::Concurrent)
```

`main.cpp` essentials: FFmpeg headers need `extern "C" { #include <libavcodec/avcodec.h> ... }`; it printed `avcodec_version=4070503 (62.28.103)`, `h264 decoder=h264`, and used QMediaDevices (audio outputs=4), exit code 0.

Configure + build (cmd, one shot; `build.bat`):

```bat
@echo off
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" || exit /b 1
set CM="C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
%CM% -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=cl -DCMAKE_PREFIX_PATH=C:/Qt/6.10.3/msvc2022_64 || exit /b 1
%CM% --build build || exit /b 1
```

(`-DCMAKE_C_COMPILER=cl` is harmless, but CMake warns it is unused when the project is `LANGUAGES CXX` only.) Configure output: `The CXX compiler identification is MSVC 19.51.36248.0`, `Found WrapAtomic`, and a harmless `Could NOT find WrapVulkanHeaders`.

Run undeployed:

```powershell
$env:PATH="C:\Qt\6.10.3\msvc2022_64\bin;Q:\claude_code\scrcpy_pro\third_party\ffmpeg\bin;$env:PATH"
$env:QT_QPA_PLATFORM='offscreen'
.\build\verify.exe
```

## 6. Deployment (windeployqt)

```powershell
New-Item -ItemType Directory deploy ; Copy-Item build\verify.exe deploy\
C:\Qt\6.10.3\msvc2022_64\bin\windeployqt.exe --release --no-translations --no-system-d3d-compiler deploy\verify.exe
# FFmpeg: minimal set (or ffmpeg\bin\*.dll)
foreach($d in 'avcodec-62','avformat-62','avutil-60','swscale-9','swresample-6'){ Copy-Item "Q:\claude_code\scrcpy_pro\third_party\ffmpeg\bin\$d.dll" deploy\ }
```

windeployqt output for this exe: `Qt6Core Qt6Gui Qt6Widgets Qt6Network Qt6Multimedia(+ffmpeg/windows media plugins in multimedia\) Qt6Svg, icuuc.dll, opengl32sw.dll, platforms\qwindows.dll, styles\qmodernwindowsstyle.dll, imageformats, iconengines, tls, networkinformation, generic`, about 210 MB with the ffmpeg DLLs. It ran correctly from the folder with PATH = `C:\Windows\System32;C:\Windows`, both with the default `qwindows` and with `QT_QPA_PLATFORM=offscreen` (after copying `qoffscreen.dll`).

## 7. Gotchas hit

1. **VS 2026 (v145) with Qt `msvc2022_64`: no problem.** The VS 2026 toolset (14.51) is ABI-compatible with the VS 2022 libraries, with the same `msvcp140`/`vcruntime140` redist family. Build and run succeeded with no workaround. If a deployed exe ever complains about the VC runtime, ship the VC++ redistributable.
2. **Qt ships its own FFmpeg 7.1** (`C:\Qt\6.10.3\msvc2022_64\bin\avcodec-61.dll avformat-61.dll avutil-59.dll swscale-8.dll swresample-5.dll`) for its ffmpeg multimedia backend, and windeployqt copies those into the deploy folder. Our FFmpeg 8.1 DLLs have different sonames (62/60/9/6), so both sets coexist side by side without clashes. This was run and confirmed (Qt Multimedia queried audio devices while avcodec-62 was loaded). Do not rename or delete either set. Beware: the Qt `bin` dir on PATH has `avcodec-61`, which is different from the third_party `avcodec-62`; always link against the third_party import libs.
3. **windeployqt does not deploy `qoffscreen.dll`.** Only `qwindows.dll` is deployed. With `QT_QPA_PLATFORM=offscreen` and no offscreen plugin the process does not exit: it stalled (blocked on the "no Qt platform plugin" failure) and had to be killed. Copy `C:\Qt\6.10.3\msvc2022_64\plugins\platforms\qoffscreen.dll` into `deploy\platforms\` for headless tests. Always run test executables with a timeout (`Start-Process ... ; WaitForExit(30000)`).
4. **windeployqt only deploys Qt modules the exe actually imports.** The first verification exe referenced no Multimedia symbols, so MSVC's `/OPT:REF` dropped the import and `Qt6Multimedia.dll` was not deployed. After adding a real `QMediaDevices` call it was deployed (with `multimedia\ffmpegmediaplugin.dll` and `windowsmediaplugin.dll`). This is a non-issue for the real app.
5. **Running `build.bat` from Git Bash fails** (`'build.bat' is not recognized`) because of the MSYS path/cwd handling in `cmd //c`. Run it from PowerShell as `cmd /c ".\build.bat"`.
6. **FFmpeg import libs come from a mingw-w64 (gcc) build** but are `.lib` files that MSVC links fine. `av*.dll` have no dependency on mingw runtime DLLs.
7. The BtbN `latest` tag always moves; pin the `autobuild-YYYY-MM-DD-HH-MM` tag as above. The "-8.1" and "-9.0" suffixed files are release-branch builds; the unsuffixed `N-xxxxx` file is master.
8. A PowerShell `Start-Sleep` followed by checks is blocked by this harness; use background jobs for long waits.
9. `pip` reported a newer version is available (26.2.1); not needed.

## 8. Linux (Ubuntu 24.04)

```bash
sudo apt install build-essential cmake ninja-build pkg-config \
  qt6-base-dev qt6-multimedia-dev \
  libavcodec-dev libavformat-dev libavutil-dev libswscale-dev \
  android-tools-adb
```

Notes:
- Ubuntu 24.04 ships Qt 6.4.2 (`qt6-base-dev`, `qt6-multimedia-dev`) and FFmpeg 6.1.x (`libavcodec60`, `libavformat60`, `libavutil58`, `libswscale7`). The Linux build must therefore compile against older Qt/FFmpeg than the Windows build (Qt 6.10.3 / FFmpeg 8.1): avoid APIs newer than Qt 6.4 and FFmpeg 6.1, or install Qt from aqtinstall (`python -m aqt install-qt linux desktop 6.10.3 linux_gcc_64 -m qtmultimedia`) and point `CMAKE_PREFIX_PATH` at it.
- `qt6-multimedia-dev` on Ubuntu 24.04 pulls in the ffmpeg backend and `libqt6multimedia6`. Qt Widgets/Network/Concurrent are all in `qt6-base-dev`.
- The Ubuntu `ffmpeg` libs are distro builds (LGPL/GPL mixed in the `ffmpeg` binary, but the shared `lib*` packages are LGPL-licensed and dynamically linked).
- `android-tools-adb` provides `adb` (versions older than the staged platform-tools 37.0.1; the staged Linux zip in `third_party\platform-tools-linux\` is the one to bundle).
- Runtime: `libqt6widgets6`, `libqt6multimedia6`, `libavcodec60`, `libavformat60`, `libavutil58`, `libswscale7`; for headless run: `QT_QPA_PLATFORM=offscreen`.

CMake equivalents:

```cmake
find_package(Qt6 REQUIRED COMPONENTS Widgets Multimedia Network Concurrent)
find_package(PkgConfig REQUIRED)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavcodec libavformat libavutil libswscale)
target_link_libraries(app PRIVATE Qt6::Widgets Qt6::Multimedia Qt6::Network Qt6::Concurrent PkgConfig::FFMPEG)
```

(On Windows, replace the pkg-config block with the `find_library` + `FFMPEG_ROOT` block from section 5; the Linux headers are `<libavcodec/avcodec.h>` in both cases.) The Linux `.deb`/AppImage side will need `scrcpy-server-v3.3.4` and the Linux adb from `third_party\`.

### Measured (2026-12-04, WSL2, Ubuntu 24.04.4)

Built with `tools/linux/build.sh`; dependencies from `tools/linux/packages.txt`:
`build-essential cmake ninja-build pkg-config qt6-base-dev libqt6opengl6-dev qt6-multimedia-dev libgl1-mesa-dev
libavcodec-dev libavformat-dev libavutil-dev libswscale-dev python3 xvfb`. `qt6-multimedia-dev` is
needed since 0.3.0 (audio output).

| | Version |
|---|---|
| GCC | 13.3.0 |
| CMake / Ninja | 3.28.3 / 1.11.1 |
| Qt | 6.4.2 |
| FFmpeg | 6.1.1 (libavcodec 60.31.102) |

Result: 23/23 test suites pass; `cmake --install` + `scrcpy_pro --self-test` prints the version.

What it took:
- Source: `MainWindow.cpp` needed `#include <QCoreApplication>` (transitive on Qt 6.10 only); two
  GCC warnings (`closePreservingError` unused on Linux, a copying range-for in a test).
- `FindFFmpeg.cmake` takes `third_party/ffmpeg` only on Windows; elsewhere pkg-config.
- Tests: the fake scrcpy server sets `SO_REUSEADDR` on POSIX (a restarted server rebinds its port);
  font tests pick an installed family instead of Arial; the smoke test wants `ffmpeg/` in the
  third-party folder only on Windows.
- **Qt 6.4 + `offscreen` crashes** in `QPlatformBackingStore::rhiFlush` as soon as a window
  contains a `QOpenGLWidget` (the platform has no OpenGL, Qt 6.4 still switches the window to the
  RHI flush path; fixed in later Qt). The suites therefore run on `xcb` when Qt < 6.5
  (`-DSP_TEST_QPA_PLATFORM=xcb`), on the current display, WSLg's `:0`, or `xvfb-run`. On xcb the
  video view uses real OpenGL (Mesa), so the GL path is tested on Linux. One test step that needs
  exact frame geometry is skipped under a window manager.
- Without sudo: `tools/linux/setup_rootless.sh` downloads the missing .debs with a private apt
  index and unpacks them into `~/scrcpy_pro-sysroot`; `tools/linux/env.sh` points PATH,
  `CMAKE_PREFIX_PATH`, pkg-config (`PKG_CONFIG_SYSROOT_DIR`), `CPATH`, `LIBRARY_PATH`,
  `LD_LIBRARY_PATH` and `QT_PLUGIN_PATH` at it. `-dev` symlinks whose runtime library is already
  installed system-wide dangle after unpacking (pkg-config then picks the static `.a` and the link
  fails), so the script repoints them. Xvfb does not work from such a prefix (its xkbcomp path is
  compiled in); the measured run used WSLg's display.
- `adb connect` to the phone from WSL was not tried (the phone was offline).

## 9. Directory layout produced

```
C:\Qt\6.10.3\msvc2022_64\                         Qt 6.10.3 (base + multimedia)
Q:\claude_code\scrcpy_pro\third_party\ffmpeg\     bin\ include\ lib\ doc\ presets\ LICENSE.txt
Q:\claude_code\scrcpy_pro\third_party\platform-tools-windows\
Q:\claude_code\scrcpy_pro\third_party\platform-tools-linux\
Q:\claude_code\scrcpy_pro\third_party\scrcpy-server\scrcpy-server-v3.3.4
```
