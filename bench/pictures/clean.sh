# shellcheck shell=bash
# Sourced by the scripts that download: programs started afterwards find an empty home
# instead of the settings of the person who runs them.
empty=${XDG_CACHE_HOME:-$HOME/.cache}/titellus/pictures/empty
mkdir -p "$empty"
export HOME=$empty GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_NOSYSTEM=1 GIT_TERMINAL_PROMPT=0
unset XDG_CONFIG_HOME CURL_HOME NETRC GIT_CONFIG_COUNT GIT_CONFIG_PARAMETERS
fetch() { curl -q -fsSL --retry 3 -A picture-set-builder/1.0 "$@"; }
