set=tune class=interface size=1920x1080 scale=1 theme=light manager=openbox
limit=100
fonts='DejaVu Sans;DejaVu Serif;DejaVu Sans Mono;hintfull;rgb'
programs='libreoffice'
shows='wikimedia https://www.wikidata.org/ CC0'
scene() {
    cp /material/tune-table.csv ~/elements.csv
    soffice --norestore --nologo --calc --infilter='CSV:44,34,UTF8' ~/elements.csv &
    sleep 15; place 'elements' 0 0 1920 1080; sleep 4; xdotool key Escape; sleep 2
}
