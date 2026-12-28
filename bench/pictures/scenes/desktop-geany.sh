set=check class=desktop size=1920x1080 scale=1 theme=light manager=icewm-session
fonts='Liberation Sans;Liberation Serif;Liberation Mono;hintslight;none' icons=elementary
programs='icewm pcmanfm elementary-icons galculator geany lxterminal tokei'
shows='express https://github.com/expressjs/express MIT
florian-fuchs https://commons.wikimedia.org/wiki/File:Lake_Agnes_im_Banff_National_Park.jpg CC BY 3.0'
scene() {
    paper /material/check-photo.jpg
    cp -r /material/check-express ~/express; cd ~/express
    pcmanfm ~/express & place express 60 60 760 520
    galculator & place galculator 1500 80 340 420
    geany -i lib/application.js & place geany 620 260 980 700
    lxterminal -t term -e bash -c 'sleep 5; tokei --files lib examples | head -26; sleep 99' & place term 80 640 700 360
    sleep 4
}
