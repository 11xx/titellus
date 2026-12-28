set=held class=desktop size=2560x1440 scale=1 theme=light manager=xfwm4
fonts='IBM Plex Sans;IBM Plex Serif;IBM Plex Mono;hintslight;none' icons=Papirus
programs='xfce4-panel thunar papirus materia mousepad xfce4-terminal bat'
shows='lua https://github.com/lua/lua MIT
aneta-p https://commons.wikimedia.org/wiki/File:Zorza_polarna,_Lucim-01.jpg CC BY 4.0'
scene() {
    export GTK_THEME=Materia-light
    paper /material/held-wide-3.jpg
    cp -r /material/held-lua ~/lua; cd ~/lua
    xfce4-panel > /tmp/panel.log 2>&1 & sleep 3
    thunar ~/lua & place thunar 120 120 1000 680
    mousepad lapi.c & place mousepad 1220 160 1100 1050
    xfce4-terminal --disable-server -T term --font='IBM Plex Mono 10' -x bash -c 'sleep 4; bat --color=always --paging=never --style=numbers -r 1:24 makefile; sleep 99' & place term 260 780 900 520
    sleep 4
}
