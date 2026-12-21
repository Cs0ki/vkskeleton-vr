# vkskeleton-vr — 6DoF VR for Sven Co-op (Linux)

Work in progress: play Sven Co-op in VR with 6DoF head tracking, built on the
[vkskeleton](https://github.com/cs0ki/vkskeleton) Vulkan renderer.

Target setup: **Meta Quest over Wi-Fi with [WiVRn](https://github.com/WiVRn/WiVRn)**
(an OpenXR runtime) on Linux; tested with a Quest 3 and WiVRn 26.9 (Flatpak).
The mod talks plain **OpenXR**, so other runtimes work too: **SteamVR**
(any headset it drives; bindings for Index, Vive and WMR controllers are
built in, see *SteamVR* below) and Monado.

It runs on Linux, preloaded into the native game.

Because Sven Co-op is a 32-bit game and VR runtimes are 64-bit, VR runs
in a separate 64-bit helper process that shares eye images and head poses with
the game. See [docs/DESIGN.md](docs/DESIGN.md) for the architecture and the
milestone plan.

> **Status:** milestone 5 (in testing) — stereo, 6DoF head tracking (room
> scale: walking around moves the player after you; crouching for real
> ducks the player), a laser pointer from the right hand, tracked
> controllers: the weapon is in your right hand and you aim with it; look at
> your left wrist like a watch for the chat, turn it over (inside of the
> wrist) for health and armour, both drawn with the game's own HUD sprites
> and console font from the game's messages; the HUD/menus on a panel in
> front of you, which you point at and click while a menu is open;
> Alyx-style weapon select: your weapons' HUD icons float in a
> ring around your hand; Sven Co-op's inventory in a backpack; two-handed aiming,
> controller buzz for shots and damage, a hand model on the left controller,
> a comfort vignette, real crouching, reaching out to use, crouch-jump and
> swinging melee weapons (see *From Team Beef's Lambda1VR and CSVR*).

| Control | Action |
|---|---|
| Left stick | walk (where the right hand points) |
| Right stick left/right | turn (snap 45°; `VKVR_SMOOTH_TURN=1` for smooth) |
| Right stick click | recentre (forward = where you look now) |
| Right grip (hold) | weapon select: move the hand onto a weapon, release |
| Either grip behind either shoulder, pull to the front | the backpack: Sven Co-op's inventory opens (point and click); again: closes |
| Right grip at your right hip (hold) | the crowbar (or wrench); let go: back to your gun |
| Right trigger / left trigger | attack / secondary attack |
| A / B | jump / duck |
| X / Y | use / reload |
| Left grip | with the left hand on the gun (near the right hand): hold to aim with both hands; with the hand on top of your head (a strap-on head lamp): flashlight on/off |
| Crouch down for real | duck |
| Reach out with the left hand | use (doors, buttons) |
| Swing a melee weapon | hit |
| Jump held, in the air | also ducks (crouch-jump) |
| **In a menu** (the game shows its cursor) | |
| Point with the right hand | the mouse (a dot shows where); the menu panel stays put |
| Right trigger / left trigger | left / right click |
| Right stick up/down | scroll |

That is the Quest (Touch) layout. Other controllers get their own default
bindings; under SteamVR they can be changed in its controller binding UI.

| Control | Index | Vive wand | WMR |
|---|---|---|---|
| walk / turn | left / right stick | left / right trackpad | left / right stick |
| recentre | right stick click | — | right stick click |
| jump / duck | right A / B | right pad click / menu | right pad click / menu |
| use / reload | left A / B | left pad click / menu | left pad click / menu |
| two-hand, flashlight / weapon select | left / right grip | left / right grip | left / right grip |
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

## From Team Beef's Lambda1VR and CSVR

[Lambda1VR](https://github.com/Team-Beef-Studios/Lambda1VR) (Half-Life) and
[CSVR](https://github.com/Team-Beef-Studios/CSVR) (Counter-Strike) are Team
Beef's VR ports of the GoldSrc games for the Quest. These features follow
their designs; the code is written for this mod (theirs is GPL, this is MIT,
so none of it is copied):

- **Two-handed aiming** (Lambda1VR's weapon stabilisation): bring the left
  hand to the gun (within 35 cm of the right) and hold the left grip: the gun
  points from your right hand through your left, which steadies rifles.
  The left hand gets a short buzz when it takes hold. The flashlight moved
  off the bare grip (it went on by accident): put the left hand on top of
  your head, where a strap-on head lamp sits (3–35 cm above your eyes,
  within 18 cm of the middle), then press the grip.
- **Backpack** (Into the Radius / Lambda1VR style, basic): Sven Co-op's
  inventory (the items maps give you: keys, cards, parts) is in a backpack.
  Reach behind either shoulder with either hand (the controller buzzes
  when it is there), take hold with that hand's grip and pull it round to
  the front: the game's own Inventory menu opens on the panel in front of
  you. Point and click like any menu: pick an item, then Activate Item,
  Drop Item or Drop All Items. Pull the backpack again (or press the
  menu's X) to close it. Let go before pulling it round: nothing. The
  weapons stay on the weapon ring (right grip in front of you).
- **Crowbar on the hip** (Lambda1VR's quick crowbar, moved off the
  shoulder for the backpack): put the right hand at your right hip (35–95
  cm below your eyes, standing or sitting; a light buzz when it is there)
  and hold the right grip: the crowbar (or pipe wrench, or another melee
  weapon) is in your hand and you can swing it; let go and your gun is
  back.
- **Controller buzz** (both): your shots buzz the gun hand (harder for
  shotguns, the RPG, the Gauss, magnums; lighter for automatics), both hands
  while two-handed; damage buzzes both hands; a tick as the hand moves onto
  a weapon on the wheel.
- **Per-weapon grips** (CSVR's `vr_weapons.cfg`): each weapon model can have
  its own grip position and a small pitch/yaw turn so its barrel follows the
  laser, kept in `svencoop/vkvr_grips.cfg`. In the console, with the weapon
  in hand: `vr_grip` shows it, `vr_grip right up back [pitch yaw]` sets it,
  `vr_grip_adjust dright dup dback [dpitch dyaw]` nudges it (bind it to keys
  to tune in the headset: `bind kp_8 "vr_grip_adjust 0 0.5 0"`),
  `vr_grip_reset` goes back to `VKVR_VM_OFFSET`. Units are game units
  (about an inch), right/up/back in the game's view.
- **Off-hand model** (CSVR's `v_hand.mdl`): a gloved hand on the left
  controller; it points its finger while you hold use or the left trigger.
  The model is not part of this repository (it comes from Valve's
  Counter-Strike art): `tools/fetch_models.sh` downloads it from CSVR (pinned
  commit, SHA-256 checked) into `svencoop_addon/models/vkvr/v_hand.mdl`.
  Without it nothing is drawn; `VKVR_OFFHAND=0` hides it.
- **Comfort vignette** (Lambda1VR's comfort mask, CSVR's vignette):
  `VKVR_VIGNETTE=0.7` darkens the edges of the view while the sticks move or
  smoothly turn you (0 = off, the default; 1 = black edges).
- **Real crouching** (Lambda1VR's `vr_enable_crouching`): with your head
  `VKVR_CROUCH` metres (default 0.3; 0 = off) below where it was at the
  start or the last recentre, the player ducks; it stands up 5 cm above
  that. The game's duck lowers its view by 34 units on top of your own drop,
  so while ducked the camera follows your head instead, but never above the
  top of the ducked body (so it does not poke through vent ceilings). The
  duck button still works as before. Recentre while standing.
- **Height** (`vr_height_adjust`): `VKVR_HEIGHT` metres (default 0) added
  to your head height, e.g. for a taller view; seated play needs nothing,
  since the start pose is the game's standing eye height.
- **Reach out to use** (`vr_gesture_triggered_use`): the left hand more than
  `VKVR_USE_REACH` metres (default 0.45; 0 = off) out from your head,
  sideways or ahead, holds use, aimed at that hand (the gun keeps its aim
  while you shoot). Not while the hand is on the gun. A short buzz when it
  starts. Only the left hand: the right one aims.
- **Crouch-jump** (`vr_quick_crouchjump`): holding jump while in the air
  also ducks, which lifts your legs onto crates and into vents. Not while
  swimming (duck is "down" in water). `VKVR_CROUCH_JUMP=0` turns it off.
- **Swing melee weapons** (Lambda1VR's crowbar): with a melee weapon in
  hand (crowbar, wrench, knife, any first-slot weapon but the medkit and
  grapple), a real swing hits once, towards the club: the club's tip
  faster than `VKVR_SWING` m/s (default 2.5; 0 = off) and, over the last
  0.3 s, travelling at least 35 cm and ending 25 cm or more from where it
  started. Wrist flicks, jiggling and walking do not count. The next swing
  needs the hand to slow down first (the wind-up). The trigger still works. The hit itself is
  the game's: it lands within the weapon's reach along that direction, not
  where the club model touches.
- **Turning**: `VKVR_SNAP_ANGLE` (degrees, default 45),
  `VKVR_TURN_SPEED` (smooth turn, degrees per second, default 120). The
  walk stick now has a round dead zone and speeds up from zero at its edge,
  so slow walking is easy.

**Menus** (any game menu or dialog with a mouse cursor: the main menu,
the mission briefing, votes): while the cursor is up the HUD panel stops
following your head and stays where it was, upright, so you can point at
it. The right hand's laser moves the game's mouse (a dot marks the spot),
the right trigger left-clicks, the left trigger right-clicks, and the right
stick up/down scrolls. The triggers do not shoot until you let go of them
after the menu closes. This uses the game's own SDL (it moves the system
mouse pointer while a menu is open).

Tips: set the game's FOV to ~110–120 (`default_fov 115`) so the engine does
not cull what the eyes see at the edges.

## Build and play

```sh
git submodule update --init      # the vkskeleton renderer
./build.sh                       # build/vkvr-bridge + build/vkskeleton-vr.so
tools/fetch_models.sh            # optional: the off-hand model (from CSVR)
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

## SteamVR

`VKVR_RUNTIME=steamvr ./play_vr.sh`, or click *Set SteamVR as OpenXR
runtime* in SteamVR's settings and use plain `./play_vr.sh`. The bridge starts
SteamVR if it is not running.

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
exercises the whole game ↔ bridge path. `VKVR_HEADLESS_HANDS=1` adds fake
controllers (right hand at the hip, left hand out to the left), `=2` puts the
left hand on a rifle's foregrip; `VKVR_HEADLESS_BUTTONS=<bits>` holds
`VKVR_BTN_*` buttons (`64`: left grip, i.e. two-handed with `=2`;
`64@10`: pressed for 10 s every 20 s). The fake hands do not move, so the
backpack and the gestures are left to the unit tests.

## License

[MIT](LICENSE)
