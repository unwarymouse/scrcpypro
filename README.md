# scrcpy pro

A desktop app (C++20, Qt 6) that lists, remembers and connects Android devices over adb and
mirrors each one inside its own tab. It is a native client for the stock scrcpy-server 3.3.4:
video is decoded with FFmpeg and drawn with OpenGL, and touch, keys and clipboard are forwarded
to the device. It can also launch an external scrcpy window as a fallback.

**Status:** phase 1 in progress (repository skeleton, build script and smoke test are in place).

## Build prerequisites

See [docs/research/toolchain.md](docs/research/toolchain.md) for exact versions, install commands
and gotchas. In short:

| | Windows | Linux |
|---|---|---|
| Compiler | MSVC (Visual Studio 2026, `vcvars64.bat`) | GCC |
| Build tools | CMake ≥ 3.21 (bundled with VS), Ninja | CMake ≥ 3.21, Ninja, pkg-config |
| Qt 6 (Core, Network, Concurrent, Widgets, OpenGLWidgets, Test) | 6.10.3 at `C:\Qt\6.10.3\msvc2022_64` | distro Qt ≥ 6.4 |
| FFmpeg (avcodec, avformat, avutil, swscale) | n8.1.3 LGPL shared in `third_party/ffmpeg` | distro FFmpeg ≥ 6.1 |

The code must stay within the API floor of Qt 6.4 and FFmpeg 6.1, even though Windows builds
with newer versions.

## Build and test

Windows, from PowerShell (not Git Bash), in the repository root:

```powershell
pwsh ./build.ps1                        # configure + build + run all tests (release)
pwsh ./build.ps1 -Config debug          # same with the debug preset
pwsh ./build.ps1 -NoTest                # configure + build only
pwsh ./build.ps1 -TestFilter smoke      # run only the tests matching a regex (ctest -R)
```

Build trees go to `build/win-release` and `build/win-debug`. Tests run under ctest headless
(`QT_QPA_PLATFORM=offscreen`) with a timeout, and get the Qt and FFmpeg DLL folders on `PATH`.

Linux:

```bash
cmake --preset linux-release && cmake --build build/linux-release && ctest --preset linux-release
```

To check a build without opening a window, run the app with `--self-test`; it prints the
version and exits 0. The exe is a GUI-subsystem program, so capture its output explicitly:

```powershell
$env:PATH = "C:\Qt\6.10.3\msvc2022_64\bin;$PWD\third_party\ffmpeg\bin;$env:PATH"
.\build\win-release\app\scrcpy_pro.exe --self-test | Out-String    # 0.1.0
```

## Layout

| Path | Contents |
|---|---|
| `CMakeLists.txt`, `CMakePresets.json` | project, options, presets `win-msvc-release`, `win-msvc-debug`, `linux-release` |
| `cmake/FindFFmpeg.cmake` | `FFmpeg::FFmpeg` from `FFMPEG_ROOT` (Windows import libs) or pkg-config (Linux) |
| `build.ps1` | Windows: vcvars64 + CMake preset + build + ctest |
| `core/` | static lib `scrcpy_core` (Qt Core/Network/Concurrent + FFmpeg): adb driver, device store, settings, wire protocol, decoder, session; headers in `core/include/sp/` |
| `ui/` | lib `scrcpy_ui` (Qt Widgets/OpenGLWidgets): main window, sidebar, console, video view, session tab; headers in `ui/include/sp/ui/` |
| `app/` | the `scrcpy_pro` executable |
| `tests/` | one Qt Test executable per area (`sp_add_test` in `tests/CMakeLists.txt`), fakes and captured fixtures |
| `tools/` | fixture capture and deployment scripts |
| `third_party/` | FFmpeg, platform-tools and scrcpy-server (not in git; see `third_party/README.md`) |
| `docs/` | design spec, implementation plan, research notes |

## License

Apache License 2.0, see [LICENSE](LICENSE). FFmpeg (LGPL) and Qt are linked dynamically.
