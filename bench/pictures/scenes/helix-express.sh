set=check class=code size=2560x1440 scale=2 theme=dark manager=none
fonts='Open Sans;FreeSerif;Fira Code;hintslight;none'
programs='helix alacritty'
shows='express https://github.com/expressjs/express MIT'
scene() {
    cp -r /material/check-express ~/express; cd ~/express
    alacritty -T term -o 'font.normal.family="Fira Code"' -o font.size=20 -o 'window.dimensions={columns=300,lines=100}' \
        -e helix lib/response.js:98 &
    place term 0 0 2560 1440; sleep 5
}
