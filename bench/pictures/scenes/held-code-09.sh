set=held class=code size=1920x1080 scale=1 theme=dark manager=xfwm4
fonts='IBM Plex Sans;IBM Plex Serif;IBM Plex Mono;hintslight;none'
programs='ghostty bat'
shows='fd https://github.com/sharkdp/fd MIT or Apache-2.0'
scene() {
    printf 'font-family = IBM Plex Mono\nfont-size = 11\nbackground = 1a1b26\nforeground = c0caf5\nconfirm-close-surface = false\n' > /tmp/ghostty
    cd /material/held-fd
    ghostty --config-file=/tmp/ghostty --title=term -e bash -c 'sleep 5; bat --color=always --paging=never --style=numbers,changes --line-range=60:112 src/walk.rs; sleep 99' &
    place term 0 0 1920 1080; sleep 6
}
