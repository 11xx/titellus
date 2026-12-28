#!/bin/bash
# Fetches the programs the pictures need and unpacks them into the cache folder.
# Nothing is installed: box.sh lays the unpacked files over /usr inside a sandbox.
# Needs Arch Linux (pacman is only asked for addresses), curl and bsdtar.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
cache=${XDG_CACHE_HOME:-$HOME/.cache}/titellus/pictures
source "$here/clean.sh"
packages=(
    openbox icewm xfwm4 xfce4-panel wmctrl mupdf-tools
    xterm xfce4-terminal lxterminal tig
    emacs mousepad geany gedit kate pluma
    abiword bat glow helix tokei
    thunar audacity xournalpp okular atril gnumeric sqlitebrowser
    gnome-calculator galculator gnome-chess gnome-mines
    materia-gtk-theme elementary-icon-theme gnome-backgrounds
    ttf-opensans inter-font ttf-ibm-plex ttf-fira-code ttf-jetbrains-mono
)
mkdir -p "$cache/packages" "$cache/programs" "$cache/chrome"

pacman -Sp --print-format '%l' "${packages[@]}" > "$cache/packages/addresses.txt"
while read -r address; do
    file=$cache/packages/${address##*/}
    [ -s "$file" ] && continue
    fetch -o "$file.part" "$address"
    nice bsdtar -xf "$file.part" -C "$cache/programs" --exclude '.*'
    mv "$file.part" "$file"
done < "$cache/packages/addresses.txt"

# Programs refuse to start when their settings schemas are not in the compiled list.
schemas=usr/share/glib-2.0/schemas
rm -rf "$cache/schemas"
mkdir -p "$cache/schemas"
cp /$schemas/*.xml /$schemas/*.override "$cache/programs/$schemas/"*.xml "$cache/schemas/" 2>/dev/null || true
glib-compile-schemas --targetdir="$cache/programs/$schemas" "$cache/schemas" 2>/dev/null

versions=https://googlechromelabs.github.io/chrome-for-testing/last-known-good-versions-with-downloads.json
address=$(fetch "$versions" | python3 -I -c '
import json, sys
downloads = json.load(sys.stdin)["channels"]["Stable"]["downloads"]["chrome-headless-shell"]
print(next(d["url"] for d in downloads if d["platform"] == "linux64"))')
if [ ! -s "$cache/chrome/${address##*/}" ]; then
    fetch -o "$cache/chrome/${address##*/}" "$address"
    bsdtar -xf "$cache/chrome/${address##*/}" -C "$cache/chrome"
fi
