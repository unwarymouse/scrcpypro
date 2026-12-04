#!/usr/bin/env bash
# Packs the install tree made by build.sh into dist/scrcpy_pro-<version>-linux-x64.tar.gz
# (unsigned; needs the distro's Qt 6 and FFmpeg at run time). Start it with ./run.sh.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
src="$(cd "$here/../.." && pwd)"
tree="$src"
[[ "$src" == /mnt/* ]] && tree="${SP_LINUX_TREE:-$HOME/scrcpy_pro-linux}"
install="$tree/build/linux/install"
[ -x "$install/lib/scrcpy_pro/scrcpy_pro" ] || { echo "run tools/linux/build.sh first" >&2; exit 1; }
version="$(sed -n 's/.*kAppVersion = "\([0-9.]*\)".*/\1/p' "$src/core/include/sp/Version.h")"
name="scrcpy_pro-$version-linux-x64"
stage="$(mktemp -d)"
trap 'rm -rf "$stage"' EXIT
mkdir "$stage/$name"
cp -a "$install/." "$stage/$name/"
cp "$here/run.sh" "$here/env.sh" "$stage/$name/"
chmod +x "$stage/$name/run.sh"
mkdir -p "$src/dist"
tar -C "$stage" -czf "$src/dist/$name.tar.gz" "$name"
echo "packed $src/dist/$name.tar.gz ($(du -h "$src/dist/$name.tar.gz" | cut -f1))"
