set=tune class=interface size=1920x1080 scale=1 theme=light manager=openbox
fonts='Noto Sans;Noto Serif;Hack;hintslight;none'
programs='qt-designer'
shows='qbittorrent https://github.com/qbittorrent/qBittorrent/blob/release-5.1.0/src/gui/optionsdialog.ui GPL-2.0 or later'
scene() {
    cp /material/tune-form.ui ~/form.ui
    designer ~/form.ui &
    sleep 8; place 'Designer' 0 0 1920 1080; sleep 3
}
