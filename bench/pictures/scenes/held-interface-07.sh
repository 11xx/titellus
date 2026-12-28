set=held class=interface size=2560x1600 scale=2 theme=light manager=xfwm4
fonts='Adwaita Sans;Nimbus Roman;Adwaita Mono;hintnone;none'
programs='xournalpp poppler'
shows='usgs https://pubs.usgs.gov/publication/fs20223046 public domain'
scene() {
    cp /material/held-report.pdf ~/report.pdf
    xournalpp ~/report.pdf & place xournalpp 0 0 2560 1600; sleep 5
}
