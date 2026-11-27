#!/usr/bin/env bash
# Play Sven Co-op in VR: starts vkvr-bridge (unless running), then the game
# through the renderer's launcher with the VR build of the library.
#   ./play_vr.sh [extra game args...]
# Needs the WiVRn server running with the headset connected.
set -uo pipefail
VR="$(cd "$(dirname "$0")" && pwd)"
[[ -x "$VR/build/vkvr-bridge" && -f "$VR/build/vkskeleton-vr.so" ]] ||
    { echo "run ./build.sh first" >&2; exit 1; }

# WiVRn only registers ~/.config/openxr/1/active_runtime.json at times;
# fall back to its Flatpak manifest so the bridge always finds it.
if [[ -z "${XR_RUNTIME_JSON:-}" && ! -e "${XDG_CONFIG_HOME:-$HOME/.config}/openxr/1/active_runtime.json" ]]; then
    for m in "$HOME/.local/share/flatpak/app/io.github.wivrn.wivrn/current/active/files/share/openxr/1/openxr_wivrn.json" \
             /var/lib/flatpak/app/io.github.wivrn.wivrn/current/active/files/share/openxr/1/openxr_wivrn.json; do
        [[ -f "$m" ]] && { export XR_RUNTIME_JSON="$m"; break; }
    done
fi

BRIDGE_PID=""
if ! pgrep -x vkvr-bridge >/dev/null; then
    "$VR/build/vkvr-bridge" > "${TMPDIR:-/tmp}/vkvr-bridge.log" 2>&1 &
    BRIDGE_PID=$!
    sleep 2
    kill -0 "$BRIDGE_PID" 2>/dev/null || {
        echo "vkvr-bridge failed to start:" >&2
        cat "${TMPDIR:-/tmp}/vkvr-bridge.log" >&2
        exit 1
    }
    echo "bridge running (log: ${TMPDIR:-/tmp}/vkvr-bridge.log)"
fi
trap '[[ -n "$BRIDGE_PID" ]] && kill -INT "$BRIDGE_PID" 2>/dev/null' EXIT

VKSKELETON_LIB="$VR/build/vkskeleton-vr.so" "$VR/vkskeleton/play_vulkan.sh" "$@"
