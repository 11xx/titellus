set=check class=code size=1440x900 scale=1 theme=light manager=icewm
fonts='Open Sans;FreeSerif;Fira Code;hintslight;none'
programs='lxterminal tokei'
shows='zlib https://github.com/madler/zlib Zlib'
scene() {
    cd /material/check-zlib
    mkdir -p ~/.config/lxterminal
    printf '[general]\nfontname=Fira Code 10\nbgcolor=rgb(253,246,227)\nfgcolor=rgb(88,110,117)\n' > ~/.config/lxterminal/lxterminal.conf
    lxterminal -t term -e bash -c 'sleep 4; tokei --files --sort code | head -44; sleep 99' &
    place term 0 0 1440 900; sleep 6
}
