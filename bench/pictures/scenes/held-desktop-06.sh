set=held class=desktop size=2880x1800 scale=2 theme=light manager=xfwm4 net=1 limit=100
fonts='IBM Plex Sans;IBM Plex Serif;IBM Plex Mono;hintslight;none'
programs='firefox gedit'
shows='postgresql https://www.postgresql.org/docs/current/tutorial-join.html PostgreSQL licence (the text); pictures on the page have their own licences
lua https://github.com/lua/lua MIT
felipe-valduga https://commons.wikimedia.org/wiki/File:Light_trails_in_Centro_de_Gramado_at_night_(25415341663).jpg CC BY 2.0'
scene() {
    paper /material/held-wide-2.jpg
    mkdir ~/profile; cp /scripts/firefox.js ~/profile/user.js
    env -u GDK_SCALE firefox --no-remote --profile ~/profile https://www.postgresql.org/docs/current/tutorial-join.html &
    place 'Joins Between Tables.*Mozilla Firefox' 80 90 1900 1560
    cp /material/held-lua/lgc.c ~/; gedit ~/lgc.c & place gedit 1500 420 1300 1240
    sleep 10
}
