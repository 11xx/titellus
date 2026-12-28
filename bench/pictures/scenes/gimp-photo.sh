set=tune class=interface size=2560x1440 scale=1 theme=dark manager=openbox limit=100
fonts='Noto Sans;Noto Serif;Hack;hintslight;none'
programs='gimp'
shows='scott-kelly,nasa https://commons.wikimedia.org/wiki/File:Good_Morning_From_the_International_Space_Station.jpg public domain'
scene() {
    magick /material/tune-photo.jpg -strip ~/earth.png
    mkdir -p ~/.config/GIMP/3.2
    printf '(show-welcome-dialog no)\n(check-updates no)\n(single-window-mode yes)\n' > ~/.config/GIMP/3.2/gimprc
    gimp --no-splash ~/earth.png &
    sleep 20; wmctrl -c 'Welcome to GIMP' || true; place '(imported)' 0 0 2560 1440; sleep 5
}
