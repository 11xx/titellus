set=tune class=desktop size=2560x1440 scale=1 theme=dark manager=openbox
fonts='Noto Sans;Noto Serif;Hack;hintslight;none'
programs='dolphin breeze konsole git emacs'
shows='flask https://github.com/pallets/flask BSD-3-Clause
scott-kelly,nasa https://commons.wikimedia.org/wiki/File:Good_Morning_From_the_International_Space_Station.jpg public domain'
scene() {
    paper /material/tune-photo.jpg
    cp /usr/share/color-schemes/BreezeDark.colors ~/.config/kdeglobals
    printf '\n[Icons]\nTheme=breeze-dark\n[KDE]\nwidgetStyle=Breeze\n' >> ~/.config/kdeglobals
    cp -r /material/tune-flask ~/flask; cd ~/flask
    export XDG_CURRENT_DESKTOP=KDE QT_QPA_PLATFORMTHEME=kde
    dolphin ~/flask/src/flask &
    place dolphin 80 90 1050 700
    emacs -Q --eval "(progn (setq inhibit-startup-screen t) (load-theme 'modus-vivendi t) (set-face-attribute 'default nil :family \"Hack\" :height 105) (setq frame-title-format \"editor\"))" src/flask/views.py &
    place editor 1240 60 1180 1180
    konsole --hold -e bash -c 'sleep 2; git log --stat --color --format="%C(yellow)%h %Cgreen%as %Creset%s" | head -60' &
    place konsole 300 720 1000 620; sleep 4
}
