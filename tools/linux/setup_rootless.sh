#!/usr/bin/env bash
# The same dependencies without sudo: downloads the .debs that are not installed yet (with their
# dependencies) and unpacks them into a private prefix, $SP_SYSROOT (default ~/scrcpy_pro-sysroot).
# env.sh points the build at that prefix. Remove the directory to undo it.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="${SP_SYSROOT:-$HOME/scrcpy_pro-sysroot}"
mapfile -t pkgs < <(grep -v '^\s*$' "$here/packages.txt" | tr -d '\r')
mkdir -p "$root/debs/partial" "$root/apt/lists/partial" "$root/apt/cache"
# A private package index: the system one may be stale (404s) and refreshing it needs root.
apt=(apt-get -o Debug::NoLocking=1 -o Dir::State::lists="$root/apt/lists" -o Dir::Cache="$root/apt/cache"
     -o Dir::Cache::archives="$root/debs" -o APT::Sandbox::User="$(id -un)")
"${apt[@]}" -qq update
cd "$root/debs"
"${apt[@]}" --print-uris -y -qq install "${pkgs[@]}" \
    | sed -n "s/^'\([^']*\)' \([^ ]*\) .*/\1 \2/p" > uris.txt
echo "$(wc -l < uris.txt) packages to fetch into $root"
while read -r url name; do
    [ -s "$name" ] || wget -q -O "$name" "$url" || { rm -f "$name"; echo "download failed: $url" >&2; exit 1; }
done < uris.txt
# apt lists only what is not in debs/ yet, so unpack everything that is there.
for deb in *.deb; do
    dpkg -x "$deb" "$root"
done
# A -dev package's libfoo.so points at a runtime library beside it. When that runtime package is
# already installed system-wide it was not fetched, so the link dangles: point it at the system copy.
find "$root/usr/lib" -xtype l | while read -r link; do
    system="/usr/lib/${link#"$root/usr/lib/"}"
    system="$(dirname "$system")/$(basename "$(readlink "$link")")"
    [ -e "$system" ] && ln -sfn "$system" "$link"
done
echo "unpacked into $root"
