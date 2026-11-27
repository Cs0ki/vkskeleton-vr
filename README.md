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

> **Status:** milestone 2 (in testing) — the game's view follows the headset
> (3DoF) and is shown in both eyes (mono). Stereo and 6DoF parallax are M3.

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
