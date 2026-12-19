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
server="$(sed -n 's/.*kServerVersion = "\([0-9.]*\)".*/\1/p' "$src/core/include/sp/Version.h")"
[ -n "$version" ] && [ -n "$server" ] || { echo "no kAppVersion / kServerVersion in core/include/sp/Version.h" >&2; exit 1; }
# cmake/BundleTools.cmake skips what third_party/ lacks (only a configure-time STATUS line): a bundle
# without its adb or server would still pack, so check like tools/deploy_windows.ps1 does.
missing=()
for rel in lib/scrcpy_pro/adb/adb lib/scrcpy_pro/adb/NOTICE.txt "lib/scrcpy_pro/scrcpy-server/scrcpy-server-v$server" \
           share/doc/scrcpy_pro/LICENSE share/doc/scrcpy_pro/THIRD_PARTY_NOTICES.txt \
           share/doc/scrcpy_pro/licenses/LGPL-3.0.txt share/doc/scrcpy_pro/licenses/GPL-3.0.txt \
           share/doc/scrcpy_pro/licenses/Apache-2.0.txt \
           share/icons/hicolor/256x256/apps/scrcpy_pro.png; do
    [ -f "$install/$rel" ] || missing+=("$rel")
done
if [ ${#missing[@]} -gt 0 ]; then
    printf 'missing in %s (is third_party/ complete? platform-tools-linux/, scrcpy-server/; then rerun build.sh):\n' "$install" >&2
    printf '  %s\n' "${missing[@]}" >&2
    exit 1
fi
# The name comes from the sources, the binary from the last build: like deploy_windows.ps1, refuse a
# build that is older than the version it would be packed as.
reported="$(source "$here/env.sh"; "$install/lib/scrcpy_pro/scrcpy_pro" --self-test)" || true
if [ "$reported" != "$version" ]; then
    echo "the installed app reports version '$reported', the sources say '$version': rerun tools/linux/build.sh" >&2
    exit 1
fi
name="scrcpy_pro-$version-linux-x64"
stage="$(mktemp -d)"
trap 'rm -rf "$stage"' EXIT
mkdir "$stage/$name"
cp -a "$install/." "$stage/$name/"
cp "$here/run.sh" "$here/env.sh" "$here/install_launcher.sh" "$stage/$name/"
chmod +x "$stage/$name/run.sh" "$stage/$name/install_launcher.sh"
mkdir -p "$src/dist"
tar -C "$stage" -czf "$src/dist/$name.tar.gz" "$name"
echo "packed $src/dist/$name.tar.gz ($(du -h "$src/dist/$name.tar.gz" | cut -f1))"
