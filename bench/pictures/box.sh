#!/bin/bash
# Runs a command in a sandbox that shows nothing of the machine: a neutral user and
# host name, an empty home, its own processes and temporary files, no display.
#
#   box.sh [--net] FOLDER COMMAND...
#
# FOLDER appears as /out and is the only place the command can write to for good.
# FONTS holds "sans;serif;mono;hinting;subpixel", for example
# "Noto Sans;Noto Serif;Hack;hintslight;none" or "Arimo;Tinos;Cousine;hintfull;rgb".
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
cache=${XDG_CACHE_HOME:-$HOME/.cache}/titellus/pictures
net=--unshare-net
if [ "$1" = --net ]; then net=--share-net; shift; fi
out=$1; shift
IFS=';' read -r sans serif mono hinting subpixel <<< "${FONTS:-Noto Sans;Noto Serif;Hack;hintslight;none}"

box=$cache/box
mkdir -p "$box" "$cache/material" "$cache/programs/usr" "$out"
# Sandboxes may start side by side, so a file is replaced whole and never written in place.
put() { local part; part=$(mktemp "$box/part.XXXXXX"); cat > "$part"; chmod 644 "$part"; mv "$part" "$1"; }
echo 'user:x:1000:1000:User:/home/user:/bin/bash' | put "$box/passwd"
echo 'user:x:1000:' | put "$box/group"
echo 'desk' | put "$box/hostname"
printf '127.0.0.1 localhost desk\n' | put "$box/hosts"
fonts=$box/fonts-$(printf %s "$sans$serif$mono$hinting$subpixel" | md5sum | cut -c1-8).conf
prefer() { printf '<alias binding="strong"><family>%s</family><prefer><family>%s</family></prefer></alias>\n' "$1" "$2"; }
{
    echo '<?xml version="1.0"?><!DOCTYPE fontconfig SYSTEM "fonts.dtd"><fontconfig>'
    echo '<dir>/usr/share/fonts</dir><cachedir>/fontcache</cachedir>'
    for f in sans-serif system-ui ui-sans-serif; do prefer $f "$sans"; done
    prefer serif "$serif"; prefer monospace "$mono"; prefer ui-monospace "$mono"
    echo '<include ignore_missing="yes">/etc/fonts/conf.d</include>'
    echo '<match target="font"><edit name="antialias" mode="assign"><bool>true</bool></edit>'
    echo "<edit name=\"hinting\" mode=\"assign\"><bool>true</bool></edit>"
    echo "<edit name=\"hintstyle\" mode=\"assign\"><const>$hinting</const></edit>"
    echo "<edit name=\"rgba\" mode=\"assign\"><const>$subpixel</const></edit>"
    echo '<edit name="lcdfilter" mode="assign"><const>lcddefault</const></edit></match>'
    echo '<match target="pattern">'
    echo "<edit name=\"hintstyle\" mode=\"assign\"><const>$hinting</const></edit>"
    echo "<edit name=\"rgba\" mode=\"assign\"><const>$subpixel</const></edit></match>"
    echo '</fontconfig>'
} | put "$fonts"
mkdir -p "$cache/fontcache"

# The options go through a pipe so that a list of processes inside does not show them.
options=(--unshare-user --unshare-pid --unshare-ipc --unshare-uts --unshare-cgroup $net
    --hostname desk --uid 1000 --gid 1000 --die-with-parent --new-session
    --overlay-src /usr --overlay-src "$cache/programs/usr" --ro-overlay /usr
    --symlink usr/bin /bin --symlink usr/bin /sbin --symlink usr/lib /lib --symlink usr/lib /lib64
    --ro-bind /etc/fonts /etc/fonts --ro-bind /etc/ssl /etc/ssl --ro-bind /etc/ca-certificates /etc/ca-certificates
    --ro-bind /etc/resolv.conf /etc/resolv.conf --ro-bind /etc/ld.so.cache /etc/ld.so.cache
    --ro-bind "$cache/programs/etc/xdg" /etc/xdg --ro-bind /etc/mime.types /etc/mime.types
    --ro-bind-try /etc/libreoffice /etc/libreoffice --ro-bind-try /etc/man_db.conf /etc/man_db.conf --ro-bind-try /etc/gimp /etc/gimp
    --ro-bind "$box/passwd" /etc/passwd --ro-bind "$box/group" /etc/group
    --ro-bind "$box/hostname" /etc/hostname --ro-bind "$box/hosts" /etc/hosts
    --proc /proc --dev /dev --tmpfs /tmp --tmpfs /run --tmpfs /var --tmpfs /home --dir /home/user
    --dir /run/user/1000 --dir /tmp/.X11-unix
    --ro-bind "$cache/chrome" /chrome --ro-bind "$cache/material" /material --ro-bind "$here" /scripts
    --bind "$cache/fontcache" /fontcache --ro-bind "$fonts" /run/fonts.conf
    --bind "$out" /out --chdir /home/user --clearenv
    --setenv HOME /home/user --setenv USER user --setenv LOGNAME user --setenv SHELL /bin/bash
    --setenv PATH /usr/bin --setenv LANG C.UTF-8 --setenv TZ UTC --setenv XDG_RUNTIME_DIR /run/user/1000
    --setenv FONTCONFIG_FILE /run/fonts.conf --setenv LIBGL_ALWAYS_SOFTWARE 1
    --setenv GSETTINGS_BACKEND keyfile --setenv NO_AT_BRIDGE 1 --setenv XCURSOR_THEME Adwaita
    --setenv __EGL_VENDOR_LIBRARY_FILENAMES /usr/share/glvnd/egl_vendor.d/50_mesa.json
    --setenv __GLX_VENDOR_LIBRARY_NAME mesa --setenv LP_NUM_THREADS 2)
exec nice bwrap --args 9 "$@" 9< <(printf '%s\0' "${options[@]}")
