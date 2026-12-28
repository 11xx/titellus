set=held class=interface size=1440x900 scale=1 theme=dark manager=xfwm4
fonts='Adwaita Sans;Nimbus Roman;Adwaita Mono;hintnone;none'
programs='sqlitebrowser'
shows='usgs https://earthquake.usgs.gov/fdsnws/event/1/ public domain'
scene() {
    python3 -c '
import csv, sqlite3
rows = list(csv.reader(open("/material/held-table.csv")))
base = sqlite3.connect("quakes.db")
base.execute("create table quakes (%s)" % ",".join(rows[0]))
base.executemany("insert into quakes values (%s)" % ",".join("?" * len(rows[0])), [r for r in rows[1:] if len(r) == len(rows[0])])
base.commit()'
    sqlitebrowser -style fusion -t quakes ~/quakes.db & place 'DB Browser' 0 0 1440 900; sleep 4
}
