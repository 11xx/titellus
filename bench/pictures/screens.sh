#!/bin/bash
# Takes pictures of real programs on an invisible display.
#
#   screens.sh [NAME...]
#
# Each file in scenes/ describes one picture. Its first lines are settings:
#   set, class, size (pixels), scale, theme, manager (window manager), fonts,
#   programs: identifiers from programs.tsv of what is seen, without the window manager
#   shows: a line for each thing the programs show: identifiers of who made it (with a
#     comma between them), address, licence
#   net (not empty: may use the network), limit (seconds)
# and its function `scene` starts the programs and waits until they have drawn.
# A picture replaces the one before it only if everything went well. If any scene failed,
# so does this script.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
export XDG_CACHE_HOME=${XDG_CACHE_HOME:-$HOME/.cache}
work=$XDG_CACHE_HOME/titellus/pictures/work
mkdir -p "$work"
if [ $# -eq 0 ]; then for file in "$here"/scenes/*.sh; do set -- "$@" "$(basename "$file" .sh)"; done; fi

play() (
    name=$1 manager=openbox net=
    # shellcheck source=/dev/null
    source "$here/scenes/$name.sh"
    echo "$set $name"
    stage=$(mktemp -d "$work/stage.XXXXXX")
    trap 'rm -rf "$stage"' EXIT
    rm -f "$work/../$set/DONE"
    FONTS=$fonts timeout -k 5 "${limit:-60}" "$here/box.sh" ${net:+--net} "$stage" bash /scripts/inside.sh "$name" \
        > "$work/$name.log" 2>&1 || return 1
    export set name class size scale theme manager fonts programs shows
    PYTHONPATH=$here python3 -B - "$stage/picture.png" >> "$work/$name.log" 2>&1 <<'END'
import os, sys
from PIL import Image
from common import publish, scene_about
scene = os.environ
picture = Image.open(sys.argv[1]).convert("RGB")
if "%dx%d" % picture.size != scene["size"]:
    sys.exit("the picture has the wrong size")
if picture.getcolors(16):
    sys.exit("the picture is nearly empty")
publish(scene["set"], scene["name"], picture, scene_about(scene))
END
)

failed=()
for name in "$@"; do
    # Not `play || ...`: that would switch off `set -e` inside.
    set +e; play "$name"; status=$?; set -e
    if [ $status -ne 0 ]; then
        failed+=("$name"); echo "   FAILED, see $work/$name.log"
    fi
done
if [ ${#failed[@]} -gt 0 ]; then echo "not made: ${failed[*]}"; exit 1; fi
