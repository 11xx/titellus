set=held class=code size=2880x1800 scale=2 theme=light manager=xfwm4
fonts='IBM Plex Sans;IBM Plex Serif;IBM Plex Mono;hintslight;none'
programs='ghostty glow'
shows='fd https://github.com/sharkdp/fd MIT or Apache-2.0'
scene() {
    printf 'font-family = IBM Plex Mono\nfont-size = 17\nbackground = fdf6e3\nforeground = 586e75\nconfirm-close-surface = false\n' > /tmp/ghostty
    cd /material/held-fd
    ghostty --config-file=/tmp/ghostty --title=term -e bash -c 'sleep 5; CLICOLOR_FORCE=1 glow -s light -w 100 README.md | sed -n 120,165p; sleep 99' &
    place term 0 0 2880 1800; sleep 7
}
