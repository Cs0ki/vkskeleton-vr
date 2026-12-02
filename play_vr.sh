#!/usr/bin/env bash
# Play Sven Co-op in VR: starts vkvr-bridge (unless running), then the game
# through the renderer's launcher with the VR build of the library.
#   ./play_vr.sh [extra game args...]
# Needs an OpenXR runtime: SteamVR, or the WiVRn server with the headset
# connected.  VKVR_RUNTIME=steamvr|wivrn picks one when both are installed.
set -uo pipefail
VR="$(cd "$(dirname "$0")" && pwd)"
[[ -x "$VR/build/vkvr-bridge" && -f "$VR/build/vkskeleton-vr.so" ]] ||
    { echo "run ./build.sh first" >&2; exit 1; }

# Runtime manifests.  Neither SteamVR (unless "Set SteamVR as OpenXR
# runtime" was clicked) nor WiVRn (at times) registers
# ~/.config/openxr/1/active_runtime.json, so look for them directly.
STEAM_ROOT="${STEAM_ROOT:-$HOME/.local/share/Steam}"
STEAMVR_JSON=""
for d in "$STEAM_ROOT/steamapps/common/SteamVR" "$HOME/.steam/steam/steamapps/common/SteamVR"; do
    [[ -f "$d/steamxr_linux64.json" ]] && { STEAMVR_JSON="$d/steamxr_linux64.json"; break; }
done
WIVRN_JSON=""
for m in "$HOME/.local/share/flatpak/app/io.github.wivrn.wivrn/current/active/files/share/openxr/1/openxr_wivrn.json" \
         /var/lib/flatpak/app/io.github.wivrn.wivrn/current/active/files/share/openxr/1/openxr_wivrn.json \
         /usr/share/openxr/1/openxr_wivrn.json; do
    [[ -f "$m" ]] && { WIVRN_JSON="$m"; break; }
done
case "${VKVR_RUNTIME:-}" in
    steamvr) [[ -n "$STEAMVR_JSON" ]] || { echo "SteamVR not found" >&2; exit 1; }
             export XR_RUNTIME_JSON="$STEAMVR_JSON" ;;
    wivrn)   [[ -n "$WIVRN_JSON" ]] || { echo "WiVRn not found" >&2; exit 1; }
             export XR_RUNTIME_JSON="$WIVRN_JSON" ;;
    "")      if [[ -z "${XR_RUNTIME_JSON:-}" && ! -e "${XDG_CONFIG_HOME:-$HOME/.config}/openxr/1/active_runtime.json" ]]; then
                 if [[ -n "$WIVRN_JSON" ]]; then export XR_RUNTIME_JSON="$WIVRN_JSON"
                 elif [[ -n "$STEAMVR_JSON" ]]; then export XR_RUNTIME_JSON="$STEAMVR_JSON"; fi
             fi ;;
    *) echo "VKVR_RUNTIME must be steamvr or wivrn" >&2; exit 1 ;;
esac
[[ -n "${XR_RUNTIME_JSON:-}" ]] && echo "OpenXR runtime: $XR_RUNTIME_JSON"

BRIDGE_PID=""
if ! pgrep -x vkvr-bridge >/dev/null; then
    "$VR/build/vkvr-bridge" > "${TMPDIR:-/tmp}/vkvr-bridge.log" 2>&1 &
    BRIDGE_PID=$!
    sleep 2   # SteamVR starting up takes longer; the bridge keeps waiting
    kill -0 "$BRIDGE_PID" 2>/dev/null || {
        echo "vkvr-bridge failed to start:" >&2
        cat "${TMPDIR:-/tmp}/vkvr-bridge.log" >&2
        exit 1
    }
    echo "bridge running (log: ${TMPDIR:-/tmp}/vkvr-bridge.log)"
fi
trap '[[ -n "$BRIDGE_PID" ]] && kill -INT "$BRIDGE_PID" 2>/dev/null' EXIT

VKSKELETON_LIB="$VR/build/vkskeleton-vr.so" "$VR/vkskeleton/play_vulkan.sh" "$@"
