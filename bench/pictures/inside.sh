#!/bin/bash
# Runs inside the sandbox: starts the display and the window manager, plays one scene and
# takes the picture of the whole display. Any failure ends it with an error, among them a
# window that does not appear, does not take its size, or is gone when the picture is taken.
set -eo pipefail
trap 'tail -n 40 /tmp/*.log' EXIT
name=$1
manager=openbox
source "/scripts/scenes/$name.sh"
export DISPLAY=:7 QT_QPA_PLATFORM=xcb GDK_BACKEND=x11 XDG_SESSION_TYPE=x11 TERM=xterm-256color
width=${size%x*} height=${size#*x} dpi=$(python3 -c "print(round(96 * $scale))")
if [ "$scale" = 2 ]; then export GDK_SCALE=2 QT_SCALE_FACTOR=2; fi
if [ "$theme" = dark ]; then export GTK_THEME=${GTK_THEME:-Adwaita:dark}; fi
fail() { echo "$name: $*"; exit 1; }

Xvfb :7 -screen 0 "${size}x24" -crtcs "1@$size" -dpi 96 -nolisten tcp > /tmp/xvfb.log 2>&1 &
for _ in $(seq 100); do if xrandr > /dev/null 2>&1; then break; fi; sleep 0.1; done
xrandr > /tmp/display.log
IFS=';' read -r sans serif mono hinting subpixel <<< "$fonts"
printf 'Xft.dpi: %s\nXft.antialias: 1\nXft.hinting: 1\nXft.hintstyle: %s\nXft.rgba: %s\n' \
    "$dpi" "$hinting" "$subpixel" | xrdb -merge
mkdir -p ~/.config/gtk-3.0 ~/.config/gtk-4.0
printf '[Settings]\ngtk-font-name=%s 10\ngtk-xft-antialias=1\ngtk-xft-hinting=1\ngtk-xft-hintstyle=%s\ngtk-xft-rgba=%s\ngtk-icon-theme-name=%s\ngtk-application-prefer-dark-theme=%s\n' \
    "$sans" "$hinting" "$subpixel" "${icons:-Adwaita}" "$([ "$theme" = dark ] && echo 1 || echo 0)" \
    | tee ~/.config/gtk-3.0/settings.ini > ~/.config/gtk-4.0/settings.ini
eval "$(dbus-launch --sh-syntax)"

if [ "$manager" != none ]; then
    "$manager" > /tmp/manager.log 2>&1 &
    for _ in $(seq 40); do if wmctrl -m > /dev/null 2>&1; then break; fi; sleep 0.25; done
    wmctrl -m > /dev/null
fi

# place TITLE-OR-CLASS X Y WIDTH HEIGHT: waits for a window and puts it there. A window
# as large as the display is maximised. For a browser, give the title of the page: its
# pages about errors have other titles.
placed=()
place() {
    local id=
    for _ in $(seq 60); do
        if [ "$manager" = none ]; then id=$(xdotool search --onlyvisible --name "$1" 2> /dev/null | tail -1) || true
        else id=$(wmctrl -lx 2> /dev/null | grep -i -- "$1" | tail -1 | cut -d' ' -f1) || true; fi
        if [ -n "$id" ]; then break; fi
        sleep 0.5
    done
    [ -n "$id" ] || fail "no window called $1"
    if [ "$manager" = none ]; then
        xdotool windowmove "$id" "$2" "$3" windowsize "$id" "$4" "$5"
    elif [ "$4x$5" = "$size" ]; then
        # Some programs set their own size once they are up, so ask twice.
        for _ in 1 2; do sleep 1; wmctrl -i -r "$id" -b add,maximized_vert,maximized_horz; done
    else
        wmctrl -i -r "$id" -b remove,maximized_vert,maximized_horz
        for _ in 1 2; do sleep 1; wmctrl -i -r "$id" -e "0,$2,$3,$4,$5"; done
    fi
    if [ "$manager" != none ]; then wmctrl -i -a "$id"; fi
    placed+=("$id $4 $5 $1")
    sleep 1
}
# Every window that was placed must still be there, shown, and within a tenth of its size.
# Frames, shadows and a task bar take up to 160 pixels of a maximised one.
check_windows() {
    local entry id w h title WINDOW X Y WIDTH HEIGHT SCREEN
    [ ${#placed[@]} -gt 0 ] || fail "the scene places no window"
    for entry in "${placed[@]}"; do
        read -r id w h title <<< "$entry"
        eval "$(xdotool getwindowgeometry --shell "$id" 2> /dev/null || echo WIDTH=0 HEIGHT=0)"
        [ "$WIDTH" -gt 0 ] || fail "the window $title is gone"
        [[ $(xprop -id "$id" WM_STATE) == *'window state: Normal'* ]] || [ "$manager" = none ] || fail "the window $title is hidden"
        echo "window $title: asked for ${w}x$h, is ${WIDTH}x$HEIGHT"
        [ $((WIDTH * 10)) -ge $((w * 9)) ] && [ $((WIDTH * 10)) -le $((w * 11)) ] \
            && [ $((HEIGHT * 10 + 1600)) -ge $((h * 10)) ] && [ $((HEIGHT * 10)) -le $((h * 11)) ] \
            || fail "the window $title has the wrong size"
    done
}
# paper FILE: covers the background of the display with a picture.
paper() {
    local picture=$1
    case $1 in *.jxl) djxl "$1" /tmp/wide.png; picture=/tmp/wide.png ;; esac
    magick "$picture" -resize "$width"x"$height"^ -gravity center -extent "$width"x"$height" -depth 8 /tmp/paper.png
    feh --no-fehbg --bg-fill /tmp/paper.png
}

scene
xdotool mousemove $((width - 1)) $((height - 1)); sleep "${settle:-1}"
check_windows
import -window root -depth 8 "png24:/out/picture.png"
