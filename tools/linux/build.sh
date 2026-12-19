#!/usr/bin/env bash
# Linux: configure + build + run all tests, then install into build/linux/install.
#   tools/linux/build.sh [--no-test] [--filter <ctest regex>]
# Dependencies: setup_apt.sh (sudo) or setup_rootless.sh (no sudo). A checkout on a Windows drive
# (/mnt/...) is slow to build on, so it is copied to $SP_LINUX_TREE (default ~/scrcpy_pro-linux)
# and built there. The SDK downloads come from ./third_party, or from $SCRCPY_PRO_THIRD_PARTY when it
# is set (a git worktree has no third_party/ of its own).
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
src="$(cd "$here/../.." && pwd)"
source "$here/env.sh"

run_tests=1
filter=""
while [ $# -gt 0 ]; do
    case "$1" in
        --no-test) run_tests=0 ;;
        --filter) filter="$2"; shift ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
    shift
done

tree="$src"
third_party="$src/third_party"
if [ -n "${SCRCPY_PRO_THIRD_PARTY:-}" ]; then
    third_party="$(cd "$SCRCPY_PRO_THIRD_PARTY" && pwd)"   # a wrong path stops here, with its name
fi
if [[ "$src" == /mnt/* ]]; then
    tree="${SP_LINUX_TREE:-$HOME/scrcpy_pro-linux}"
    mkdir -p "$tree"
    rsync -a --delete --exclude '/build*/' --exclude '/third_party/' --exclude '/reference/' \
        --exclude '/dist/' --exclude '/.git/' --exclude '/.superpowers/' --exclude '/.claude/' "$src/" "$tree/"
    # Only what the Linux bundle stages: the server and the Linux adb (FFmpeg and Qt are system packages).
    sdks="$third_party"
    third_party="$tree/third_party"
    mkdir -p "$third_party"
    for dir in scrcpy-server platform-tools-linux; do
        [ -d "$sdks/$dir" ] && rsync -a --delete "$sdks/$dir/" "$third_party/$dir/"
    done
    chmod +x "$third_party/platform-tools-linux/adb" 2>/dev/null || true
fi

# Qt < 6.5 crashes on the offscreen platform as soon as a window holds a QOpenGLWidget, so the
# tests then need a real X display: the current one (WSLg's :0 when DISPLAY is unset) or xvfb-run.
qpa=offscreen
ctest_prefix=()
qt_version="$(pkg-config --modversion Qt6Core 2>/dev/null || echo 6.5)"
if [ "$(printf '%s
' "$qt_version" 6.5 | sort -V | head -1)" != 6.5 ]; then
    [ -z "${DISPLAY:-}" ] && [ -S /tmp/.X11-unix/X0 ] && export DISPLAY=:0
    if [ -n "${DISPLAY:-}" ]; then
        qpa=xcb
    elif command -v xvfb-run > /dev/null; then
        qpa=xcb
        ctest_prefix=(xvfb-run -a)
    else
        echo "warning: Qt $qt_version without a display: the suites that create a video view will crash (install xvfb)" >&2
    fi
fi

cd "$tree"
args=(-S . -B build/linux -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$tree/build/linux/install")
args+=(-DSP_TEST_QPA_PLATFORM="$qpa")
# lib/, where package.sh and run.sh look: the default is lib64/ on Fedora and openSUSE.
args+=(-DSP_INSTALL_APP_DIR=lib/scrcpy_pro)
[ -d "$third_party" ] && args+=(-DSP_THIRD_PARTY_DIR="$third_party")
cmake "${args[@]}"
cmake --build build/linux

if [ "$run_tests" = 1 ]; then
    ctest_args=(--test-dir build/linux --output-on-failure --timeout 180)
    [ -n "$filter" ] && ctest_args+=(-R "$filter")
    "${ctest_prefix[@]}" ctest "${ctest_args[@]}"
fi

rm -rf build/linux/install   # else a file that is no longer installed (an older server) stays and gets packed
cmake --install build/linux > /dev/null
echo "built $tree/build/linux (installed into build/linux/install)"
