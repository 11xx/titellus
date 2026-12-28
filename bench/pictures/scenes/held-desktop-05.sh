set=held class=desktop size=1920x1080 scale=1 theme=light manager=xfwm4
fonts='Adwaita Sans;Nimbus Roman;Adwaita Mono;hintnone;none'
programs='gnome-chess gnome-mines gnome-calculator'
shows='andy-morffew https://commons.wikimedia.org/wiki/File:Bald_eagle_in_Alaska_2016-3.jpg CC BY 2.0'
scene() {
    paper /material/held-wide-1.jpg
    gnome-chess & place hess 80 80 900 760
    gnome-mines & place ines 1040 60 800 620
    gnome-calculator & place alculator 1240 380 420 670
    sleep 3
}
