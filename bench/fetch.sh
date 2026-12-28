#!/bin/sh
# Fetches the source of the rivals at pinned versions into the cache and checks every archive.
set -eu

cache=${XDG_CACHE_HOME:-$HOME/.cache}/titellus/rivals
list=$(dirname "$0")/rivals.txt
mkdir -p "$cache/archives"

fetch() {
    name=$1 version=$2 sum=$3 url=$4
    target=$cache/$name-$version
    archive=$cache/archives/$name-$version.tar.gz
    if [ -e "$target/.complete" ]; then
        return
    fi
    if [ ! -e "$archive" ]; then
        curl -fsSL --retry 3 -o "$archive.part" "$url"
        mv "$archive.part" "$archive"
    fi
    if ! printf '%s  %s\n' "$sum" "$archive" | sha256sum -c --status -; then
        echo "fetch: $archive does not have the checksum in rivals.txt" >&2
        sha256sum "$archive" >&2
        return 1
    fi
    rm -rf "$target"
    mkdir -p "$target"
    tar xzf "$archive" -C "$target" --strip-components=1
    touch "$target/.complete"
    echo "fetched $name $version"
}

while read -r name version sum url; do
    case $name in
    '' | '#'*) continue ;;
    esac
    fetch "$name" "$version" "$sum" "$url" &
done < "$list"

# Without job control the shell can only collect the failures one process at a time.
failed=0
for job in $(jobs -p); do
    wait "$job" || failed=1
done
exit $failed
