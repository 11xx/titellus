set=tune class=code size=2880x1800 scale=2 theme=light manager=openbox
fonts='Noto Sans;Noto Serif;Source Code Pro;hintslight;none'
programs='kitty less'
shows='gnu https://www.gnu.org/software/tar/ GPL-3.0 or later'
scene() {
    unset GDK_SCALE
    kitty -o font_family='Source Code Pro' -o font_size=11 -o background=#fbf6e9 -o foreground=#333333 --title term \
        bash -c 'export MANWIDTH=150 LESS_TERMCAP_md=$(printf "\e[1;34m") LESS_TERMCAP_me=$(printf "\e[0m") GROFF_NO_SGR=1; man -P "less -R +120" tar' &
    place term 0 0 2880 1800; sleep 3
}
