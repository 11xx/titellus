set=held class=code size=1920x1080 scale=1 theme=light manager=xfwm4
fonts='Inter;C059;JetBrains Mono;hintfull;rgb'
programs='mousepad'
shows='lua https://github.com/lua/lua MIT'
scene() {
    cp /material/held-lua/lvm.c ~/
    mkdir -p ~/.config/glib-2.0/settings
    printf '[org/xfce/mousepad/preferences/view]\nshow-line-numbers=true\ncolor-scheme='"'classic'"'\nhighlight-current-line=true\nuse-default-monospace-font=false\nfont-name='"'JetBrains Mono 10'"'\n' > ~/.config/glib-2.0/settings/keyfile
    mousepad ~/lvm.c & place mousepad 0 0 1920 1080
    xdotool key ctrl+g; sleep 1; xdotool type 1180; xdotool key Return; sleep 2
}
