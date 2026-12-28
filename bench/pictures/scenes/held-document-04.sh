set=held class=document size=1920x1080 scale=1 theme=light manager=xfwm4
fonts='Inter;C059;JetBrains Mono;hintfull;rgb'
programs='atril poppler'
shows='beamer https://ctan.org/pkg/beamer GFDL 1.3 or later, or LPPL 1.3c or later'
scene() {
    cp /material/held-manual.pdf ~/beamer.pdf
    atril -i 58 ~/beamer.pdf & place atril 0 0 1920 1080; sleep 5
}
