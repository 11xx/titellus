set=tune class=interface size=2880x1800 scale=2 theme=light manager=openbox
fonts='Noto Sans;Noto Serif;Hack;hintslight;none'
programs='gtk3-widget-factory'
shows=''
scene() {
    gtk3-widget-factory &
    place widget-factory 0 0 2880 1800; sleep 3
}
