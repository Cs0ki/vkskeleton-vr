# vkskeleton-vr — 6DoF VR for Sven Co-op (Linux and MetaHookSv)

Work in progress: play Sven Co-op in VR with 6DoF head tracking, built on the
[vkskeleton](https://github.com/cs0ki/vkskeleton) Vulkan renderer.

Target setup: **Meta Quest over Wi-Fi with [WiVRn](https://github.com/WiVRn/WiVRn)**
(an OpenXR runtime) on Linux; tested with a Quest 3 and WiVRn 26.9 (Flatpak).
The mod talks plain **OpenXR**, so other runtimes work too: **SteamVR**
(any headset it drives; bindings for Index, Vive and WMR controllers are
built in, see *SteamVR* below) and Monado.

It runs on Linux (preloaded into the native game) and, as a
[MetaHookSv](https://github.com/MetaHookSv/MetaHookSv) plugin, with the Windows
build of the game (on Windows or under Proton); see *Windows / MetaHookSv*
below.

Because Sven Co-op is a 32-bit game and VR runtimes are 64-bit, VR runs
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

That is the Quest (Touch) layout. Other controllers get their own default
bindings; under SteamVR they can be changed in its controller binding UI.

| Control | Index | Vive wand | WMR |
|---|---|---|---|
| walk / turn | left / right stick | left / right trackpad | left / right stick |
| recentre | right stick click | — | right stick click |
| jump / duck | right A / B | right pad click / menu | right pad click / menu |
| use / reload | left A / B | left pad click / menu | left pad click / menu |
| flashlight / weapon select | left / right grip | left / right grip | left / right grip |
| attack / secondary | right / left trigger | right / left trigger | right / left trigger |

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
VKVR_RUNTIME=steamvr ./play_vr.sh   # or SteamVR (it starts by itself)
```

`play_vr.sh` uses the registered OpenXR runtime
(`~/.config/openxr/1/active_runtime.json`); without one it uses WiVRn if
installed, else SteamVR. `VKVR_RUNTIME=steamvr|wivrn` forces one.

`play_vr.sh` starts `vkvr-bridge` (log: `/tmp/vkvr-bridge.log`) and launches
the game through the renderer's `play_vulkan.sh` with the VR build. Game-side
messages (`vkvr: ...`) are in `/tmp/vk-play-stdout.log`. `./build/vkvr-bridge`
alone shows nothing until the game connects.

> **⚠️ VAC warning:** like the renderer, this hooks the game with `LD_PRELOAD`.
> Joining VAC-secured servers with it loaded can get your account VAC-banned.
> Use it offline or on servers you trust.

Not affiliated with or endorsed by the Sven Co-op team, Valve, Meta or the
ALVR project.

## Windows / MetaHookSv

```sh
./build-windows.sh   # build/win/: vkskeleton-vr.dll, vkvr-bridge.exe, openxr_loader.dll
```

Cross-built with MinGW-w64 (needs `i686-` and `x86_64-w64-mingw32` gcc,
Vulkan and OpenXR headers); the Khronos OpenXR loader (x64, 1.1.60) is
downloaded and checksum-verified. Install MetaHookSv as described in the
renderer's [docs/WINDOWS.md](vkskeleton/docs/WINDOWS.md), copy the three files
into `svencoop/metahook/plugins/` and list `vkskeleton-vr.dll` in
`svencoop/metahook/configs/plugins.lst` **instead of** `vkskeleton.dll` (it
contains the renderer). The plugin starts `vkvr-bridge.exe` itself when no
bridge is running: under Proton the bridge must live in the game's Wine
prefix, and this guarantees it. Logs: `%TEMP%\vkvr-game.log` and
`%TEMP%\vkvr-bridge.log` (under Proton:
`steamapps/compatdata/225840/pfx/drive_c/users/steamuser/AppData/Local/Temp/`).

Transport on Windows: a named pipe (`\\.\pipe\vkvr`) for the handshake, the
frame images as Win32 NT handles (`VK_KHR_external_memory_win32`) that the
bridge duplicates into the game process, and a `CreateFileMapping` block for
poses and input. Tested under Proton 9.0 with the headless bridge (below):
the handshake, the shared images and stereo frames work. The OpenXR path on
Windows / Proton has not been tried with a headset yet.

## SteamVR

- **Linux (native game):** `VKVR_RUNTIME=steamvr ./play_vr.sh`, or click
  *Set SteamVR as OpenXR runtime* in SteamVR's settings and use plain
  `./play_vr.sh`. The bridge starts SteamVR if it is not running.
- **Windows:** SteamVR is the OpenXR runtime when it is set as such in its
  settings (the default for SteamVR-only setups); the plugin starts the
  bridge itself.
- **Proton:** start SteamVR (headset on and seen) **before** the game.
  Proton records SteamVR's OpenXR setup when the game starts, and the
  bridge reaches SteamVR through Proton's `wineopenxr`. If the bridge cannot
  get a session it exits, the plugin notes it in `vkvr-game.log` and starts
  it again 15 s later.

Controller bindings for Touch, Index, Vive, WMR and the simple controller are
suggested to the runtime; SteamVR picks the one matching your controllers and
lets you rebind them.

SteamVR could not be tested end-to-end here: on Linux its compositor only runs
in direct mode on a real headset display, so the "null" test driver cannot
open a session. With it, the bridge got as far as the OpenXR instance and the
simulated HMD (`SteamVR/OpenXR : null`).

## Testing without a headset

`VKVR_HEADLESS=1` (or `vkvr-bridge --headless`) runs the bridge without
OpenXR: a fake headset (90° per eye, 64 mm apart; `VKVR_HEADLESS_SPIN=<deg/s>`
turns it, `VKVR_HEADLESS_EYE=WxH` sets the eye size, default 1024x1024) feeds
poses to the game, and every `VKVR_HEADLESS_SAVE` seconds (default 5) the
newest frame is saved as `vkvr-headless-N.ppm` in `VKVR_HEADLESS_DIR` (default:
the temp directory): both eyes side by side at the top, the HUD below. This
exercises the whole game ↔ bridge path. On Windows, set `VKVR_HEADLESS=1` for
the game; the bridge it starts inherits it.

## License

[MIT](LICENSE)
