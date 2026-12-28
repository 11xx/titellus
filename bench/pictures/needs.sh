#!/bin/bash
# Says which programs and files are missing before the sets can be made. The names in
# brackets are packages of Arch Linux. What programs.sh unpacks counts as present.
set -euo pipefail
unpacked=${XDG_CACHE_HOME:-$HOME/.cache}/titellus/pictures/programs/usr
missing=0
while read -r package wanted; do
    for item in $wanted; do
        if [[ $item == /* ]]; then
            [ -e "$item" ] || [ -e "$unpacked${item#/usr}" ] && continue
        elif command -v "$item" > /dev/null || [ -x "$unpacked/bin/$item" ]; then
            continue
        fi
        echo "missing: $item ($package)"; missing=1
    done
done <<'END'
bubblewrap bwrap
curl curl
git git
libarchive bsdtar
glib2 glib-compile-schemas
xorg-server-xvfb Xvfb
xorg-xrandr xrandr
xorg-xrdb xrdb
xorg-xprop xprop
xdotool xdotool
wmctrl wmctrl
dbus dbus-launch
imagemagick magick import
feh feh
libjxl djxl
ffmpeg ffmpeg
poppler pdftoppm
mupdf-tools mutool
firefox firefox
libreoffice soffice
gimp gimp
inkscape inkscape
dolphin dolphin
konsole konsole
kitty kitty
alacritty alacritty
ghostty ghostty
vim vim
pcmanfm pcmanfm
zathura zathura
zathura-pdf-mupdf /usr/lib/zathura
qt5-tools designer
gtk3-demos gtk3-widget-factory
ripgrep rg
man-db man
less less
gcc gcc
binutils objdump
clang clang
breeze-icons /usr/share/icons/breeze-dark
papirus-icon-theme /usr/share/icons/Papirus
noto-fonts /usr/share/fonts/noto/NotoSans-Regular.ttf
noto-fonts-cjk /usr/share/fonts/noto-cjk
noto-fonts-emoji /usr/share/fonts/noto/NotoColorEmoji.ttf
ttf-dejavu /usr/share/fonts/TTF/DejaVuSans.ttf
ttf-hack /usr/share/fonts/TTF/Hack-Regular.ttf
ttf-liberation /usr/share/fonts/liberation
adobe-source-code-pro-fonts /usr/share/fonts/adobe-source-code-pro
adwaita-fonts /usr/share/fonts/Adwaita
gnu-free-fonts /usr/share/fonts/gnu-free
gsfonts /usr/share/fonts/gsfonts
END
python3 - <<'END' || missing=1
import importlib.util, sys
packages = {"PIL": "python-pillow", "matplotlib": "python-matplotlib", "websocket": "python-websocket-client"}
absent = [f"missing: {m} ({p})" for m, p in packages.items() if not importlib.util.find_spec(m)]
print("\n".join(absent), end="\n" if absent else "")
sys.exit(bool(absent))
END
[ $missing = 0 ] && echo "everything is there"
exit $missing
