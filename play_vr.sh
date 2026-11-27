#!/usr/bin/env bash
# Play Sven Co-op in VR: starts vkvr-bridge (unless running), then the game
# through the renderer's launcher with the VR build of the library.
#   ./play_vr.sh [extra game args...]
# Needs the WiVRn server running with the headset connected.
set -uo pipefail
VR="$(cd "$(dirname "$0")" && pwd)"
[[ -x "$VR/build/vkvr-bridge" && -f "$VR/build/vkskeleton-vr.so" ]] ||
    { echo "run ./build.sh first" >&2; exit 1; }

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
