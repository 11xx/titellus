#!/bin/bash
# check_readers.sh <page_files> <list of readers> <first page>: lets each outside reader compare random pages, tiny ones
# and larger ones, and photographs with the files that titellus writes of them.
set -u
page_files=$1
readers=$2
first=$3
out=$(mktemp -d "${XDG_CACHE_HOME:-$HOME/.cache}/titellus-pages.XXXXXX") || exit 1
trap 'rm -r "$out"' EXIT
"$page_files" "$out" "$first" 600 14 || exit 1
"$page_files" "$out" $((first + 1000)) 200 300 || exit 1
"$page_files" "$out" $((first + 2000)) 30 1100 || exit 1
"$page_files" "$out" $((first + 3000)) 20 1400 photographs || exit 1
status=0
while read -r reader; do
    "$reader" -n 1 -t 2 -l "$out/list" > "$out/log" 2>&1 || status=1
    grep -v '^OK' "$out/log"
done < "$readers"
exit $status
