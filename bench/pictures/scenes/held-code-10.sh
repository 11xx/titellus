set=held class=code size=1440x900 scale=1 theme=light manager=xfwm4
fonts='Inter;C059;JetBrains Mono;hintfull;rgb'
programs='xfce4-terminal clang'
shows='lua https://github.com/lua/lua MIT'
scene() {
    cd /material/held-lua
    xfce4-terminal --disable-server -T term --font='JetBrains Mono 10' --color-text=#1c1c1c --color-bg=#ffffff \
        -x bash -c 'sleep 4; clang -fsyntax-only -fcolor-diagnostics -Weverything -Wno-unsafe-buffer-usage lvm.c 2>&1 | head -120; sleep 99' &
    place term 0 0 1440 900; sleep 7
}
