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

> **Status:** milestone 1 — the 64-bit OpenXR bridge runs a stereo session on
> the headset (test pattern) and reads 6DoF head tracking. Not connected to
> the game yet.

## Try M1

```sh
./build.sh                 # needs libvulkan-dev, libopenxr-dev
./build/vkvr-bridge        # with WiVRn running and the Quest connected
```

Each eye shows a tinted checkerboard (red left, blue right) that flashes once a
second; the terminal prints the head pose once a second. Ctrl-C exits.

> **⚠️ VAC warning:** like the renderer, this hooks the game with `LD_PRELOAD`.
> Joining VAC-secured servers with it loaded can get your account VAC-banned.
> Use it offline or on servers you trust.

Not affiliated with or endorsed by the Sven Co-op team, Valve, Meta or the
ALVR project.

## License

[MIT](LICENSE)
