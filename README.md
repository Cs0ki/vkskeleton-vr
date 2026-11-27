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

> **Status:** milestone 5 (in testing) — stereo, 6DoF head tracking (room
> scale: walking around moves the player after you; crouching only lowers
> the camera), a laser pointer from the right hand, tracked
> controllers: the weapon is in your right hand and you aim with it; look at
> your left wrist like a watch for the chat, turn it over (inside of the
> wrist) for health and armour, both drawn with the game's own HUD sprites
> and console font from the game's messages; the HUD/menus on a panel in
> front of you; Alyx-style weapon select: your weapons' HUD icons float in a
> ring around your hand.

| Control | Action |
|---|---|
| Left stick | walk (where the right hand points) |
| Right stick left/right | turn (snap 45°; `VKVR_SMOOTH_TURN=1` for smooth) |
| Right stick click | recentre (forward = where you look now) |
| Right grip (hold) | weapon select: move the hand onto a weapon, release |
| Right trigger / left trigger | attack / secondary attack |
| A / B | jump / duck |
| X / Y | use / reload |
| Left grip | flashlight |

The weapon ring lists the weapons you own (up to 16, by HUD slot) using the
game's own HUD icons, and switches to the one you pick directly. Ownership
and the message layouts follow the Sven Co-op 5.26 client as reconstructed
in [svencoop_sdk](https://github.com/ScriptedSnark/svencoop_sdk) (used as a
reference only; no code from it is included). If the game sends no weapon
list the ring falls back to numbered slots 1–7 (the game's `slotN`).

Tests (no headset needed): `tests/test_*.c`, see the comment at the top of
each; `test_icons` and `test_hud` read the game's files. `crosshair 0` hides the screen crosshair, which no longer matches
the hand.

Bridge settings (environment of `play_vr.sh`): `VKVR_RES_SCALE` (eye
resolution, default 1), `VKVR_HUD_DIST` / `VKVR_HUD_WIDTH` (panel, metres,
default 1.4 / 1.6), `VKVR_VM_OFFSET="x,y,z"` (where the weapon's grip sits in
the game's view, game units right/up/back, default `4,-6,-10`: change it if
the gun floats away from your hand). `VKVR_HIDE_HANDS=0` keeps the hands on
the weapon models (by default meshes textured as hands, arms or gloves are
hidden in memory; the files are not changed).
Screen shake (explosions, some weapons) is turned off in VR, and nothing the
game does to the view angles (recoil, concussion, forced angles, teleports)
turns the VR view: only your head and the right stick do.
Point the laser at a player or monster and the server's info text on it
(Friend/Enemy/Player, health, armour...) floats beside it, in its colours.
Console: `vrview` toggles the desktop window between the normal 2D view and
what the headset sees (left eye) with the weapon wheel, wrist panels and aim
info label (a preview: no transparency); `vrview 1` / `vrview 0` set it.

Tips: set the game's FOV to ~110–120 (`default_fov 115`) so the engine does
not cull what the eyes see at the edges.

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
