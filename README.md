# vkskeleton-vr — 6DoF VR for Sven Co-op (Linux)

Work in progress: play Sven Co-op in VR with 6DoF head tracking, built on the
[vkskeleton](https://github.com/cs0ki/vkskeleton) Vulkan renderer.

Target setup: **Meta Quest over Wi-Fi with [WiVRn](https://github.com/WiVRn/WiVRn)**
(an OpenXR runtime) on Linux; tested with a Quest 3 and WiVRn 26.9 (Flatpak).
The mod talks plain **OpenXR**, so other runtimes (SteamVR + ALVR, Monado)
should work too.

Because Sven Co-op is a 32-bit game and VR runtimes on Linux are 64-bit, VR runs
in a separate 64-bit helper process that shares eye images and head poses with
the game. See [docs/DESIGN.md](docs/DESIGN.md) for the architecture and the
milestone plan.

> **Status:** milestone 4 (in testing) — stereo, 6DoF head tracking (lean and
> crouch move the camera; the player itself does not move), the HUD/menus on
> a panel in front of you, and Touch controller controls. You aim with your
> head (the crosshair is the centre of the panel).

| Control | Action |
|---|---|
| Left stick | walk |
| Right stick left/right | turn (snap 45°; `VKVR_SMOOTH_TURN=1` for smooth) |
| Right stick click | recentre (forward = where you look now) |
| Right trigger / left trigger | attack / secondary attack |
| A / B | jump / duck |
| X / Y | use / reload |
| Left grip | flashlight |

Weapon selection and the menu stay on keyboard/mouse for now.
`VKVR_HUD_DIST` (metres, default 1.4) and `VKVR_HUD_WIDTH` (default 1.6)
place the panel.

Tips: set the game's FOV to ~110–120 (`default_fov 115`) so the engine does
not cull what the eyes see at the edges. `VKVR_RES_SCALE=0.75 ./play_vr.sh`
renders at 75% of the headset's recommended per-eye size if it is too slow.

## Build and play

```sh
git submodule update --init      # the vkskeleton renderer
./build.sh                       # build/vkvr-bridge + build/vkskeleton-vr.so
./play_vr.sh                     # WiVRn running, Quest connected
```

`play_vr.sh` starts `vkvr-bridge` (log: `/tmp/vkvr-bridge.log`) and launches
the game through the renderer's `play_vulkan.sh` with the VR build. Game-side
messages (`vkvr: ...`) are in `/tmp/vk-play-stdout.log`. `./build/vkvr-bridge`
alone shows nothing until the game connects.

> **⚠️ VAC warning:** like the renderer, this hooks the game with `LD_PRELOAD`.
> Joining VAC-secured servers with it loaded can get your account VAC-banned.
> Use it offline or on servers you trust.

Not affiliated with or endorsed by the Sven Co-op team, Valve, Meta or the
ALVR project.

## License

[MIT](LICENSE)
