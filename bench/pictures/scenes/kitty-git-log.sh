set=tune class=code size=1920x1080 scale=1 theme=dark manager=openbox
fonts='Noto Sans;Noto Serif;Hack;hintslight;none'
programs='kitty git'
shows='jq https://github.com/jqlang/jq MIT'
scene() {
    cp -r /material/tune-jq ~/jq; cd ~/jq
    kitty -o font_family=Hack -o font_size=11 -o confirm_os_window_close=0 --title term \
        bash -c 'sleep 3; git log --graph --color --format="%C(yellow)%h%C(auto)%d %C(cyan)%as%C(reset) %s" | head -54; sleep 99' &
    place term 0 0 1920 1080; sleep 5
}
