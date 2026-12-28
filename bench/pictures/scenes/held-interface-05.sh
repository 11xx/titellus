set=held class=interface size=1920x1080 scale=1 theme=light manager=xfwm4
fonts='Inter;C059;JetBrains Mono;hintfull;rgb'
programs='gnumeric'
shows='usgs https://earthquake.usgs.gov/fdsnws/event/1/ public domain'
scene() {
    cp /material/held-table.csv ~/quakes.csv
    gnumeric ~/quakes.csv & place gnumeric 0 0 1920 1080; sleep 4
}
