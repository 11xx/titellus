set=held class=interface size=1920x1080 scale=1 theme=light manager=xfwm4
fonts='Inter;C059;JetBrains Mono;hintfull;rgb' icons=Papirus
programs='thunar papirus materia'
shows=''
scene() {
    export GTK_THEME=Materia-light
    cp -rL /usr/share/icons/Papirus/64x64/apps ~/icons; mkdir ~/Documents ~/Music ~/Pictures
    thunar ~/icons & place thunar 0 0 1920 1080; sleep 5
}
