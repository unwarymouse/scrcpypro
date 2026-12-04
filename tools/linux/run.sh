#!/usr/bin/env bash
# Runs the Linux app: from an extracted release (this script beside lib/), else from the build
# tree made by build.sh. Arguments go to the app.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
[ -f "$here/env.sh" ] && source "$here/env.sh"
for app in "$here/lib/scrcpy_pro/scrcpy_pro" \
           "$here/../../build/linux/app/scrcpy_pro" \
           "${SP_LINUX_TREE:-$HOME/scrcpy_pro-linux}/build/linux/app/scrcpy_pro"; do
    [ -x "$app" ] && exec "$app" "$@"
done
echo "scrcpy_pro is not built yet: run tools/linux/build.sh" >&2
exit 1
