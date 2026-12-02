# VR mod (6DoF) — design

Goal: play Sven Co-op in a VR headset with 6DoF head tracking, built on the
`vkskeleton` Vulkan renderer. Target setup: Meta Quest over Wi-Fi with
**WiVRn**, an OpenXR runtime for Linux. The mod only talks OpenXR, so
SteamVR (native on Linux and Windows; under Proton through `wineopenxr`) and
Monado work as well. Bindings are suggested for the Touch, Index, Vive, WMR
and simple controller profiles. If the runtime cannot name the Vulkan device
(SteamVR's null driver), the bridge falls back to the discrete GPU.

## The hard constraint: 32-bit game, 64-bit VR runtime

Sven Co-op (`svencoop_linux`, `hw.so`) is a 32-bit process. SteamVR's OpenXR
runtime is 64-bit and cannot be loaded into it. So VR runs in a separate
process:

```
 svencoop_linux (32-bit)                      vkvr-bridge (64-bit)
 ┌──────────────────────────────┐            ┌──────────────────────────────┐
 │ vkskeleton.so                │  poses     │ OpenXR session (Vulkan)      │
 │  - V_CalcRefdef: head pose   │◀───────────│  xrWaitFrame / xrLocateViews │
 │  - renders left/right eye    │  shared    │                              │
 │    into shared VkImages      │──images───▶│  copy → OpenXR swapchains    │
 │  - CL_CreateMove: controller │  + sync    │  xrEndFrame (projection +    │
 │    movement / turning        │◀──input────│   HUD quad layer)            │
 └──────────────────────────────┘            └──────────────────────────────┘
          same GPU (RADV)                              ↓ SteamVR → ALVR → Quest
```

- **Image sharing:** the bridge allocates exportable frame images (ring of
  3; both eyes side by side, HUD below) and hands them to the game, which
  imports them into its own `VkDevice` (device UUIDs must match) and copies
  each finished frame into one:

  | | Linux | Windows / MetaHookSv (native or Proton) |
  |---|---|---|
  | Handshake | abstract Unix socket `vkvr-<uid>` | named pipe `\\.\pipe\vkvr` |
  | Image memory | `VK_KHR_external_memory_fd`, fds via `SCM_RIGHTS` | `VK_KHR_external_memory_win32` NT handles, `DuplicateHandle`d into the game (pid in the hello) |
  | Pose/input block | `memfd` + `mmap` | `CreateFileMapping` + `MapViewOfFile` |
  | Bridge start | `play_vr.sh` | the game plugin (same Wine prefix under Proton) |
- **Sync:** exported semaphores (`VK_KHR_external_semaphore_fd`) signal "eye
  images ready"; the bridge copies into the OpenXR swapchain images and submits
  the frame. Game frames and headset frames are decoupled: each `xrEndFrame`
  uses the newest finished game frame and the runtime reprojects.
- **Poses and input:** a small shared-memory block (seqlock) carries the
  predicted per-eye poses and FOVs for the next display time, plus controller
  state (thumbsticks, buttons, grip/aim poses), from the bridge to the game.

## Game side (vkskeleton-vr.so / vkskeleton-vr.dll)

1. **Head-driven view** — the existing `V_CalcRefdef` hook (also used by the
   freecam): view origin = player eye position + HMD position (metres →
   GoldSrc units, 1 m ≈ 39.37 units, recentred on request); view angles = HMD
   orientation combined with the player's body yaw. The engine then culls and
   renders from the head position. The game's field of view must cover both
   eyes (`default_fov` ≈ 110–120), otherwise the edges are culled.
2. **Stereo by replay** — the engine still produces one frame. Each frame's
   command list is already recorded with per-draw matrices; for perspective
   draws the render side stores *projection* and *modelview* separately and
   replays the frame twice:
   `M_eye = P_eye(OpenXR FOV, game near/far) · T_eye(±IPD/2) · ModelView`.
   Mirrors, clears, stencil and copies replay per eye as well.
3. **HUD** — orthographic draws (HUD, console, menus) are rendered into a
   separate image shown as an OpenXR quad layer in front of the player.
4. **Controls** — through the `CL_CreateMove` hook: left thumbstick →
   `forwardmove` / `sidemove`, right thumbstick → snap/smooth turn (adds to the
   player's yaw), triggers/buttons → `buttons` (attack, jump, duck, use).
   First version aims with the head (gaze); controller aiming later.
5. **6DoF limits** — real head movement moves the camera, not the player's
   collision body; large room-scale movement therefore lets the camera
   drift from the body. Planned mitigation: slowly re-centre the body under the
   head through movement commands, and clamp the camera offset.

## Repository layout

This project is kept separate from the renderer
(`vkskeleton`, <https://github.com/cs0ki/vkskeleton>):

- `bridge/` — the 64-bit OpenXR process (`vkvr-bridge`); needs nothing from the
  renderer (M1).
- `vkskeleton/` — the renderer as a pinned **git submodule** (added at M2).
- `game/` — the game-side VR code, built together with the renderer into the
  preloaded library (M2+). Any hook points it needs inside the renderer are
  added upstream in `vkskeleton` as small, generic extension points, not VR
  code.

## Milestones

| # | Deliverable | Testable how |
|---|---|---|
| M1 ✅ | `vkvr-bridge` (64-bit): OpenXR session, test pattern in both eyes, logs head pose | Done: Quest 3 on WiVRn 26.9, session reaches FOCUSED, 6DoF pose logged, clean exit |
| M2 ✅ | Shared eye images + pose IPC; game renders its normal (mono) view into both eyes with 3DoF head look | Done: world turns with the head on the Quest 3 (GUI baked into the image) |
| M3 ✅ | Stereo replay with per-eye matrices + 6DoF head position | Done: stereo depth and head movement work on the Quest 3 |
| M4 ✅ | HUD quad layer, controller locomotion, turning, buttons | Playable with Quest controllers |
| M5 🧪 | Tracked controllers: weapon in the right hand (aim with it), health/armour on the left wrist, Alyx-style weapon wheel | Feels like a VR shooter |
| M6 | Comfort/polish: IPD/scale settings, vignette, frame pacing, body follows head | — |

## Prerequisites on this machine (installed by the user)

- **WiVRn** (Flatpak `io.github.wivrn.wivrn`) with the matching WiVRn app on
  the Quest; it registers itself as the active OpenXR runtime.
- OpenXR development files for the 64-bit bridge: `libopenxr-dev` and
  `libopenxr-loader1` (Debian packages).

## Risks

- Wireless streaming (WiVRn/ALVR) adds encode/stream latency; the game's own frame rate must stay high
  (≥ 72–90 fps) for comfort, since stereo replay doubles GPU draw work.
- Engine culling and server-side entity visibility follow the player, not the
  head (same limitation as the freecam for large head movements).
- VAC: same warning as the renderer — use offline or on trusted servers.
