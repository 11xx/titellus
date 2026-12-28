set=held class=code size=1440x900 scale=1 theme=light manager=xfwm4
fonts='IBM Plex Sans;IBM Plex Serif;IBM Plex Mono;hintslight;none'
programs='pluma materia'
shows='lua https://github.com/lua/lua MIT'
scene() {
    export GTK_THEME=Materia-light
    cp -r /material/held-lua ~/lua
    pluma ~/lua/ltable.c ~/lua/makefile +60 & place pluma 0 0 1440 900; sleep 4
}
