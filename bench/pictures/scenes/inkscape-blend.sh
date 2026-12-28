set=check class=interface size=2560x1440 scale=1 theme=light manager=icewm limit=100
fonts='Liberation Sans;Liberation Serif;Liberation Mono;hintslight;none'
programs='inkscape'
shows='niko-kiirala,inkscape https://gitlab.com/inkscape/inkscape/-/blob/master/share/examples/blend_modes.svg CC BY-SA 3.0, Niko Kiirala'
scene() {
    cp /usr/share/inkscape/examples/blend_modes.svg ~/
    grep -q 'license rdf:resource="http://creativecommons.org/licenses/by-sa/3.0/"' ~/blend_modes.svg
    mkdir -p ~/.config/inkscape
    printf '<inkscape version="1"><group id="options"><group id="boot" enabled="0"/></group></inkscape>' > ~/.config/inkscape/preferences.xml
    inkscape ~/blend_modes.svg &
    sleep 15; place 'blend_modes.svg.*Inkscape' 0 0 2560 1440; sleep 5
}
