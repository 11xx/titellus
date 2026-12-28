#!/bin/bash
# Fetches what the programs show in the pictures: source code with its history,
# one project for each set and language, from public repositories.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
cache=${XDG_CACHE_HOME:-$HOME/.cache}/titellus/pictures/material
mkdir -p "$cache"
source "$here/clean.sh"
while read -r name address; do
    [ -d "$cache/$name" ] || git clone -q --depth 400 "$address" "$cache/$name"
done <<'END'
tune-jq https://github.com/jqlang/jq
tune-flask https://github.com/pallets/flask
check-zlib https://github.com/madler/zlib
check-express https://github.com/expressjs/express
held-fd https://github.com/sharkdp/fd
held-lua https://github.com/lua/lua
END

# A form of a real program, for the form editor.
form=https://raw.githubusercontent.com/qbittorrent/qBittorrent/release-5.1.0/src/gui/optionsdialog.ui
[ -s "$cache/tune-form.ui" ] || fetch -o "$cache/tune-form.ui" "$form"

# The chemical elements with some of their properties, from Wikidata (CC0).
query='SELECT ?number ?symbol ?name ?mass ?density ?found WHERE {
  ?e wdt:P31 wd:Q11344; wdt:P1086 ?number; wdt:P246 ?symbol; rdfs:label ?name. FILTER(LANG(?name) = "en")
  OPTIONAL { ?e wdt:P2067 ?mass } OPTIONAL { ?e wdt:P2054 ?density } OPTIONAL { ?e wdt:P575 ?found }
} ORDER BY ?number'
[ -s "$cache/tune-table.csv" ] || fetch -H 'Accept: text/csv' \
    --data-urlencode "query=$query" -G -o "$cache/tune-table.csv" https://query.wikidata.org/sparql

# Papers and manuals: the name of the file, then its address.
while read -r name address; do
    [ -s "$cache/$name.pdf" ] && continue
    fetch -o "$cache/$name.part" "$address"; mv "$cache/$name.part" "$cache/$name.pdf"
    sleep 2
done <<'END'
tune-paper https://journals.plos.org/plosone/article/file?id=10.1371/journal.pone.0185809&type=printable
tune-manual https://www.debian.org/doc/manuals/debian-reference/debian-reference.en.pdf
tune-guide https://ntrs.nasa.gov/api/citations/20170001809/downloads/20170001809.pdf
check-isa https://github.com/riscv/riscv-isa-manual/releases/download/riscv-isa-release-2c95522-2026-12-21/riscv-spec.pdf
check-paper https://nvlpubs.nist.gov/nistpubs/FIPS/NIST.FIPS.180-4.pdf
held-manual https://mirrors.ctan.org/macros/latex/contrib/beamer/doc/beameruserguide.pdf
held-paper https://joss.theoj.org/papers/10.21105/joss.03021.pdf
held-report https://pubs.usgs.gov/fs/2022/3046/fs20223046.pdf
END
# The larger earthquakes of one month, from the USGS (public domain).
[ -s "$cache/held-table.csv" ] || fetch -o "$cache/held-table.csv" \
    'https://earthquake.usgs.gov/fdsnws/event/1/query?format=csv&starttime=2024-01-01&endtime=2024-02-01&minmagnitude=4.5'
