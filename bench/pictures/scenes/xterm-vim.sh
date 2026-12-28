set=tune class=code size=1440x900 scale=1 theme=light manager=none
fonts='DejaVu Sans;DejaVu Serif;DejaVu Sans Mono;hintfull;rgb'
programs='xterm vim'
shows='jq https://github.com/jqlang/jq MIT'
scene() {
    cp -r /material/tune-jq ~/jq; cd ~/jq
    xterm -T term -fa 'DejaVu Sans Mono' -fs 10 -bg white -fg black -geometry 240x70+0+0 \
        -e vim -u NONE --cmd 'set shortmess=aoOtTF cmdheight=2' -c 'syntax on | set shortmess=aoOtTF number background=light laststatus=2 ruler hlsearch | vsplit src/jv_print.c | normal 80Gzt' src/execute.c &
    place term 0 0 1440 900; sleep 2
}
