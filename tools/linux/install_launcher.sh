#!/usr/bin/env bash
# Adds a desktop launcher for this extracted release: copies the icons into the user's icon theme
# and writes scrcpy_pro.desktop pointing at this folder's run.sh. Run it again after moving the
# folder. To remove the launcher, delete the files it names when it finishes.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
icons="$here/share/icons/hicolor"
if [ ! -x "$here/run.sh" ] || [ ! -f "$icons/256x256/apps/scrcpy_pro.png" ]; then
    echo "run this from an extracted scrcpy_pro release (beside run.sh and share/)" >&2
    exit 1
fi
case "$here" in
    *$'\n'* | *$'\r'*)
        echo "the folder name contains a line break, which a desktop entry cannot hold; move the release" >&2
        exit 1 ;;
esac

# A path as the Exec key's one argument (Desktop Entry spec): double-quoted with \ " ` $ escaped by
# a backslash and % doubled, then every backslash doubled again for the string-value escapes, which
# a launcher undoes before it reads the quotes. Unescaped, a folder such as "50%u" or "$HOME" broke it.
exec_arg() {
    local s="$1" out="" c i
    for ((i = 0; i < ${#s}; i++)); do
        c="${s:i:1}"
        case "$c" in
            '\') out+='\\\\' ;;
            '"' | '`' | '$') out+='\\'"$c" ;;
            '%') out+='%%' ;;
            *) out+="$c" ;;
        esac
    done
    printf '"%s"' "$out"
}
exec_line="$(exec_arg "$here/run.sh")"

data="${XDG_DATA_HOME:-$HOME/.local/share}"
for dir in "$icons"/*x*; do
    size="$(basename "$dir")"
    install -Dm644 "$dir/apps/scrcpy_pro.png" "$data/icons/hicolor/$size/apps/scrcpy_pro.png"
done
mkdir -p "$data/applications"
cat > "$data/applications/scrcpy_pro.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=scrcpy pro
Exec=$exec_line
Icon=scrcpy_pro
Categories=Utility;
Terminal=false
EOF
command -v update-desktop-database >/dev/null 2>&1 && update-desktop-database "$data/applications" || true
echo "wrote $data/applications/scrcpy_pro.desktop and $data/icons/hicolor/*/apps/scrcpy_pro.png"
