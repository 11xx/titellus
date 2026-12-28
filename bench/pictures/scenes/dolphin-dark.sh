set=tune class=interface size=1920x1080 scale=1 theme=dark manager=openbox
fonts='Noto Sans;Noto Serif;Hack;hintslight;none'
programs='dolphin breeze'
shows='flask https://github.com/pallets/flask BSD-3-Clause'
scene() {
    cp /usr/share/color-schemes/BreezeDark.colors ~/.config/kdeglobals
    printf '\n[Icons]\nTheme=breeze-dark\n[KDE]\nwidgetStyle=Breeze\n' >> ~/.config/kdeglobals
    cp -r /material/tune-flask ~/flask
    export XDG_CURRENT_DESKTOP=KDE QT_QPA_PLATFORMTHEME=kde
    dolphin --split ~/flask /usr/share/icons/breeze-dark/apps/48 &
    place Dolphin 0 0 1920 1080; sleep 5
}
