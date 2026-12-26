#!/usr/bin/env bash
# Download the models the VR mod uses but does not ship, into the game's
# svencoop_addon folder (they are not part of this project's license):
#   - models/vkvr/v_hand.mdl: the off-hand model drawn at the left
#     controller, from Team Beef's CSVR (github.com/Team-Beef-Studios/CSVR,
#     3rdparty/cs16client-extras/models/v_hand.mdl), at a fixed commit,
#     checked against its SHA-256.
#
#   tools/fetch_models.sh [path/to/Sven Co-op]
#   tools/fetch_models.sh --all [port_vr_models.py args...]
# Default: the folder above this repository if it holds svencoop/, else
# Steam's default library.  VKVR_OFFHAND=0 hides the hand without removing it.
set -euo pipefail
here="$(cd "$(dirname "$0")/.." && pwd)"
if [[ "${1:-}" == "--all" ]]; then
    shift
    exec python3 "$here/tools/port_vr_models.py" "$@"
fi
game="${1:-}"
if [[ -z "$game" ]]; then
    if [[ -d "$here/../svencoop" ]]; then
        game="$(cd "$here/.." && pwd)"
    else
        game="${STEAM_ROOT:-$HOME/.local/share/Steam}/steamapps/common/Sven Co-op"
    fi
fi
[[ -d "$game/svencoop" ]] || { echo "no Sven Co-op at: $game (pass its folder)" >&2; exit 1; }

CSVR_COMMIT=0a0075e55d9077f4fc2f54029f801f9b1dcf9e2d
fetch() { # url sha256 destination
    local url="$1" sum="$2" dest="$3" tmp
    if [[ -f "$dest" ]] && echo "$sum  $dest" | sha256sum -c --status; then
        echo "up to date: $dest"
        return
    fi
    tmp="$(mktemp)"
    trap 'rm -f "$tmp"' RETURN
    curl -fsSL --retry 2 -o "$tmp" "$url"
    if ! echo "$sum  $tmp" | sha256sum -c --status; then
        echo "checksum mismatch for $url" >&2
        exit 1
    fi
    mkdir -p "$(dirname "$dest")"
    install -m 644 "$tmp" "$dest"
    echo "installed: $dest"
}

fetch "https://raw.githubusercontent.com/Team-Beef-Studios/CSVR/$CSVR_COMMIT/3rdparty/cs16client-extras/models/v_hand.mdl" \
    7b59ae9ba549076be799f70b697d25119147a5b65fb04ccc593dd8a5831fb6fc \
    "$game/svencoop_addon/models/vkvr/v_hand.mdl"
