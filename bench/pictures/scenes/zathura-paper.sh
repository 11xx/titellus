set=tune class=document size=1920x1080 scale=1 theme=light manager=openbox
fonts='Noto Sans;Noto Serif;Hack;hintslight;none'
programs='zathura mupdf'
shows='plos https://doi.org/10.1371/journal.pone.0185809 CC BY 4.0'
scene() {
    cp /material/tune-paper.pdf ~/paper.pdf
    zathura --mode=presentation -P 2 ~/paper.pdf & sleep 1; pkill zathura
    mkdir -p ~/.config/zathura; printf 'set pages-per-row 2\nset adjust-open width\nset guioptions s\n' > ~/.config/zathura/zathurarc
    zathura -P 3 ~/paper.pdf &
    place zathura 0 0 1920 1080; sleep 4
}
