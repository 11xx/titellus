set=held class=code size=1920x1080 scale=1 theme=dark manager=xfwm4
fonts='Inter;C059;JetBrains Mono;hintfull;rgb'
programs='tig xfce4-terminal'
shows='fd https://github.com/sharkdp/fd MIT or Apache-2.0'
scene() {
    cp -r /material/held-fd ~/fd; cd ~/fd
    printf 'set main-view = line-number:yes,interval=1 id:yes date:default commit-title:yes,graph,refs\n' > ~/.tigrc
    xfce4-terminal --disable-server -T term --font='JetBrains Mono 10' --color-text=#d4be98 --color-bg=#282828 -x tig &
    place term 0 0 1920 1080; sleep 2; xdotool key Down Down Down; sleep 3
}
