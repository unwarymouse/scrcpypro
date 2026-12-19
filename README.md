# scrcpy pro

<p align="center"><img src="docs/screenshot.png" width="720" alt="scrcpy pro mirroring a phone in a tab, with the device sidebar on the left"></p>

A desktop app (C++20, Qt 6) that lists, remembers and connects Android devices over adb and
mirrors each one inside its own tab. It is a native client for the stock scrcpy-server 3.3.4:
the app pushes the server to the device, decodes the video with FFmpeg, draws it with OpenGL
(QPainter when OpenGL is unavailable), and forwards touch, scroll, keys and clipboard to the
device. H.264 has been tested on a real phone and H.265 with captured fixtures. AV1 works only in
external windows and is untested; in-app tabs refuse it. A device can also be opened in an external
scrcpy window, like the Python launcher this app replaces.

Version 0.3.2 (phases 1–4 of the plan, plus the UHID keyboard, audio and hardware decoding in tabs). Windows 10 x64 is the main platform. The Linux build
compiles and passes its tests in WSL (Ubuntu 24.04); see below.

## Features

- **Sidebar:** Detect (F5) and the device list. Each row shows the model or nickname, the endpoint,
  Android version, battery and whether a session is live. A right-click menu offers Connect,
  Connect in external window, Disconnect, Rename…, Take Screenshot… (`adb exec-out screencap`),
  Copy 'adb connect' command, Switch USB → Wi-Fi (adb tcpip), Disconnect ADB, Forget device and
  Options override…, which edits a remembered device's nickname, *Auto-connect on startup*,
  *Auto-mirror on startup* (an in-app tab opens once the startup Detect finds it online) and, with
  *Use custom options for this device*, its own scrcpy options instead of the sidebar's.
  You can also type an IP and port under *Manual connection*.
- **Pair new device…:** pairs an Android 11+ phone over Wi-Fi. On the phone open Settings →
  Developer options → Wireless debugging → *Pair device with pairing code*, then type the shown
  address and 6-digit code. The app runs `adb pair` and then `adb connect` (connect port 5555 by
  default; if that fails, enter the port from the Wireless debugging screen and press Connect).
  The paired device is remembered. The console shows each command with the code masked.
- **scrcpy options:** stay awake, show touches, turn screen off, clipboard sync, power off on close,
  force wireless adb, bitrate, max size, codec, view only, hardware decoding, forward audio, UHID keyboard, max fps, rotation, crop,
  auto-reconnect, recording. Fullscreen, always on top and borderless apply to
  external windows only. Force Wireless ADB (on by default) mirrors a USB device over Wi-Fi in tabs
  too: the app reads the phone's Wi-Fi address, runs `adb tcpip 5555` and `adb connect <ip>:5555`,
  remembers that endpoint for the device and opens the tab on it, so the cable is free (e.g. for
  Godot); every step is in the console, and if one fails the tab mirrors over USB. AV1 is
  external-only too.
- **Session tabs:** one tab per device. The tab has a toolbar (Detach, Home, Back, Recents, Power,
  Screen on/off, Vol −, Vol +, Rotate, Shot, Record, Keys, Full, Stats; tooltips explain each, and
  in a narrow window the last ones move into the » menu) above the video, which
  is letterboxed to keep the device's aspect ratio. While a session is not streaming, the tab shows
  "Deploying…", "Connecting…", "Reconnecting (attempt n/3)…", or an error with Retry and Close.
  Sessions in tabs reconnect automatically, USB and wireless, up to 3 tries. External windows
  reconnect wireless sessions only. Session tabs can be dragged into any order (the Console stays
  first); a middle click closes one. *Detach* (or a double click on the tab) moves the device into
  its own window, the session carrying on; that window's close button or *Dock* puts it back as
  the first tab after the Console. F11 in a detached window makes that window full screen.
  *Stats* shows a one-line overlay in the video's top-left corner, refreshed every second:
  `488x1080 · 29.9 fps · 1.21 Mbps · 0 skipped · attempt 0`.
- **Layout… (dual pane):** the button above *Stay Awake* switches between *Single pane* (a tab per
  phone) and *Dual pane*: two phones of your choice side by side in one tab, titled e.g.
  `T807D / Pixel 8 Pro`, each with its buttons on its outer side. *Apply* connects a picked phone that
  is not mirrored yet; further phones keep their own tabs. Typing goes to the phone clicked last.
  Closing the tab disconnects both. *Detach* takes one phone out and *Dock* puts it back. The choice
  is remembered.
- **Input in the video:**

  | Input | Sends |
  |---|---|
  | Left button | finger |
  | Ctrl or Shift + left button | second finger at the mirrored point (pinch/rotate) |
  | Right button | Back (or screen on) |
  | Middle button | Home |
  | Back side button | app switch |
  | Forward side button | notification panel |
  | Wheel | scroll |
  | Keys and text | forwarded to the device |
  | Ctrl+V | pastes the PC clipboard on the device |

  With clipboard sync on, text copied on the device lands on the PC clipboard.
- **Screenshots:** the tab's Shot (screenshot) button saves the last decoded frame as a PNG. Files go to
  the Screenshots folder from Settings, or to Pictures if none is set, and a save dialog asks for
  the name.
- **Console tab:** every adb command, server line and state change, coloured per session.
- **Settings (⚙):** UI and log fonts, word wrap, adb/scrcpy path overrides, screenshot and
  recording folders, restart the adb server on launch, minimize to tray.
- **Tray icon**, and the window remembers its geometry.

## Hotkeys

| Key | Action |
|---|---|
| F5 | Detect devices (anywhere in the window) |
| F6 | Connect the selected device or the typed address (anywhere in the window) |
| F11 | Full screen. The current session tab gets the whole screen. |
| Ctrl+W | Close the current session tab (stops its session) |
| Middle click on a tab | Close that session tab (stops its session) |
| Double click on a tab | Detach that session into its own window |
| Ctrl+Alt+Esc | Release keyboard capture |
| Esc | Leave full screen (only while keyboard capture is off) |

Keyboard capture is **on** by default. While the video has focus, every key goes to the device,
including F11 and Ctrl+W. Press Ctrl+Alt+Esc or the *Keys* toggle first, then the
application shortcuts work again. When you enter full screen with capture on, a hint shows for
4 s.

## Audio

Tick *Forward Audio* before connecting and the device's sound plays on the PC, in tabs and in
external windows. It needs Android 11 or newer; on an older device the tab says so and mirrors
without sound. The device's own speaker is silent while it is mirrored. A tab gets a *Mute* button
for the PC side. The sound travels as Opus (48 kHz stereo, about 0.13 Mbit/s) and is decoded in the
tab. About 60 ms of it wait in the PC's output; the tab plays up to 0.5 % faster or slower to hold
that level, because the device and the PC run on separate clocks. A recording made in a tab with
*Forward Audio* on holds the sound as a second track.

## Physical keyboard (UHID)

By default a tab injects Android key events and text, which covers ASCII and little else. With
*Physical Keyboard (UHID)* ticked, the tab (like an external window) creates a simulated USB
keyboard on the device instead and sends it the physical keys you press. Every key and shortcut
then reaches the device (Alt+Tab, Ctrl+A, Win+…), and the device turns keys into characters with
its own layout. Set that layout once on the phone: Settings → System → Keyboard → Physical
keyboard. Key repeat is the device's. Ctrl+V still pastes the PC clipboard. It needs input, so
View Only sessions do not get the keyboard. While it is connected Android may hide the on-screen
keyboard.

## External-window mode

Tick *Open in external scrcpy window* in the sidebar, or pick *Connect in external window* from a
row's menu, and the device runs in a stock `scrcpy` process instead of a tab. Its output goes to
the console. This mode needs a scrcpy binary, which the bundle does not include. The app looks for
it in this order: the Settings override, next to `scrcpy_pro.exe`, the old launcher's folder
`D:\apps\scrcpy`, then `scrcpy` on `PATH`. It records with scrcpy's own `--record`.

## Recording

Tick *Record session to file…* before connecting (the file is asked for up front; cancelling
aborts the connect), or press *Record* in a session tab's toolbar at any time. Tabs write the video
stream as it arrives, without re-encoding, into `.mkv` (default) or `.mp4`, chosen by the file
extension. While recording the button reads "⏺ REC" in red and the toolbar shows "REC <file>".
After each reconnect a new file `<name>-reconnectN.<ext>` is started, in tabs and external windows
alike (never over an existing file: `-reconnectN-2` and so on). A device set to auto-mirror with
recording on records to the suggested name in the record folder, without a dialog at startup. A recording started mid-stream asks the device for a key frame and begins there. With
*Forward Audio* on the sound is recorded too, as an Opus track. A device rotation mid-recording stays in one file: the new size travels in the stream;
the file header keeps the first size, and some players show the rotated part scaled to it.

## Configuration

| File | Contents |
|---|---|
| `%LOCALAPPDATA%\scrcpy_pro\settings.json` | options, window geometry, fonts, paths, behaviour |
| `%LOCALAPPDATA%\scrcpy_pro\devices.json` | remembered devices (keyed by hardware serial, with endpoints, nickname and per-device option overrides) |

On Linux the folder is `~/.config/scrcpy_pro/`. On the first run, when `devices.json` does not
exist yet, the app imports the known devices of the old Python launcher. It reads
`D:\apps\scrcpy\scrcpy_gui_settings.json`, or a `scrcpy_gui_settings.json` next to the exe. The
import runs once.

A device is remembered the first time a session to it connects (for a tab, on its first frame).
After that, Detect runs `adb connect` on it automatically. *Forget device* removes it.

The app uses the adb next to the exe (`adb\adb.exe` in the bundle) unless Settings overrides it.
With *Restart the adb server on launch* on (the default), startup runs `adb kill-server` /
`start-server` once. That ends any other program's adb connections, for example another scrcpy.

## Build prerequisites

See [docs/research/toolchain.md](docs/research/toolchain.md) for exact versions, install commands
and gotchas. In short:

| | Windows | Linux |
|---|---|---|
| Compiler | MSVC (Visual Studio 2026, `vcvars64.bat`) | GCC |
| Build tools | CMake ≥ 3.21 (bundled with VS), Ninja | CMake ≥ 3.21, Ninja, pkg-config |
| Qt 6 (Core, Network, Concurrent, Widgets, OpenGLWidgets, Multimedia, Test) | 6.10.3 at `C:\Qt\6.10.3\msvc2022_64` | distro Qt ≥ 6.4 |
| FFmpeg (avcodec, avformat, avutil, swscale) | n8.1.3 LGPL shared in `third_party/ffmpeg` | distro FFmpeg ≥ 6.1 |

`third_party/` (not in git, see [third_party/README.md](third_party/README.md)) also holds
`platform-tools-windows/`, `platform-tools-linux/` (adb 37.0.1) and
`scrcpy-server/scrcpy-server-v3.3.4`. The build copies adb and the server next to the exe.

The code must stay within the API floor of Qt 6.4 and FFmpeg 6.1, even though Windows builds
with newer versions.

## Build and test (Windows)

From PowerShell (not Git Bash), in the repository root:

```powershell
pwsh ./build.ps1                        # configure + build + run all tests (release)
pwsh ./build.ps1 -Config debug          # same with the debug preset
pwsh ./build.ps1 -NoTest                # configure + build only
pwsh ./build.ps1 -TestFilter smoke      # run only the tests matching a regex (ctest -R)
pwsh ./build.ps1 -QtDir C:\Qt\6.9.1\msvc2022_64   # another Qt (or $env:SCRCPY_PRO_QT_DIR / $env:QTDIR)
```

`build.ps1` finds Visual Studio (any edition, or the Build Tools, with the C++ x64 tools) with
`vswhere`, and uses the CMake bundled with it, else the one on `PATH`. Without `-QtDir` it takes
`C:\Qt\6.10.3\msvc2022_64`, else the newest `C:\Qt\6.*\msvc*_64`.

Build trees go to `build/win-release` and `build/win-debug`. The app is
`build/win-release/app/scrcpy_pro.exe`, with `adb/` and `scrcpy-server/` beside it. Tests run
under ctest headless (`QT_QPA_PLATFORM=offscreen`) with a timeout. They get the Qt and FFmpeg DLL
folders on `PATH`, and each one writes its QtTest log to
`build/win-release/Testing/logs/<test>.txt`. Read that file when a test fails.

Two tests need a real phone and skip unless `SCRCPY_PRO_DEVICE` is set:

```powershell
# core pipeline: one ScrcpySession against the phone
$env:SCRCPY_PRO_DEVICE = '<phone-ip>:5555'; pwsh ./build.ps1 -TestFilter device_integration

# the whole app on the real windowing platform (run the exe directly; ctest forces offscreen)
$env:PATH = "C:\Qt\6.10.3\msvc2022_64\bin;$PWD\third_party\ffmpeg\bin;$env:PATH"
$env:QT_QPA_PLATFORM = 'windows'; $env:SCRCPY_PRO_DEVICE = '<phone-ip>:5555'
.\build\win-release\tests\gui_live_test.exe
```

`gui_live_test` saves its window and tab grabs, a screenshot and the console text to
`build/win-release/Testing/logs/gui_live_*`. Each device test sends one Back key press, and
`gui_live_test` also sends one Home press.

To check a build without opening a window, run the app with `--self-test`. It prints the
version and exits 0. `--audio-test` opens the PC's audio output the way a tab does, plays 0.2 s of
silence and prints how it went. The exe is a GUI-subsystem program, so capture its output explicitly:

```powershell
$env:PATH = "C:\Qt\6.10.3\msvc2022_64\bin;$PWD\third_party\ffmpeg\bin;$env:PATH"
.\build\win-release\app\scrcpy_pro.exe --self-test | Out-String    # 0.3.2
```

## Deploy (Windows)

```powershell
pwsh ./build.ps1                   # build first
pwsh ./tools/deploy_windows.ps1    # -> dist/scrcpy_pro-<version>-win64/ and dist/scrcpy_pro-<version>-win64.zip
```

The folder holds everything the app needs: the exe, `adb/`, `scrcpy-server/`, the Qt runtime
(windeployqt), the FFmpeg DLLs, the VC++ runtime, `LICENSE`, `THIRD_PARTY_NOTICES.txt` and
`licenses/`. The script runs `--self-test` with `PATH=C:\Windows\System32;C:\Windows` before it
zips. It refuses to overwrite a bundle whose adb server is still running. If that happens, run
`dist\scrcpy_pro-<version>-win64\adb\adb.exe kill-server` first.

## Linux

Built and tested in WSL on Ubuntu 24.04 (GCC 13.3, Qt 6.4.2, FFmpeg 6.1.1): all 23 test suites
pass and the installed app answers `--self-test`. The GUI has not been used against a phone on
Linux yet.

```bash
tools/linux/setup_apt.sh          # build dependencies with sudo (list: tools/linux/packages.txt)
tools/linux/setup_rootless.sh     # or without sudo: unpacks the same .debs into ~/scrcpy_pro-sysroot
tools/linux/build.sh              # configure + build + all tests + install into build/linux/install
tools/linux/build.sh --no-test    # or: --filter <ctest regex>
tools/linux/run.sh                # start the app
tools/linux/package.sh            # -> dist/scrcpy_pro-<version>-linux-x64.tar.gz
```

From Windows, `pwsh ./tools/linux/build_wsl.ps1 -Distro <name> [-Setup apt|rootless]` runs the same
inside WSL. A checkout on a Windows drive (`/mnt/...`) is copied to `~/scrcpy_pro-linux` and built
there, because building on the Windows drive is slow.

Ubuntu 24.04 has Qt 6.4.2 and FFmpeg 6.1. That is the API floor the code keeps to. The build
stages `third_party/platform-tools-linux/adb` and the server next to the binary, and
`cmake --install` puts the app in `lib/scrcpy_pro/`. The tarball is unsigned and does not contain
Qt or FFmpeg: install `libqt6widgets6 libqt6openglwidgets6 libqt6network6 libqt6multimedia6 libavcodec60
libavformat60 libswscale7`, extract it and start `./run.sh`. `./install_launcher.sh` in the extracted
folder adds a launcher with the app icon to the desktop menu (it writes
`~/.local/share/applications/scrcpy_pro.desktop` and the icons under `~/.local/share/icons/hicolor/`).

With Qt older than 6.5 the tests cannot run on the `offscreen` platform: a window holding the
OpenGL video view crashes there (Qt bug, in `QPlatformBackingStore::rhiFlush`). `build.sh`
therefore runs them on `xcb` when Qt is older than 6.5, on the current display (WSLg's `:0`) or
under `xvfb-run`.

## Known limitations

- Audio plays on the PC's default output only (no device choice, no volume slider). Nobody has
  listened to it yet: the tests confirm that the Pixel's sound arrives at the right rate, decodes,
  reaches the output and lands in recordings, not how it sounds. When a tab closes, the console
  says how long it played, how often the output ran dry and how much was dropped.
- A static screen shows 0 fps. Android sends frames only when the screen changes, so the Stats
  counter drops to 0 on an idle screen. That is not an error.
- Pairing works with a pairing code only, not with a QR code.
- UHID keyboard: the host's CapsLock/NumLock state is matched at connect on Windows only, and the
  keyboard LEDs do not follow the device. On Windows, AltGr reaches the device as Ctrl + right Alt.
- Decoding is in software (FFmpeg on the CPU) unless *Hardware Decoding* is ticked. With it the
  graphics card decodes (D3D11VA or DXVA2 on Windows, VAAPI on Linux) and each picture is copied
  back to memory for drawing, so the gain is CPU load at high resolutions, not latency. The console
  says which decoder a tab got; without a usable GPU decoder it is software. VAAPI is untested (WSL
  has none). The console also lists the available in-app decoders at startup.
- AV1 is not available in tabs.

## Layout

| Path | Contents |
|---|---|
| `CMakeLists.txt`, `CMakePresets.json` | project, options, presets `win-msvc-release`, `win-msvc-debug`, `linux-release` |
| `cmake/` | `FindFFmpeg.cmake` (`FFmpeg::FFmpeg`), `BundleTools.cmake` (adb + server beside the exe) |
| `build.ps1` | Windows: vcvars64 + CMake preset + build + ctest |
| `core/` | static lib `scrcpy_core` (Qt Core/Network/Concurrent + FFmpeg): adb driver, discovery, device store, settings, wire protocol, decoder, server deployer, session; headers in `core/include/sp/` |
| `ui/` | lib `scrcpy_ui` (Qt Widgets/OpenGLWidgets): main window, sidebar, console, video view, session tab, app controller; headers in `ui/include/sp/ui/` |
| `app/` | the `scrcpy_pro` executable |
| `tests/` | one Qt Test executable per area (`sp_add_test` in `tests/CMakeLists.txt`), fakes (`fake_adb.py`, `fake_scrcpy_server.py`, `fake_scrcpy_bin.py`) and captured fixtures |
| `tools/` | `deploy_windows.ps1`, `linux/` (setup, build, run and package scripts), fixture capture scripts |
| `third_party/` | FFmpeg, platform-tools and scrcpy-server (not in git) |
| `docs/` | design spec, implementation plan, research notes |

## License

Apache License 2.0, see [LICENSE](LICENSE). FFmpeg (LGPL) and Qt are linked dynamically; see
[THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt).
