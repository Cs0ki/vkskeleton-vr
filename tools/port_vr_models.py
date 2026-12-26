#!/usr/bin/env python3
"""
Port VR viewmodels, off-hand models, companion sounds, and per-weapon grip
calibrations from Team Beef's Lambda1VR and CSVR into Sven Co-op's
svencoop_addon/ directory for vkskeleton-vr.

Stock Sven Co-op files in svencoop/models/ are never modified; all ported
assets go into svencoop_addon/ (with a manifest for clean --uninstall) and
weapon grips are written inside a managed block in svencoop/vkvr_grips.cfg.

Binary porting performed on GoldSrc v10 studio MDLs (IDST):
  1. Sequence remapping/extension: appends a 4-byte-aligned mstudioseqdesc_t
     table referencing the original untouched animindex/eventindex data so
     every weapon matches Sven Co-op's exact sequence indices and count.
  2. Linux event-sound normalization: converts Windows backslashes and
     mismatched casing in event 5004 sound paths (e.g. weapons\\m3_pump.wav ->
     weapons/m3_pump.wav, SAW_reload_new.wav -> saw_reload_new.wav).
  3. Companion sound installation: extracts missing .wav files referenced by
     MDL sound events from Lambda1VR's APK into svencoop_addon/sound/.
  4. Grip calibration: writes eye-space grip offsets into svencoop/vkvr_grips.cfg
     (0 0 0 for origin-centered Lambda1VR models; converted vr_weapons.cfg
     pivots for CSVR models).
"""

import argparse
import hashlib
import json
import os
import shutil
import struct
import sys
import urllib.request
import zipfile
from pathlib import Path

LAMBDA1VR_TAG = "v1.7.4"
LAMBDA1VR_APK_URL = (
    f"https://github.com/Team-Beef-Studios/Lambda1VR/releases/download/"
    f"{LAMBDA1VR_TAG}/lambda1vr-{LAMBDA1VR_TAG}.apk"
)
LAMBDA1VR_APK_SHA256 = (
    "23e0d2ecb230ca49a4e23bead213735c3ac6097cf46aa741fac76b184adece48"
)
CSVR_COMMIT = "0a0075e55d9077f4fc2f54029f801f9b1dcf9e2d"
CSVR_RAW_BASE = (
    f"https://raw.githubusercontent.com/Team-Beef-Studios/CSVR/{CSVR_COMMIT}"
    f"/3rdparty/cs16client-extras/models"
)

GRIPS_BEGIN = "# BEGIN vkvr-models (managed by tools/port_vr_models.py)"
GRIPS_END = "# END vkvr-models"
MANIFEST_REL = ".vkvr-models-manifest.json"

# Sequence remap tables: list of source sequence indices in target order.
# None means keep source sequences as-is (exact or superset match).
REMAP_SHOTGUN_11 = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 2]
REMAP_SPORE_10 = [0, 1, 2, 3, 4, 5, 6, 7, 8, 4]
REMAP_SAW_17 = [0, 1, 2, 3, 4, 5, 6, 7, 8, 5, 1, 6, 7, 8, 2, 3, 4]
# Sven v_m16a2: draw, holster, idle, fidget, shoot_1, shoot_2, reload_m16, launch, reload_m203
# L1VR v_9mmar: 0:longidle_1, 1:longidle_2, 2:grenade, 3:reload, 4:deploy, 5:shoot_1, 6:shoot_2, 7:shoot_3
REMAP_M16A2_9 = [4, 4, 0, 1, 5, 6, 3, 2, 3]
# Sven v_uzi: 0:idle1, 1:idle2, 2:idle3, 3:reload, 4:draw, 5:shoot, 6:draw, 7:idle2,
#             8:akimbo_pull, 9:akimbo_idle, 10:reload_r, 11:reload_l, 12:reload_both,
#             13..15:shoot, 16:akimbo_draw
# L1VR AoMDC/v_uzi: 0:idle, 1:reload, 2:draw, 3:shoot_1, 4:shoot_2, 5:shoot_3
REMAP_UZI_17 = [0, 0, 0, 1, 2, 3, 2, 0, 2, 0, 1, 1, 1, 3, 4, 5, 2]
# Sven hunger/v_shovel (15): idle, idle2, idle3, draw, loli, hit1, miss1, hit2, miss2, hit3, miss3,
#                            stab_charge, stab_hit, stab_miss, stab_idle
# L1VR Hunger/v_shovel (11): 0:idle1, 1:draw, 2:holster, 3:attack1, 4:attack1miss,
#                            5:attack2, 6:attack2hit, 7:attack3, 8:attack3hit, 9:idle2, 10:idle3
REMAP_SHOVEL_15 = [0, 9, 10, 1, 2, 3, 4, 6, 5, 8, 7, 1, 6, 4, 0]
# Sven hunger/v_hunger9mmhandgun (11): adds 10:remsilencer
# L1VR Hunger/v_9mmhandgun (10): 0..9 match, 9:add_silencer
REMAP_HUNGER_PISTOL_11 = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 9]
# L1VR models/v_9mmhandgun (9): 0..8 match Sven; pad 9 for hlclassic (10 seqs)
REMAP_PISTOL_10 = [0, 1, 2, 3, 4, 5, 6, 7, 8, 8]
# HL1/HLVR v_rpg (9): idle..idle2; hlclassic/v_rpg (10) adds 9:fidget2 -> idle2(8)
REMAP_RPG_10 = [0, 1, 2, 3, 4, 5, 6, 7, 8, 8]
# HLVR HD v_shotgun (8): sm_idle, shoot, shoot_big, reload, pump, start_reload, idle4, deepidle
# -> Sven 11-seq shotgun: insert draw/reholster(0,0) at 6,7 and shoot_double(2) at 10
REMAP_HLVR_HD_SHOTGUN_11 = [0, 1, 2, 3, 4, 5, 0, 0, 6, 7, 2]
REMAP_HLVR_HD_SHOTGUN_10 = [0, 1, 2, 3, 4, 5, 0, 0, 6, 7]
# Sven bshift/v_9mmar (9): longidle, idle1, grenade, reload, deploy, deploy, shoot, shoot, shoot
REMAP_BSHIFT_9MMAR_9 = [0, 1, 2, 3, 4, 4, 5, 6, 7]
# Sven hunger/weapons/colt/v_1911 (10): idle, shoot, shoot_empty, reload, reload_empty, draw, holster, fidget1..3
# L1VR models/v_9mmhandgun (9): 0:longidle, 1:idle_1, 2:idle_2, 3:fire1, 4:fire_last, 5:reload_empty, 6:reload, 7:deploy, 8:idle_3
REMAP_COLT_1911_10 = [0, 3, 4, 6, 5, 7, 8, 1, 2, 0]
# Sven hunger/weapons/m16a1/v_m16 (6): idle_fidget, idle, reload, reload_empty, deploy, fire
# L1VR models/v_9mmar (8): 0:longidle_1, 1:longidle_2, 2:grenade, 3:reload, 4:deploy, 5:shoot_1, 6:shoot_2, 7:shoot_3
REMAP_HUNGER_M16_6 = [1, 0, 3, 3, 4, 5]
# Sven hunger/weapons/spanner/v_spanner (8): idle, attack, attack2, fixit, draw, holster, idle2, idle3
# L1VR Hunger/v_tfc_spanner (6): 0:idle, 1:attack1, 2:attack2, 3:use, 4:draw, 5:holster
REMAP_HUNGER_SPANNER_8 = [0, 1, 2, 3, 4, 5, 0, 0]

# Default eye-space grips (right, up, back, pitch, yaw) for Lambda1VR models.
# Origin-centered VR models sit at (0, 0, 0); tripmine sits at X=12..18.
GRIP_ZERO = (0.0, 0.0, 0.0, 0.0, 0.0)
GRIP_TRIPMINE = (0.0, 0.0, -14.0, 0.0, 0.0)

# Authentic Half-Life 1 VR models from maxmakesmods/Half-Life-VR
# (rebuilt with full 3D back-faces for 6DoF VR; pitched to align Vive-wand
# grip pose onto OpenXR aim/pose straight along the laser).
HLVR_HD_GRIPS = {
    "v_357.mdl": (0.0, 0.0, 0.0, 77.0, 0.0),
    "v_9mmar.mdl": (0.0, 0.0, 0.0, 56.9, 0.0),
    "v_9mmhandgun.mdl": (0.0, 0.0, 0.0, 77.3, 0.0),
    "v_crossbow.mdl": (0.0, 0.0, 0.0, 49.9, 0.0),
    "v_crowbar.mdl": (0.0, 0.0, 0.0, 65.0, 0.0),
    "v_egon.mdl": (0.0, 0.0, 6.0, 82.7, 0.0),
    "v_gauss.mdl": (0.0, 0.0, 0.0, 62.8, 0.0),
    "v_grenade.mdl": (0.0, -3.0, 0.0, 65.0, 0.0),
    "v_hgun.mdl": (0.0, -4.0, 0.0, 63.0, 0.0),
    "v_rpg.mdl": (0.0, 0.0, 0.0, 89.0, 0.0),
    "v_satchel.mdl": (0.0, -2.0, 0.0, 65.0, 0.0),
    "v_satchel_radio.mdl": (0.0, -1.0, 0.0, 65.0, 0.0),
    "v_shotgun.mdl": (0.0, 0.0, 0.0, 70.9, 0.0),
    "v_squeak.mdl": (0.0, -2.5, 0.0, 65.0, 0.0),
    "v_tripmine.mdl": (-3.5, -3.5, 3.0, 65.0, 0.0),
}
HLVR_SD_GRIPS = {
    "v_357.mdl": (0.0, 0.0, 0.0, 75.8, 0.0),
    "v_9mmar.mdl": (0.0, 0.0, 0.0, 67.3, 0.0),
    "v_9mmhandgun.mdl": (0.0, 0.0, 0.0, 66.5, 0.0),
    "v_crossbow.mdl": (0.0, 0.0, 0.0, 40.6, 0.0),
    "v_crowbar.mdl": (0.0, 0.0, 0.0, 65.0, 0.0),
    "v_egon.mdl": (0.0, 0.0, 7.0, 90.0, 0.0),
    "v_gauss.mdl": (0.0, 0.0, 0.0, 61.9, 0.0),
    "v_grenade.mdl": (0.0, -2.5, 0.0, 65.0, 0.0),
    "v_hgun.mdl": (0.0, -3.0, 0.0, 68.8, 0.0),
    "v_rpg.mdl": (0.0, 0.0, 0.0, 88.0, 0.0),
    "v_satchel.mdl": (0.0, -2.0, 0.0, 65.0, 0.0),
    "v_satchel_radio.mdl": (0.0, -1.5, 0.0, 65.0, 0.0),
    "v_shotgun.mdl": (0.0, 0.0, 0.0, 62.3, 0.0),
    "v_squeak.mdl": (0.0, -2.0, 0.0, 65.0, 0.0),
    "v_tripmine.mdl": (-3.5, -3.5, 3.0, 65.0, 0.0),
}

# Authentic Classic 1998 SD Half-Life 1 VR models from maxmakesmods/Half-Life-VR
# (all 15 HL1 weapons use Classic SD models rebuilt with full 3D back-faces for
# 6DoF VR; v_m16a2 uses HLVR's classic M4A1+M203 so MP5 and M16 stay distinct).
# Tuple: (target_rel_under_models, hlvr_rel_under_art_models, seq_remap, grip)
HLVR_MODELS = [
    # Root Sven Co-op HL1 weapons (Classic 1998 SD VR)
    ("v_357.mdl", "SD/v_357.mdl", None, HLVR_SD_GRIPS["v_357.mdl"]),
    ("v_9mmar.mdl", "SD/v_9mmar.mdl", None, HLVR_SD_GRIPS["v_9mmar.mdl"]),
    ("v_9mmhandgun.mdl", "SD/v_9mmhandgun.mdl", None, HLVR_SD_GRIPS["v_9mmhandgun.mdl"]),
    ("v_crossbow.mdl", "SD/v_crossbow.mdl", None, HLVR_SD_GRIPS["v_crossbow.mdl"]),
    ("v_crowbar.mdl", "SD/v_crowbar.mdl", None, HLVR_SD_GRIPS["v_crowbar.mdl"]),
    ("v_egon.mdl", "SD/v_egon.mdl", None, HLVR_SD_GRIPS["v_egon.mdl"]),
    ("v_gauss.mdl", "SD/v_gauss.mdl", None, HLVR_SD_GRIPS["v_gauss.mdl"]),
    ("v_grenade.mdl", "SD/v_grenade.mdl", None, HLVR_SD_GRIPS["v_grenade.mdl"]),
    ("v_hgun.mdl", "SD/v_hgun.mdl", None, HLVR_SD_GRIPS["v_hgun.mdl"]),
    ("v_m16a2.mdl", "v_9mmar.mdl", REMAP_M16A2_9, HLVR_HD_GRIPS["v_9mmar.mdl"]),
    ("v_rpg.mdl", "SD/v_rpg.mdl", None, HLVR_SD_GRIPS["v_rpg.mdl"]),
    ("v_satchel.mdl", "SD/v_satchel.mdl", None, HLVR_SD_GRIPS["v_satchel.mdl"]),
    ("v_satchel_radio.mdl", "SD/v_satchel_radio.mdl", None, HLVR_SD_GRIPS["v_satchel_radio.mdl"]),
    ("v_shotgun.mdl", "SD/v_shotgun.mdl", REMAP_SHOTGUN_11, HLVR_SD_GRIPS["v_shotgun.mdl"]),
    ("v_squeak.mdl", "SD/v_squeak.mdl", None, HLVR_SD_GRIPS["v_squeak.mdl"]),
    ("v_tripmine.mdl", "SD/v_tripmine.mdl", None, HLVR_SD_GRIPS["v_tripmine.mdl"]),
    # hlclassic -> Authentic 1998 Classic SD Half-Life 1 VR models
    ("hlclassic/v_357.mdl", "SD/v_357.mdl", None, HLVR_SD_GRIPS["v_357.mdl"]),
    ("hlclassic/v_9mmAR.mdl", "SD/v_9mmar.mdl", None, HLVR_SD_GRIPS["v_9mmar.mdl"]),
    ("hlclassic/v_9mmhandgun.mdl", "SD/v_9mmhandgun.mdl", None, HLVR_SD_GRIPS["v_9mmhandgun.mdl"]),
    ("hlclassic/v_HGun.mdl", "SD/v_hgun.mdl", None, HLVR_SD_GRIPS["v_hgun.mdl"]),
    ("hlclassic/v_crossbow.mdl", "SD/v_crossbow.mdl", None, HLVR_SD_GRIPS["v_crossbow.mdl"]),
    ("hlclassic/v_crowbar.mdl", "SD/v_crowbar.mdl", None, HLVR_SD_GRIPS["v_crowbar.mdl"]),
    ("hlclassic/v_egon.mdl", "SD/v_egon.mdl", None, HLVR_SD_GRIPS["v_egon.mdl"]),
    ("hlclassic/v_gauss.mdl", "SD/v_gauss.mdl", None, HLVR_SD_GRIPS["v_gauss.mdl"]),
    ("hlclassic/v_grenade.mdl", "SD/v_grenade.mdl", None, HLVR_SD_GRIPS["v_grenade.mdl"]),
    ("hlclassic/v_rpg.mdl", "SD/v_rpg.mdl", REMAP_RPG_10, HLVR_SD_GRIPS["v_rpg.mdl"]),
    ("hlclassic/v_satchel.mdl", "SD/v_satchel.mdl", None, HLVR_SD_GRIPS["v_satchel.mdl"]),
    ("hlclassic/v_satchel_radio.mdl", "SD/v_satchel_radio.mdl", None, HLVR_SD_GRIPS["v_satchel_radio.mdl"]),
    ("hlclassic/v_shotgun.mdl", "SD/v_shotgun.mdl", None, HLVR_SD_GRIPS["v_shotgun.mdl"]),
    ("hlclassic/v_squeak.mdl", "SD/v_squeak.mdl", None, HLVR_SD_GRIPS["v_squeak.mdl"]),
    ("hlclassic/v_tripmine.mdl", "SD/v_tripmine.mdl", None, HLVR_SD_GRIPS["v_tripmine.mdl"]),
    # hl
    ("hl/v_9mmar.mdl", "SD/v_9mmar.mdl", None, HLVR_SD_GRIPS["v_9mmar.mdl"]),
    ("hl/v_shotgun.mdl", "SD/v_shotgun.mdl", None, HLVR_SD_GRIPS["v_shotgun.mdl"]),
    # bshift (Classic 1998 SD VR)
    ("bshift/v_357.mdl", "SD/v_357.mdl", None, HLVR_SD_GRIPS["v_357.mdl"]),
    ("bshift/v_9mmar.mdl", "SD/v_9mmar.mdl", REMAP_BSHIFT_9MMAR_9, HLVR_SD_GRIPS["v_9mmar.mdl"]),
    ("bshift/v_9mmhandgun.mdl", "SD/v_9mmhandgun.mdl", None, HLVR_SD_GRIPS["v_9mmhandgun.mdl"]),
    ("bshift/v_crossbow.mdl", "SD/v_crossbow.mdl", None, HLVR_SD_GRIPS["v_crossbow.mdl"]),
    ("bshift/v_crowbar.mdl", "SD/v_crowbar.mdl", None, HLVR_SD_GRIPS["v_crowbar.mdl"]),
    ("bshift/v_egon.mdl", "SD/v_egon.mdl", None, HLVR_SD_GRIPS["v_egon.mdl"]),
    ("bshift/v_gauss.mdl", "SD/v_gauss.mdl", None, HLVR_SD_GRIPS["v_gauss.mdl"]),
    ("bshift/v_grenade.mdl", "SD/v_grenade.mdl", None, HLVR_SD_GRIPS["v_grenade.mdl"]),
    ("bshift/v_hgun.mdl", "SD/v_hgun.mdl", None, HLVR_SD_GRIPS["v_hgun.mdl"]),
    ("bshift/v_m16a2.mdl", "v_9mmar.mdl", None, HLVR_HD_GRIPS["v_9mmar.mdl"]),
    ("bshift/v_rpg.mdl", "SD/v_rpg.mdl", None, HLVR_SD_GRIPS["v_rpg.mdl"]),
    ("bshift/v_satchel.mdl", "SD/v_satchel.mdl", None, HLVR_SD_GRIPS["v_satchel.mdl"]),
    ("bshift/v_satchel_radio.mdl", "SD/v_satchel_radio.mdl", None, HLVR_SD_GRIPS["v_satchel_radio.mdl"]),
    ("bshift/v_shotgun.mdl", "SD/v_shotgun.mdl", None, HLVR_SD_GRIPS["v_shotgun.mdl"]),
    ("bshift/v_squeak.mdl", "SD/v_squeak.mdl", None, HLVR_SD_GRIPS["v_squeak.mdl"]),
    ("bshift/v_tripmine.mdl", "SD/v_tripmine.mdl", None, HLVR_SD_GRIPS["v_tripmine.mdl"]),
    # opfor shared HL1 weapons (Classic 1998 SD VR; OpFor-unique remain from Lambda1VR)
    ("opfor/v_357.mdl", "SD/v_357.mdl", None, HLVR_SD_GRIPS["v_357.mdl"]),
    ("opfor/v_9mmar.mdl", "SD/v_9mmar.mdl", None, HLVR_SD_GRIPS["v_9mmar.mdl"]),
    ("opfor/v_9mmhandgun.mdl", "SD/v_9mmhandgun.mdl", None, HLVR_SD_GRIPS["v_9mmhandgun.mdl"]),
    ("opfor/v_crossbow.mdl", "SD/v_crossbow.mdl", None, HLVR_SD_GRIPS["v_crossbow.mdl"]),
    ("opfor/v_crowbar.mdl", "SD/v_crowbar.mdl", None, HLVR_SD_GRIPS["v_crowbar.mdl"]),
    ("opfor/v_egon.mdl", "SD/v_egon.mdl", None, HLVR_SD_GRIPS["v_egon.mdl"]),
    ("opfor/v_gauss.mdl", "SD/v_gauss.mdl", None, HLVR_SD_GRIPS["v_gauss.mdl"]),
    ("opfor/v_grenade.mdl", "SD/v_grenade.mdl", None, HLVR_SD_GRIPS["v_grenade.mdl"]),
    ("opfor/v_m16a2.mdl", "v_9mmar.mdl", REMAP_M16A2_9, HLVR_HD_GRIPS["v_9mmar.mdl"]),
    ("opfor/v_rpg.mdl", "SD/v_rpg.mdl", None, HLVR_SD_GRIPS["v_rpg.mdl"]),
    ("opfor/v_satchel.mdl", "SD/v_satchel.mdl", None, HLVR_SD_GRIPS["v_satchel.mdl"]),
    ("opfor/v_satchel_radio.mdl", "SD/v_satchel_radio.mdl", None, HLVR_SD_GRIPS["v_satchel_radio.mdl"]),
    ("opfor/v_shotgun.mdl", "SD/v_shotgun.mdl", None, HLVR_SD_GRIPS["v_shotgun.mdl"]),
    ("opfor/v_squeak.mdl", "SD/v_squeak.mdl", None, HLVR_SD_GRIPS["v_squeak.mdl"]),
    ("opfor/v_tripmine.mdl", "SD/v_tripmine.mdl", None, HLVR_SD_GRIPS["v_tripmine.mdl"]),
    # mrc shared HL1 weapons (Classic 1998 SD VR)
    ("mrc/v_357.mdl", "SD/v_357.mdl", None, HLVR_SD_GRIPS["v_357.mdl"]),
    ("mrc/v_9mmar.mdl", "SD/v_9mmar.mdl", None, HLVR_SD_GRIPS["v_9mmar.mdl"]),
    ("mrc/v_9mmhandgun.mdl", "SD/v_9mmhandgun.mdl", None, HLVR_SD_GRIPS["v_9mmhandgun.mdl"]),
    ("mrc/v_rpg.mdl", "SD/v_rpg.mdl", None, HLVR_SD_GRIPS["v_rpg.mdl"]),
    ("mrc/v_shotgun.mdl", "SD/v_shotgun.mdl", REMAP_SHOTGUN_11, HLVR_SD_GRIPS["v_shotgun.mdl"]),
    # Bundled map HL1 variants (Classic 1998 SD VR)
    ("adamr/weapons/gold357/v_gold357.mdl", "SD/v_357.mdl", None, HLVR_SD_GRIPS["v_357.mdl"]),
    ("adamr/weapons/gold357/v_gold357_op4.mdl", "SD/v_357.mdl", None, HLVR_SD_GRIPS["v_357.mdl"]),
    ("bmt/crowbar/v_crowbar.mdl", "SD/v_crowbar.mdl", None, HLVR_SD_GRIPS["v_crowbar.mdl"]),
    ("mommamesa/v_megagauss.mdl", "SD/v_gauss.mdl", None, HLVR_SD_GRIPS["v_gauss.mdl"]),
    ("mommamesa/v_shotgun.mdl", "SD/v_shotgun.mdl", None, HLVR_SD_GRIPS["v_shotgun.mdl"]),
    ("mustardf/v_blacksnark.mdl", "SD/v_squeak.mdl", None, HLVR_SD_GRIPS["v_squeak.mdl"]),
    ("svencooprpg2/v_xbow.mdl", "SD/v_crossbow.mdl", None, HLVR_SD_GRIPS["v_crossbow.mdl"]),
]

HLVR_EXTRA_HANDS = [
    ("vkvr/v_hand_hlvr_hev.mdl", "v_hand_hevsuit.mdl"),
    ("vkvr/v_hand_hlvr_labcoat.mdl", "v_hand_labcoat.mdl"),
]

# Mapping: (target_rel_under_models, l1vr_asset_rel_under_assets, seq_remap, grip)
LAMBDA1VR_ROOT_MODELS = [
    ("v_357.mdl", "models/v_357.mdl", None, GRIP_ZERO),
    ("v_9mmar.mdl", "models/v_9mmar.mdl", None, GRIP_ZERO),
    ("v_9mmhandgun.mdl", "models/v_9mmhandgun.mdl", None, GRIP_ZERO),
    ("v_bgrap.mdl", "gearbox/models/v_bgrap.mdl", None, GRIP_ZERO),
    ("v_bgrap_tonguetip.mdl", "gearbox/models/v_bgrap_tonguetip.mdl", None, GRIP_ZERO),
    ("v_crossbow.mdl", "models/v_crossbow.mdl", None, GRIP_ZERO),
    ("v_crowbar.mdl", "models/v_crowbar.mdl", None, GRIP_ZERO),
    ("v_desert_eagle.mdl", "gearbox/models/v_desert_eagle.mdl", None, GRIP_ZERO),
    ("v_displacer.mdl", "gearbox/models/v_displacer.mdl", None, GRIP_ZERO),
    ("v_egon.mdl", "models/v_egon.mdl", None, GRIP_ZERO),
    ("v_gauss.mdl", "models/v_gauss.mdl", None, GRIP_ZERO),
    ("v_grenade.mdl", "models/v_grenade.mdl", None, GRIP_ZERO),
    ("v_hgun.mdl", "models/v_hgun.mdl", None, GRIP_ZERO),
    ("v_m16a2.mdl", "models/v_9mmar.mdl", REMAP_M16A2_9, GRIP_ZERO),
    ("v_m40a1.mdl", "gearbox/models/v_m40a1.mdl", None, GRIP_ZERO),
    ("v_medkit.mdl", "Hunger/models/v_tfc_medkit.mdl", None, GRIP_ZERO),
    ("v_pipe_wrench.mdl", "gearbox/models/v_pipe_wrench.mdl", None, GRIP_ZERO),
    ("v_rpg.mdl", "models/v_rpg.mdl", None, GRIP_ZERO),
    ("v_satchel.mdl", "models/v_satchel.mdl", None, GRIP_ZERO),
    ("v_satchel_radio.mdl", "models/v_satchel_radio.mdl", None, GRIP_ZERO),
    ("v_saw.mdl", "gearbox/models/v_saw.mdl", REMAP_SAW_17, GRIP_ZERO),
    ("v_shock.mdl", "gearbox/models/v_shock.mdl", None, GRIP_ZERO),
    ("v_shotgun.mdl", "models/v_shotgun.mdl", REMAP_SHOTGUN_11, GRIP_ZERO),
    ("v_spore_launcher.mdl", "gearbox/models/v_spore_launcher.mdl", REMAP_SPORE_10, GRIP_ZERO),
    ("v_squeak.mdl", "models/v_squeak.mdl", None, GRIP_ZERO),
    ("v_tripmine.mdl", "models/v_tripmine.mdl", None, GRIP_TRIPMINE),
    ("v_uzi.mdl", "AoMDC/models/v_uzi.mdl", REMAP_UZI_17, GRIP_ZERO),
]

LAMBDA1VR_CAMPAIGN_MODELS = [
    # hlclassic (note mixed case on Linux!)
    ("hlclassic/v_357.mdl", "models/v_357.mdl", None, GRIP_ZERO),
    ("hlclassic/v_9mmAR.mdl", "models/v_9mmar.mdl", None, GRIP_ZERO),
    ("hlclassic/v_9mmhandgun.mdl", "models/v_9mmhandgun.mdl", REMAP_PISTOL_10, GRIP_ZERO),
    ("hlclassic/v_HGun.mdl", "models/v_hgun.mdl", None, GRIP_ZERO),
    ("hlclassic/v_crossbow.mdl", "models/v_crossbow.mdl", None, GRIP_ZERO),
    ("hlclassic/v_crowbar.mdl", "models/v_crowbar.mdl", None, GRIP_ZERO),
    ("hlclassic/v_egon.mdl", "models/v_egon.mdl", None, GRIP_ZERO),
    ("hlclassic/v_gauss.mdl", "models/v_gauss.mdl", None, GRIP_ZERO),
    ("hlclassic/v_grenade.mdl", "models/v_grenade.mdl", None, GRIP_ZERO),
    ("hlclassic/v_medkit.mdl", "Hunger/models/v_tfc_medkit.mdl", None, GRIP_ZERO),
    ("hlclassic/v_rpg.mdl", "models/v_rpg.mdl", REMAP_RPG_10, GRIP_ZERO),
    ("hlclassic/v_satchel.mdl", "models/v_satchel.mdl", None, GRIP_ZERO),
    ("hlclassic/v_satchel_radio.mdl", "models/v_satchel_radio.mdl", None, GRIP_ZERO),
    ("hlclassic/v_shotgun.mdl", "models/v_shotgun.mdl", None, GRIP_ZERO),
    ("hlclassic/v_squeak.mdl", "models/v_squeak.mdl", None, GRIP_ZERO),
    ("hlclassic/v_tripmine.mdl", "models/v_tripmine.mdl", None, GRIP_TRIPMINE),
    # hl
    ("hl/v_9mmar.mdl", "models/v_9mmar.mdl", None, GRIP_ZERO),
    ("hl/v_shotgun.mdl", "models/v_shotgun.mdl", None, GRIP_ZERO),
    # bshift (note bshift/v_m16a2 has 8 seqs matching v_9mmar!)
    ("bshift/v_357.mdl", "models/v_357.mdl", None, GRIP_ZERO),
    ("bshift/v_9mmar.mdl", "models/v_9mmar.mdl", REMAP_BSHIFT_9MMAR_9, GRIP_ZERO),
    ("bshift/v_9mmhandgun.mdl", "models/v_9mmhandgun.mdl", None, GRIP_ZERO),
    ("bshift/v_crossbow.mdl", "models/v_crossbow.mdl", None, GRIP_ZERO),
    ("bshift/v_crowbar.mdl", "models/v_crowbar.mdl", None, GRIP_ZERO),
    ("bshift/v_egon.mdl", "models/v_egon.mdl", None, GRIP_ZERO),
    ("bshift/v_gauss.mdl", "models/v_gauss.mdl", None, GRIP_ZERO),
    ("bshift/v_grenade.mdl", "models/v_grenade.mdl", None, GRIP_ZERO),
    ("bshift/v_hgun.mdl", "models/v_hgun.mdl", None, GRIP_ZERO),
    ("bshift/v_m16a2.mdl", "models/v_9mmar.mdl", None, GRIP_ZERO),
    ("bshift/v_rpg.mdl", "models/v_rpg.mdl", None, GRIP_ZERO),
    ("bshift/v_satchel.mdl", "models/v_satchel.mdl", None, GRIP_ZERO),
    ("bshift/v_satchel_radio.mdl", "models/v_satchel_radio.mdl", None, GRIP_ZERO),
    ("bshift/v_shotgun.mdl", "models/v_shotgun.mdl", None, GRIP_ZERO),
    ("bshift/v_squeak.mdl", "models/v_squeak.mdl", None, GRIP_ZERO),
    ("bshift/v_tripmine.mdl", "models/v_tripmine.mdl", None, GRIP_TRIPMINE),
    # opfor
    ("opfor/v_357.mdl", "models/v_357.mdl", None, GRIP_ZERO),
    ("opfor/v_9mmar.mdl", "models/v_9mmar.mdl", None, GRIP_ZERO),
    ("opfor/v_9mmhandgun.mdl", "models/v_9mmhandgun.mdl", None, GRIP_ZERO),
    ("opfor/v_crossbow.mdl", "models/v_crossbow.mdl", None, GRIP_ZERO),
    ("opfor/v_crowbar.mdl", "models/v_crowbar.mdl", None, GRIP_ZERO),
    ("opfor/v_desert_eagle.mdl", "gearbox/models/v_desert_eagle.mdl", None, GRIP_ZERO),
    ("opfor/v_displacer.mdl", "gearbox/models/v_displacer.mdl", None, GRIP_ZERO),
    ("opfor/v_egon.mdl", "models/v_egon.mdl", None, GRIP_ZERO),
    ("opfor/v_gauss.mdl", "models/v_gauss.mdl", None, GRIP_ZERO),
    ("opfor/v_grenade.mdl", "models/v_grenade.mdl", None, GRIP_ZERO),
    ("opfor/v_knife.mdl", "gearbox/models/v_knife.mdl", None, GRIP_ZERO),
    ("opfor/v_m16a2.mdl", "models/v_9mmar.mdl", REMAP_M16A2_9, GRIP_ZERO),
    ("opfor/v_m40a1.mdl", "gearbox/models/v_m40a1.mdl", None, GRIP_ZERO),
    ("opfor/v_medkit.mdl", "Hunger/models/v_tfc_medkit.mdl", None, GRIP_ZERO),
    ("opfor/v_penguin.mdl", "gearbox/models/v_penguin.mdl", None, GRIP_ZERO),
    ("opfor/v_pipe_wrench.mdl", "gearbox/models/v_pipe_wrench.mdl", None, GRIP_ZERO),
    ("opfor/v_rpg.mdl", "models/v_rpg.mdl", None, GRIP_ZERO),
    ("opfor/v_satchel.mdl", "models/v_satchel.mdl", None, GRIP_ZERO),
    ("opfor/v_satchel_radio.mdl", "models/v_satchel_radio.mdl", None, GRIP_ZERO),
    ("opfor/v_saw.mdl", "gearbox/models/v_saw.mdl", REMAP_SAW_17, GRIP_ZERO),
    ("opfor/v_shotgun.mdl", "models/v_shotgun.mdl", None, GRIP_ZERO),
    ("opfor/v_spore_launcher.mdl", "gearbox/models/v_spore_launcher.mdl", REMAP_SPORE_10, GRIP_ZERO),
    ("opfor/v_squeak.mdl", "models/v_squeak.mdl", None, GRIP_ZERO),
    ("opfor/v_tripmine.mdl", "models/v_tripmine.mdl", None, GRIP_TRIPMINE),
    ("opfor/v_uzi.mdl", "AoMDC/models/v_uzi.mdl", REMAP_UZI_17, GRIP_ZERO),
    # hunger (They Hunger campaign in Sven Co-op)
    ("hunger/v_ap9.mdl", "Hunger/models/v_ap9.mdl", None, GRIP_ZERO),
    ("hunger/v_hkg36.mdl", "Hunger/models/v_hkg36.mdl", None, GRIP_ZERO),
    ("hunger/v_hunger357.mdl", "models/v_357.mdl", None, GRIP_ZERO),
    ("hunger/v_hunger9mmar.mdl", "Hunger/models/v_9mmar.mdl", None, GRIP_ZERO),
    ("hunger/v_hunger9mmhandgun.mdl", "Hunger/models/v_9mmhandgun.mdl", REMAP_HUNGER_PISTOL_11, GRIP_ZERO),
    ("hunger/v_hungercrossbow.mdl", "models/v_crossbow.mdl", None, GRIP_ZERO),
    ("hunger/v_hungercrowbar.mdl", "Hunger/models/v_crowbar.mdl", None, GRIP_ZERO),
    ("hunger/v_hungergrenade.mdl", "models/v_grenade.mdl", None, GRIP_ZERO),
    ("hunger/v_hungersatchel.mdl", "models/v_satchel.mdl", None, GRIP_ZERO),
    ("hunger/v_hungersatchel_radio.mdl", "models/v_satchel_radio.mdl", None, GRIP_ZERO),
    ("hunger/v_hungershotgun.mdl", "Hunger/models/v_shotgun.mdl", None, GRIP_ZERO),
    ("hunger/v_shovel.mdl", "Hunger/models/v_shovel.mdl", REMAP_SHOVEL_15, GRIP_ZERO),
    ("hunger/v_spanner.mdl", "Hunger/models/v_tfc_spanner.mdl", None, GRIP_ZERO),
    ("hunger/v_taurus.mdl", "Hunger/models/v_taurus.mdl", None, GRIP_ZERO),
    ("hunger/v_tnt.mdl", "Hunger/models/v_tnt.mdl", None, GRIP_ZERO),
    ("hunger/weapons/colt/v_1911.mdl", "models/v_9mmhandgun.mdl", REMAP_COLT_1911_10, GRIP_ZERO),
    ("hunger/weapons/m16a1/v_m16.mdl", "models/v_9mmar.mdl", REMAP_HUNGER_M16_6, GRIP_ZERO),
    ("hunger/weapons/spanner/v_spanner.mdl", "Hunger/models/v_tfc_spanner.mdl", REMAP_HUNGER_SPANNER_8, GRIP_ZERO),
    # Additional bundled Sven Co-op map/campaign variants
    ("adamr/weapons/gold357/v_gold357.mdl", "models/v_357.mdl", None, GRIP_ZERO),
    ("adamr/weapons/gold357/v_gold357_op4.mdl", "models/v_357.mdl", None, GRIP_ZERO),
    ("bmt/crowbar/v_crowbar.mdl", "models/v_crowbar.mdl", None, GRIP_ZERO),
    ("mommamesa/v_megagauss.mdl", "models/v_gauss.mdl", None, GRIP_ZERO),
    ("mommamesa/v_shotgun.mdl", "models/v_shotgun.mdl", None, GRIP_ZERO),
    ("mustardf/v_blacksnark.mdl", "models/v_squeak.mdl", None, GRIP_ZERO),
    ("svencooprpg2/v_xbow.mdl", "models/v_crossbow.mdl", None, GRIP_ZERO),
]

# Server-downloaded HL/OpFor weapon override packs (e.g. svencoop_downloads/models/mrc/)
LAMBDA1VR_DOWNLOAD_MODELS = [
    ("mrc/v_357.mdl", "models/v_357.mdl", None, GRIP_ZERO),
    ("mrc/v_9mmar.mdl", "models/v_9mmar.mdl", None, GRIP_ZERO),
    ("mrc/v_9mmhandgun.mdl", "models/v_9mmhandgun.mdl", None, GRIP_ZERO),
    ("mrc/v_bgrap.mdl", "gearbox/models/v_bgrap.mdl", None, GRIP_ZERO),
    ("mrc/v_desert_eagle.mdl", "gearbox/models/v_desert_eagle.mdl", None, GRIP_ZERO),
    ("mrc/v_displacer.mdl", "gearbox/models/v_displacer.mdl", None, GRIP_ZERO),
    ("mrc/v_m40a1.mdl", "gearbox/models/v_m40a1.mdl", None, GRIP_ZERO),
    ("mrc/v_pipe_wrench.mdl", "gearbox/models/v_pipe_wrench.mdl", None, GRIP_ZERO),
    ("mrc/v_rpg.mdl", "models/v_rpg.mdl", None, GRIP_ZERO),
    ("mrc/v_saw.mdl", "gearbox/models/v_saw.mdl", REMAP_SAW_17, GRIP_ZERO),
    ("mrc/v_shock.mdl", "gearbox/models/v_shock.mdl", None, GRIP_ZERO),
    ("mrc/v_shotgun.mdl", "models/v_shotgun.mdl", REMAP_SHOTGUN_11, GRIP_ZERO),
    ("mrc/v_spore_launcher.mdl", "gearbox/models/v_spore_launcher.mdl", REMAP_SPORE_10, GRIP_ZERO),
    ("mrc/v_uzi.mdl", "AoMDC/models/v_uzi.mdl", REMAP_UZI_17, GRIP_ZERO),
]

# Server-downloaded CS 1.6 AngelScript weapon packs -> CSVR VR models
# (installed into svencoop_addon/models/ whenever present in svencoop_downloads/models/)
CSVR_DOWNLOAD_MODELS = [
    # Standard Sven Co-op CS 1.6 pack (cs16/<weapon>/v_<weapon>.mdl)
    ("cs16/ak47/v_ak47.mdl", "v_ak47.mdl"),
    ("cs16/aug/v_aug.mdl", "v_aug.mdl"),
    ("cs16/awp/v_awp.mdl", "v_awp.mdl"),
    ("cs16/csdeagle/v_deagle.mdl", "v_deagle.mdl"),
    ("cs16/csknife/v_knife.mdl", "v_knife.mdl"),
    ("cs16/dualelites/v_elite.mdl", "v_elite.mdl"),
    ("cs16/famas/v_famas.mdl", "v_famas.mdl"),
    ("cs16/five7/v_fiveseven.mdl", "v_fiveseven.mdl"),
    ("cs16/g3sg1/v_g3sg1.mdl", "v_g3sg1.mdl"),
    ("cs16/galil/v_galil.mdl", "v_galil.mdl"),
    ("cs16/glock18/v_glock18.mdl", "v_glock18.mdl"),
    ("cs16/hegrenade/v_hegrenade.mdl", "v_hegrenade.mdl"),
    ("cs16/m249/v_m249.mdl", "v_m249.mdl"),
    ("cs16/m3/v_m3.mdl", "v_m3.mdl"),
    ("cs16/m4a1/v_m4a1.mdl", "v_m4a1.mdl"),
    ("cs16/mac10/v_mac10.mdl", "v_mac10.mdl"),
    ("cs16/mp5navy/v_mp5.mdl", "v_mp5.mdl"),
    ("cs16/p228/v_p228.mdl", "v_p228.mdl"),
    ("cs16/p90/v_p90.mdl", "v_p90.mdl"),
    ("cs16/scout/v_scout.mdl", "v_scout.mdl"),
    ("cs16/sg550/v_sg550.mdl", "v_sg550.mdl"),
    ("cs16/sg552/v_sg552.mdl", "v_sg552.mdl"),
    ("cs16/tmp/v_tmp.mdl", "v_tmp.mdl"),
    ("cs16/ump45/v_ump45.mdl", "v_ump45.mdl"),
    ("cs16/usp/v_usp.mdl", "v_usp.mdl"),
    ("cs16/xm1014/v_xm1014.mdl", "v_xm1014.mdl"),
    # Alternate CS 1.6 wpn pack (cs16/wpn/<short>/v_<name>.mdl)
    ("cs16/wpn/57/v_57.mdl", "v_fiveseven.mdl"),
    ("cs16/wpn/ak47/v_ak47.mdl", "v_ak47.mdl"),
    ("cs16/wpn/aug/v_aug.mdl", "v_aug.mdl"),
    ("cs16/wpn/awp/v_awp.mdl", "v_awp.mdl"),
    ("cs16/wpn/c4/v_c4.mdl", "v_c4.mdl"),
    ("cs16/wpn/eagle/v_eagle.mdl", "v_deagle.mdl"),
    ("cs16/wpn/elite/v_elite.mdl", "v_elite.mdl"),
    ("cs16/wpn/famas/v_famas.mdl", "v_famas.mdl"),
    ("cs16/wpn/g18/v_glock18.mdl", "v_glock18.mdl"),
    ("cs16/wpn/g3sg1/v_g3sg1.mdl", "v_g3sg1.mdl"),
    ("cs16/wpn/galil/v_galil.mdl", "v_galil.mdl"),
    ("cs16/wpn/he/v_he.mdl", "v_hegrenade.mdl"),
    ("cs16/wpn/knf/v_knife.mdl", "v_knife.mdl"),
    ("cs16/wpn/m249/v_m249.mdl", "v_m249.mdl"),
    ("cs16/wpn/m3/v_m3.mdl", "v_m3.mdl"),
    ("cs16/wpn/m4a1/v_m4a1.mdl", "v_m4a1.mdl"),
    ("cs16/wpn/mac10/v_mac10.mdl", "v_mac10.mdl"),
    ("cs16/wpn/mp5/v_mp5.mdl", "v_mp5.mdl"),
    ("cs16/wpn/p228/v_p228.mdl", "v_p228.mdl"),
    ("cs16/wpn/p90/v_p90.mdl", "v_p90.mdl"),
    ("cs16/wpn/scout/v_scout.mdl", "v_scout.mdl"),
    ("cs16/wpn/sg550/v_sg550.mdl", "v_sg550.mdl"),
    ("cs16/wpn/sg552/v_sg552.mdl", "v_sg552.mdl"),
    ("cs16/wpn/tmp/v_tmp.mdl", "v_tmp.mdl"),
    ("cs16/wpn/ump45/v_ump45.mdl", "v_ump45.mdl"),
    ("cs16/wpn/usp/v_usp.mdl", "v_usp.mdl"),
    ("cs16/wpn/xm1014/v_xm1014.mdl", "v_xm1014.mdl"),
    # CS 1.6 PvP pack
    ("cs16pvp/v_flashbang.mdl", "v_flashbang.mdl"),
    ("cs16pvp/v_smokegrenade.mdl", "v_smokegrenade.mdl"),
]

# Extra CSVR grip defaults for CSVR models omitted from vr_weapons.cfg
CSVR_EXTRA_GRIPS = {
    "v_c4.mdl": (-3.5, -3.6, -10.2, 0.0, 0.0),
    "v_famas.mdl": (-5.0, -7.0, -9.0, -1.0, 2.0),
    "v_galil.mdl": (-4.5, -7.0, -9.5, -1.0, 2.0),
    "v_glock18.mdl": (-4.8, -5.5, -10.5, -1.0, 2.0),
    "v_ump45.mdl": (-6.0, -7.5, -9.5, -1.0, 2.0),
    "v_knife_r.mdl": (5.0, -7.0, -13.5, -1.0, 2.0),
    "v_elite_l.mdl": (-4.5, -7.0, -12.0, -2.0, -4.0),
    "v_shield_r.mdl": (-5.0, -8.0, -10.0, 0.0, 0.0),
}

# Stock Sven Co-op weapons with no Lambda1VR/CSVR counterpart, modded directly
# into 6DoF VR viewmodels (hand/arm/gauntlet meshes stripped, scaled to 1:1 VR
# proportions, root bones recentered so the grip sits at (0,0,0) with barrel
# aligned along +X, all animations/sounds/attachments preserved):
#   (rel_path_under_models, source_root, scale, grip_in_unscaled_model_space, strip_hands)
STOCK_VR_MOD_MODELS = [
    # Core Sven Co-op exclusive weapons (no Lambda1VR/Half-Life-VR counterpart)
    ("v_chub.mdl", "svencoop", 1.0, (11.8, -3.6, 56.5), True),
    ("v_flamethrower.mdl", "svencoop", 1.0, (5.0, -2.4, -6.2), True),
    ("v_minigun.mdl", "svencoop", 1.0, (6.0, -4.7, -5.5), True),
    ("opfor/v_minigun.mdl", "svencoop", 1.0, (6.0, -4.7, -5.5), True),
    ("mrc/v_minigun.mdl", "svencoop_downloads", 1.0, (6.0, -4.7, -5.5), True),
    # They Hunger unique weapons (scaled from oversized 2D FOV viewmodels to 1:1 VR)
    ("hunger/v_syringe.mdl", "svencoop", 1.0, (13.1, -5.5, -4.5), True),
    ("hunger/weapons/dbarrel/v_dbarrel.mdl", "svencoop", 0.62, (10.5, -6.0, -9.5), True),
    ("hunger/weapons/greasegun/v_greasegun.mdl", "svencoop", 0.50, (12.0, -8.5, -12.0), True),
    ("hunger/weapons/m14/v_m14.mdl", "svencoop", 0.65, (11.5, -7.1, -10.0), True),
    ("hunger/weapons/tesla/v_tesla.mdl", "svencoop", 1.0, (10.0, -6.0, -8.0), True),
    ("hunger/weapons/tommygun/v_tommygun.mdl", "svencoop", 0.55, (12.0, -8.7, -12.5), True),
    # Sven Co-op RPG 2 fantasy/medieval weapons
    ("svencooprpg2/v_2hb2.mdl", "svencoop", 0.85, (10.0, -10.6, -6.5), True),
    ("svencooprpg2/v_flintlock.mdl", "svencoop", 0.60, (15.5, -11.1, -6.5), True),
    ("svencooprpg2/v_hb1.mdl", "svencoop", 0.70, (6.5, -3.5, -9.0), True),
    ("svencooprpg2/v_hb2.mdl", "svencoop", 0.75, (4.0, -6.7, -7.0), True),
    ("svencooprpg2/v_hb3.mdl", "svencoop", 0.85, (10.0, -2.5, -6.5), True),
    ("svencooprpg2/v_heal.mdl", "svencoop", 0.90, (6.0, 0.0, -11.0), True),
    ("svencooprpg2/v_longbow.mdl", "svencoop", 0.85, (14.0, -5.3, -10.0), True),
    ("svencooprpg2/v_sarticulus.mdl", "svencoop", 0.90, (12.0, -8.0, -8.5), True),
    ("svencooprpg2/v_spell1.mdl", "svencoop", 1.0, (15.0, -4.0, -8.0), False),
    ("svencooprpg2/v_spell2.mdl", "svencoop", 0.90, (6.5, 0.0, -10.5), True),
    ("svencooprpg2/v_spell3.mdl", "svencoop", 1.0, (13.0, -1.0, -11.5), False),
    ("svencooprpg2/v_sword.mdl", "svencoop", 0.90, (12.0, -8.4, -8.5), True),
    ("svencooprpg2/v_warhammer.mdl", "svencoop", 0.90, (12.0, -7.6, -2.0), True),
]

LAMBDA1VR_OFFHAND_MODELS = [
    ("vkvr/v_hand_hev.mdl", "models/v_hand.mdl"),
    ("vkvr/v_hand_opfor.mdl", "gearbox/models/v_hand.mdl"),
    ("vkvr/v_hand_bshift.mdl", "bshift/models/v_hand.mdl"),
    ("vkvr/v_hand_hunger.mdl", "Hunger/models/v_hand.mdl"),
    ("vkvr/v_torch.mdl", "models/v_torch.mdl"),
]

# Event sound path fixes for Linux case-sensitive filesystems & backslashes.
EVENT_SOUND_FIXES = {
    "weapons\\m3_pump.wav": "weapons/m3_pump.wav",
    "weapons/SAW_reload_new.wav": "weapons/saw_reload_new.wav",
    "weapons/SAW_reload2_new.wav": "weapons/saw_reload2_new.wav",
}


def find_sven_dir(explicit: str | None) -> Path:
    if explicit:
        p = Path(explicit).expanduser().resolve()
        if (p / "svencoop").is_dir():
            return p
        sys.exit(f"error: no svencoop/ folder at {p}")
    steam_root = os.environ.get("STEAM_ROOT", os.path.expanduser("~/.local/share/Steam"))
    candidates = [
        Path(steam_root) / "steamapps/common/Sven Co-op",
        Path.home() / ".steam/steam/steamapps/common/Sven Co-op",
        Path.home() / ".steam/debian-installation/steamapps/common/Sven Co-op",
    ]
    for c in candidates:
        if (c / "svencoop").is_dir():
            return c.resolve()
    sys.exit("error: Sven Co-op not found; pass --sven-dir /path/to/Sven Co-op")


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def ensure_lambda1vr_apk(apk_path: Path | None, cache_dir: Path) -> Path:
    if apk_path:
        if not apk_path.is_file():
            sys.exit(f"error: Lambda1VR APK not found at {apk_path}")
        return apk_path
    dest = cache_dir / f"lambda1vr-{LAMBDA1VR_TAG}.apk"
    if dest.is_file() and sha256_file(dest) == LAMBDA1VR_APK_SHA256:
        return dest
    dest.parent.mkdir(parents=True, exist_ok=True)
    print(f"Downloading Lambda1VR {LAMBDA1VR_TAG} APK...")
    tmp = dest.with_suffix(".apk.tmp")
    urllib.request.urlretrieve(LAMBDA1VR_APK_URL, tmp)
    got = sha256_file(tmp)
    if got != LAMBDA1VR_APK_SHA256:
        tmp.unlink(missing_ok=True)
        sys.exit(f"error: Lambda1VR APK SHA-256 mismatch: {got} != {LAMBDA1VR_APK_SHA256}")
    tmp.replace(dest)
    return dest


def port_mdl_bytes(
    raw: bytes,
    seq_remap: list[int] | None = None,
) -> tuple[bytes, set[str]]:
    """
    Validate and port a GoldSrc v10 studio MDL in memory.
    Returns (ported_bytes, referenced_event_5004_sounds).
    """
    if len(raw) < 244 or raw[:4] != b"IDST":
        raise ValueError("not a GoldSrc IDST studio model")
    version = struct.unpack_from("<i", raw, 4)[0]
    if version != 10:
        raise ValueError(f"unsupported studio version {version} (expected 10)")

    buf = bytearray(raw)
    numseq, seqidx = struct.unpack_from("<2i", buf, 164)
    numsg = struct.unpack_from("<i", buf, 172)[0]
    if numsg != 1:
        raise ValueError(f"multi-seqgroup model ({numsg}) not supported for remapping")

    # Normalize event 5004 sound paths in-place and collect referenced sounds.
    sounds: set[str] = set()
    visited_events: set[int] = set()
    for i in range(numseq):
        so = seqidx + i * 176
        numev, evidx = struct.unpack_from("<2i", buf, so + 48)
        for e in range(numev):
            eo = evidx + e * 76
            if eo + 76 > len(buf):
                continue
            ecode = struct.unpack_from("<i", buf, eo + 4)[0]
            if ecode != 5004:
                continue
            opt = bytes(buf[eo + 12 : eo + 76]).split(b"\x00", 1)[0].decode("latin1")
            if not opt:
                continue
            fixed = EVENT_SOUND_FIXES.get(opt, opt.replace("\\", "/"))
            if fixed != opt and eo not in visited_events:
                enc = fixed.encode("latin1")[:63]
                buf[eo + 12 : eo + 76] = enc + b"\x00" * (64 - len(enc))
            visited_events.add(eo)
            sounds.add(fixed)

    # Remap / extend mstudioseqdesc_t table if requested.
    # CRITICAL: GoldSrc's Mod_LoadStudioModel copies only [0 .. texturedataindex)
    # into the in-memory model cache and discards [texturedataindex .. length)
    # after uploading textures to GL.  Therefore the new sequence table MUST be
    # inserted BEFORE texturedataindex, shifting texturedataindex and each
    # mstudiotexture_t.index by the inserted byte count.
    if seq_remap is not None:
        old_seqs = [bytes(buf[seqidx + i * 176 : seqidx + (i + 1) * 176]) for i in range(numseq)]
        numtex, texidx, texdataidx = struct.unpack_from("<3i", buf, 180)
        insert_pos = texdataidx if (numtex > 0 and 0 < texdataidx <= len(buf)) else len(buf)
        pad_len = (4 - (insert_pos % 4)) % 4
        new_seq_bytes = bytearray(b"\x00" * pad_len)
        new_seqidx = insert_pos + pad_len
        for src_i in seq_remap:
            if not (0 <= src_i < numseq):
                raise ValueError(f"remap index {src_i} out of range (numseq={numseq})")
            new_seq_bytes.extend(old_seqs[src_i])
        delta = len(new_seq_bytes)
        buf = bytearray(buf[:insert_pos]) + new_seq_bytes + bytearray(buf[insert_pos:])
        if numtex > 0 and texdataidx > 0:
            struct.pack_into("<i", buf, 188, texdataidx + delta)
            for t in range(numtex):
                to = texidx + t * 80 + 76
                t_off = struct.unpack_from("<i", buf, to)[0]
                if t_off >= insert_pos:
                    struct.pack_into("<i", buf, to, t_off + delta)
        struct.pack_into("<i", buf, 72, len(buf))         # studiohdr_t.length
        struct.pack_into("<2i", buf, 164, len(seq_remap), new_seqidx)

    # Final structural validation
    validate_mdl(buf)
    return bytes(buf), sounds


def _is_vr_strip_texture(name: str) -> bool:
    l = name.lower()
    for w in ("glove", "finger", "knuckle", "sleeve", "forearm", "view_skin",
              "remap", "gauntlet", "redshirt", "newarm", "fatigues"):
        if w in l:
            return True
    if l == "skin.bmp":
        return True
    idx = 0
    while True:
        p = l.find("hand", idx)
        if p < 0:
            break
        if not l[p:].startswith("handle"):
            return True
        idx = p + 4
    idx = 0
    while True:
        p = l.find("arm", idx)
        if p < 0:
            break
        if not l[p:].startswith(("armor", "armour")):
            if not (p > 0 and l[p - 1] in "flwh"):
                return True
        idx = p + 3
    return False


def seal_open_holes_mdl(buf: bytearray) -> tuple[bytearray, int]:
    """
    Detect open boundary loops (missing back-faces, open grip bottoms, hollow
    receivers/stocks/scopes on 1999 flat-screen viewmodels) per bone in each
    submodel and seal them with textured centroid triangle fans.

    All new vertex/normal/tricmd arrays are inserted BEFORE texturedataindex
    (shifting texturedataindex and every texture pixel offset) so GoldSrc's
    Mod_LoadStudioModel keeps them inside mod->cache.
    """
    from collections import Counter, defaultdict

    ntex, texidx, texdataidx = struct.unpack_from("<3i", buf, 180)
    nbones, boneidx = struct.unpack_from("<2i", buf, 140)
    bone_names = [
        bytes(buf[boneidx + i * 112 : boneidx + i * 112 + 32]).split(b"\x00", 1)[0].decode("latin1").lower()
        for i in range(max(0, nbones))
    ]
    nbp, bpidx = struct.unpack_from("<2i", buf, 204)
    insert_pos = texdataidx if (ntex > 0 and 0 < texdataidx <= len(buf)) else len(buf)
    pad0 = (4 - (insert_pos % 4)) % 4
    extra = bytearray(b"\x00" * pad0)
    base_off = insert_pos

    def alloc_extra(data: bytes) -> int:
        while len(extra) % 4:
            extra.append(0)
        pos = base_off + len(extra)
        extra.extend(data)
        return pos

    raw_orig = bytes(buf)
    total_sealed = 0
    # Cache for submodels that share the exact same mesh/vertex/normal offsets
    # (e.g. M249 SAW ammo belt bodygroups m=0..7).
    submodel_cache: dict[tuple[int, int, int], tuple[int, int, int, int, int, int] | None] = {}
    patched_meshes: set[int] = set()

    for b in range(nbp):
        nmod, _, modidx = struct.unpack_from("<3i", raw_orig, bpidx + b * 76 + 64)
        for m in range(nmod):
            mo = modidx + m * 112
            nmesh, meshidx, nverts, vinfo_i, vert_i, nnorms, ninfo_i, norm_i = (
                struct.unpack_from("<8i", raw_orig, mo + 72)
            )
            if nmesh <= 0 or nverts <= 0 or nnorms <= 0:
                continue

            sub_key = (meshidx, vert_i, norm_i)
            if sub_key in submodel_cache:
                cached = submodel_cache[sub_key]
                if cached is not None:
                    struct.pack_into("<6i", buf, mo + 80, *cached)
                continue

            verts = [struct.unpack_from("<3f", raw_orig, vert_i + i * 12) for i in range(nverts)]
            vbones = list(raw_orig[vinfo_i : vinfo_i + nverts])
            norms = [struct.unpack_from("<3f", raw_orig, norm_i + i * 12) for i in range(nnorms)]
            nbones = list(raw_orig[ninfo_i : ninfo_i + nnorms])

            def qkey(vi: int) -> tuple[int, int, int, int]:
                vx, vy, vz = verts[vi]
                return (vbones[vi], round(vx * 100.0), round(vy * 100.0), round(vz * 100.0))

            # Walk all non-stripped meshes and collect triangles + boundary edge metadata
            mesh_raw_cmds: list[bytes] = []
            mesh_ntris: list[int] = []
            edge_cnt: dict[tuple, int] = defaultdict(int)
            edge_info: dict[tuple, list[tuple[int, int, int, int, int, int, int]]] = defaultdict(list)

            for k in range(nmesh):
                me = meshidx + k * 20
                ntri, trii, _sref = struct.unpack_from("<3i", raw_orig, me)
                mesh_ntris.append(ntri)
                p = trii
                while True:
                    cnt = struct.unpack_from("<h", raw_orig, p)[0]
                    if cnt == 0:
                        mesh_raw_cmds.append(raw_orig[trii:p])  # excludes trailing 0
                        break
                    p += 2
                    n = abs(cnt)
                    vlist = []
                    for _ in range(n):
                        vidx, nidx, sv, tv = struct.unpack_from("<HHhh", raw_orig, p)
                        p += 8
                        vlist.append((vidx, nidx, sv, tv))
                    tris = []
                    if cnt > 0:
                        for i in range(n - 2):
                            if i % 2 == 0:
                                tris.append((vlist[i], vlist[i + 1], vlist[i + 2]))
                            else:
                                tris.append((vlist[i + 1], vlist[i], vlist[i + 2]))
                    else:
                        for i in range(1, n - 1):
                            tris.append((vlist[0], vlist[i], vlist[i + 1]))
                    for a, c_, d in tris:
                        qa, qc, qd = qkey(a[0]), qkey(c_[0]), qkey(d[0])
                        if qa == qc or qc == qd or qd == qa:
                            continue
                        for (u, w), (qu, qw) in (
                            ((a, c_), (qa, qc)),
                            ((c_, d), (qc, qd)),
                            ((d, a), (qd, qa)),
                        ):
                            edge_cnt[(qu, qw)] += 1
                            edge_info[(qu, qw)].append(
                                (u[0], w[0], u[2], u[3], w[2], w[3], k)
                            )

            # Collect unmatched directed boundary edges (single-bone edges only)
            adj: dict[tuple, list[tuple[tuple, tuple[int, int, int, int, int, int, int]]]] = defaultdict(list)
            for (qu, qw), cnt_e in edge_cnt.items():
                if qu[0] != qw[0]:
                    continue  # don't bridge across separate animated bones
                missing = cnt_e - edge_cnt.get((qw, qu), 0)
                if missing > 0:
                    infos = edge_info[(qu, qw)]
                    for idx_m in range(min(missing, len(infos))):
                        adj[qu].append((qw, infos[idx_m]))

            # Extract closed boundary loops
            loops = []
            used_edges: set[tuple[tuple, int]] = set()
            for start in list(adj.keys()):
                for ei_start, (nxt, info0) in enumerate(adj[start]):
                    if (start, ei_start) in used_edges:
                        continue
                    chain = [(start, info0)]
                    used_local = {(start, ei_start)}
                    cur = nxt
                    closed = False
                    for _step in range(48):
                        if cur == start:
                            closed = True
                            break
                        found_next = None
                        for ei, (nn, ninfo) in enumerate(adj.get(cur, ())):
                            if (cur, ei) not in used_edges and (cur, ei) not in used_local:
                                found_next = (ei, nn, ninfo)
                                break
                        if found_next is None:
                            break
                        ei, nn, ninfo = found_next
                        used_local.add((cur, ei))
                        chain.append((cur, ninfo))
                        cur = nn
                    if closed and len(chain) >= 3:
                        used_edges |= used_local
                        # Compute loop area (for prioritizing big holes & filtering slivers)
                        pts = [verts[it[1][0]] for it in chain]
                        cx = sum(p[0] for p in pts) / len(pts)
                        cy = sum(p[1] for p in pts) / len(pts)
                        cz = sum(p[2] for p in pts) / len(pts)
                        # Newell normal on reversed loop (outward sealing cap)
                        nx = ny = nz = 0.0
                        rpts = list(reversed(pts))
                        for i in range(len(rpts)):
                            p0 = rpts[i]
                            p1 = rpts[(i + 1) % len(rpts)]
                            nx += (p0[1] - p1[1]) * (p0[2] + p1[2])
                            ny += (p0[2] - p1[2]) * (p0[0] + p1[0])
                            nz += (p0[0] - p1[0]) * (p0[1] + p1[1])
                        area2 = (nx * nx + ny * ny + nz * nz) ** 0.5
                        if area2 >= 0.02:
                            nnx, nny, nnz = nx / area2, ny / area2, nz / area2
                            bone_id = chain[0][0][0]
                            bname = bone_names[bone_id] if 0 <= bone_id < len(bone_names) else ""
                            max_r = max(
                                ((p[0] - cx) ** 2 + (p[1] - cy) ** 2 + (p[2] - cz) ** 2) ** 0.5
                                for p in pts
                            )
                            # Keep hollow rotary barrel clamp collars open (e.g. minigun front ring)
                            if not (bname == "barrel" and max_r > 1.5 and len(chain) >= 10):
                                loops.append((area2, chain, (cx, cy, cz), (nnx, nny, nnz)))

            if not loops:
                submodel_cache[sub_key] = None
                continue

            # Prioritize largest missing faces first; stay strictly below MAXSTUDIOVERTS (2048)
            loops.sort(key=lambda item: item[0], reverse=True)
            mesh_add_cmds: dict[int, bytearray] = defaultdict(bytearray)
            mesh_add_tris: dict[int, int] = defaultdict(int)
            sealed_here = 0

            for _area2, chain, (cx, cy, cz), (nx, ny, nz) in loops:
                if len(verts) >= 2000 or len(norms) >= 2000:
                    break
                bone_id = chain[0][0][0]
                # Assign cap to the majority mesh of this loop so texture matches
                mesh_k = Counter(it[1][6] for it in chain).most_common(1)[0][0]
                c_vidx = len(verts)
                verts.append((cx, cy, cz))
                vbones.append(bone_id)
                c_nidx = len(norms)
                norms.append((nx, ny, nz))
                nbones.append(bone_id)

                # Pick clean UV from boundary verts belonging to mesh_k so caps
                # never jump across UV wrap seams onto unrelated atlas regions.
                same_uvs = [(it[1][2], it[1][3]) for it in chain if it[1][6] == mesh_k]
                if not same_uvs:
                    same_uvs = [(it[1][2], it[1][3]) for it in chain]
                svs_sorted = sorted(u[0] for u in same_uvs)
                tvs_sorted = sorted(u[1] for u in same_uvs)
                sc = max(-32768, min(32767, svs_sorted[len(svs_sorted) // 2]))
                tc = max(-32768, min(32767, tvs_sorted[len(tvs_sorted) // 2]))
                uv_span = max(svs_sorted[-1] - svs_sorted[0], tvs_sorted[-1] - tvs_sorted[0])
                collapse_uv = uv_span > 48

                # Emit triangle fan: reversed loop order closes the hole cleanly
                rchain = list(reversed(chain))
                fan_count = len(rchain) + 2
                cmd = mesh_add_cmds[mesh_k]
                cmd.extend(struct.pack("<h", -fan_count))
                cmd.extend(struct.pack("<HHhh", c_vidx, c_nidx, sc, tc))
                for _q, info in rchain:
                    rs, rt = (sc, tc) if (collapse_uv or info[6] != mesh_k) else (info[2], info[3])
                    cmd.extend(struct.pack("<HHhh", info[0], c_nidx, rs, rt))
                # Close fan back to first rim vertex
                first_info = rchain[0][1]
                fs, ft = (sc, tc) if (collapse_uv or first_info[6] != mesh_k) else (first_info[2], first_info[3])
                cmd.extend(struct.pack("<HHhh", first_info[0], c_nidx, fs, ft))
                mesh_add_tris[mesh_k] += len(rchain)
                sealed_here += 1

            if sealed_here == 0:
                submodel_cache[sub_key] = None
                continue

            total_sealed += sealed_here
            # Write updated vertex & normal arrays for this submodel into extra_blob
            new_vinfo_i = alloc_extra(bytes(vbones))
            new_vert_i = alloc_extra(b"".join(struct.pack("<3f", *v) for v in verts))
            new_ninfo_i = alloc_extra(bytes(nbones))
            new_norm_i = alloc_extra(b"".join(struct.pack("<3f", *n) for n in norms))
            cached_hdr = (len(verts), new_vinfo_i, new_vert_i, len(norms), new_ninfo_i, new_norm_i)
            submodel_cache[sub_key] = cached_hdr
            struct.pack_into("<6i", buf, mo + 80, *cached_hdr)
            for k, add_cmd in mesh_add_cmds.items():
                me = meshidx + k * 20
                if me in patched_meshes:
                    continue
                patched_meshes.add(me)
                full_cmd = bytearray(mesh_raw_cmds[k])
                full_cmd.extend(add_cmd)
                full_cmd.extend(struct.pack("<h", 0))
                new_tri_i = alloc_extra(bytes(full_cmd))
                struct.pack_into("<2i", buf, me, mesh_ntris[k] + mesh_add_tris[k], new_tri_i)

    if total_sealed == 0:
        return buf, 0

    while len(extra) % 4:
        extra.append(0)
    delta = len(extra)
    buf = bytearray(buf[:insert_pos]) + extra + bytearray(buf[insert_pos:])
    if ntex > 0 and texdataidx > 0:
        struct.pack_into("<i", buf, 188, texdataidx + delta)
        for t in range(ntex):
            off = texidx + t * 80 + 76
            old_pix = struct.unpack_from("<i", buf, off)[0]
            struct.pack_into("<i", buf, off, old_pix + delta)
    struct.pack_into("<i", buf, 72, len(buf))
    return buf, total_sealed


def convert_stock_to_vr_mdl(
    raw: bytes,
    scale: float,
    grip_unscaled: tuple[float, float, float],
    strip_hands: bool = True,
    seal_holes: bool = False,
) -> tuple[bytes, int]:
    """
    Convert a stock flat-screen GoldSrc v10 viewmodel into a 6DoF VR viewmodel:
      - Strips disembodied hand/arm/glove/gauntlet meshes (if strip_hands=True).
      - Applies uniform scale `scale` to all vertices, bone rest/anim translations,
        attachments, and bounding boxes.
      - Recenters all root bones by `-scale * grip_unscaled` so the grip sits at
        (0, 0, 0) in model space across every frame of every animation.
    Returns (converted_bytes, stripped_mesh_count).
    """
    if len(raw) < 244 or raw[:4] != b"IDST":
        raise ValueError("not a GoldSrc IDST studio model")
    if struct.unpack_from("<i", raw, 4)[0] != 10:
        raise ValueError("expected studio version 10")

    buf = bytearray(raw)
    gx, gy, gz = (grip_unscaled[0] * scale, grip_unscaled[1] * scale, grip_unscaled[2] * scale)

    nbones, boneidx = struct.unpack_from("<2i", buf, 140)
    nseq, seqidx = struct.unpack_from("<2i", buf, 164)
    ntex, texidx, _ = struct.unpack_from("<3i", buf, 180)
    nskin, _, skinidx = struct.unpack_from("<3i", buf, 192)
    nbp, bpidx = struct.unpack_from("<2i", buf, 204)
    natt, attidx = struct.unpack_from("<2i", buf, 212)

    texs = [
        bytes(buf[texidx + i * 80 : texidx + i * 80 + 64]).split(b"\x00", 1)[0].decode("latin1")
        for i in range(ntex)
    ]

    # 1. Scale mesh vertices (deduplicating shared submodel vertex buffers!)
    #    and strip hand/arm/gauntlet meshes
    stripped = 0
    scaled_verts_seen: set[int] = set()
    for b in range(nbp):
        nmod, _, modidx = struct.unpack_from("<3i", buf, bpidx + b * 76 + 64)
        for m in range(nmod):
            mo = modidx + m * 112
            nmesh, meshidx, nverts, _, vertidx = struct.unpack_from("<5i", buf, mo + 72)
            if scale != 1.0 and nverts > 0 and vertidx not in scaled_verts_seen:
                scaled_verts_seen.add(vertidx)
                for v in range(nverts):
                    vo = vertidx + v * 12
                    vx, vy, vz = struct.unpack_from("<3f", buf, vo)
                    struct.pack_into("<3f", buf, vo, vx * scale, vy * scale, vz * scale)
            if strip_hands and ntex > 0:
                for k in range(nmesh):
                    me = meshidx + k * 20
                    _, triidx, sref = struct.unpack_from("<3i", buf, me)
                    if 0 <= sref < nskin:
                        tidx = struct.unpack_from("<h", buf, skinidx + sref * 2)[0]
                        if 0 <= tidx < ntex and _is_vr_strip_texture(texs[tidx]):
                            struct.pack_into("<h", buf, triidx, 0)
                            stripped += 1

    # 2. Scale all bone translations/scales; shift root bones by -(gx, gy, gz)
    for i in range(nbones):
        bo = boneidx + i * 112
        parent = struct.unpack_from("<i", buf, bo + 32)[0]
        vx, vy, vz = struct.unpack_from("<3f", buf, bo + 64)
        sx, sy, sz = struct.unpack_from("<3f", buf, bo + 88)
        vx, vy, vz = vx * scale, vy * scale, vz * scale
        sx, sy, sz = sx * scale, sy * scale, sz * scale
        if parent == -1:
            vx -= gx
            vy -= gy
            vz -= gz
        struct.pack_into("<3f", buf, bo + 64, vx, vy, vz)
        struct.pack_into("<3f", buf, bo + 88, sx, sy, sz)

    # 3. Scale attachment local origins
    if scale != 1.0:
        for a in range(natt):
            ao = attidx + a * 88 + 40
            ax, ay, az = struct.unpack_from("<3f", buf, ao)
            struct.pack_into("<3f", buf, ao, ax * scale, ay * scale, az * scale)

    # 4. Transform header & sequence bounding boxes
    def xform_box(off: int) -> None:
        x0, y0, z0, x1, y1, z1 = struct.unpack_from("<6f", buf, off)
        if x0 or y0 or z0 or x1 or y1 or z1:
            struct.pack_into(
                "<6f", buf, off,
                x0 * scale - gx, y0 * scale - gy, z0 * scale - gz,
                x1 * scale - gx, y1 * scale - gy, z1 * scale - gz,
            )

    xform_box(88)   # min/max
    xform_box(112)  # bbmin/bbmax
    for i in range(nseq):
        so = seqidx + i * 176
        if scale != 1.0:
            lx, ly, lz = struct.unpack_from("<3f", buf, so + 76)
            struct.pack_into("<3f", buf, so + 76, lx * scale, ly * scale, lz * scale)
        xform_box(so + 96)

    # 5. Seal open back-faces / hollow bottom/side holes for 6DoF VR viewing
    if seal_holes:
        buf, _sealed = seal_open_holes_mdl(buf)

    validate_mdl(buf)
    return bytes(buf), stripped


def validate_mdl(data: bytes | bytearray) -> dict:
    if len(data) < 244 or data[:4] != b"IDST":
        raise ValueError("invalid IDST magic")
    ver = struct.unpack_from("<i", data, 4)[0]
    length = struct.unpack_from("<i", data, 72)[0]
    if ver != 10 or length != len(data):
        raise ValueError(f"header mismatch: ver={ver} hdr.length={length} file={len(data)}")
    numseq, seqidx = struct.unpack_from("<2i", data, 164)
    numtex, texidx, texdataidx = struct.unpack_from("<3i", data, 180)
    numbp, bpidx = struct.unpack_from("<2i", data, 204)
    cache_limit = texdataidx if (numtex > 0 and texdataidx > 0) else len(data)
    if seqidx + numseq * 176 > cache_limit:
        raise ValueError(
            f"seq table ({seqidx}..{seqidx + numseq * 176}) exceeds cached region ({cache_limit})"
        )
    if texidx + numtex * 80 > cache_limit:
        raise ValueError("texture header table exceeds cached region")
    if bpidx + numbp * 76 > cache_limit:
        raise ValueError("bodypart table exceeds cached region")
    for t in range(numtex):
        to = texidx + t * 80
        w, h, t_off = struct.unpack_from("<3i", data, to + 68)
        if t_off < cache_limit or t_off + w * h + 768 > len(data):
            raise ValueError(f"texture {t} data ({t_off}, {w}x{h}) out of bounds")
    for i in range(numseq):
        so = seqidx + i * 176
        numev, evidx = struct.unpack_from("<2i", data, so + 48)
        animidx = struct.unpack_from("<i", data, so + 124)[0]
        if animidx < 0 or animidx >= cache_limit:
            raise ValueError(f"seq {i} animindex {animidx} exceeds cached region ({cache_limit})")
        if numev > 0 and (evidx < 0 or evidx + numev * 76 > cache_limit):
            raise ValueError(f"seq {i} eventindex {evidx} exceeds cached region ({cache_limit})")
    return {"numseq": numseq, "numtex": numtex, "numbp": numbp, "length": length}


def parse_csvr_grips(cfg_text: str) -> dict[str, tuple[float, float, float, float, float]]:
    """
    Convert CSVR models/vr_weapons.cfg lines:
      models/v_ak47.mdl,pivot_x,pivot_y,pivot_z,pivot_pitch,pivot_yaw,pivot_scale
    into vkskeleton-vr eye-space grip entries:
      (right, up, back, pitch, yaw)
    In non-mirrored GoldSrc (Sven Co-op), CSVR models sit at +Y (left), so
    right = -pivot_x * scale, up = -pivot_z * scale, back = pivot_y * scale,
    pitch = -pivot_pitch, yaw = pivot_yaw.
    """
    out = {}
    for line in cfg_text.splitlines():
        line = line.strip()
        if not line or line.startswith("#") or line.startswith("//"):
            continue
        parts = [p.strip() for p in line.split(",")]
        if len(parts) < 7:
            continue
        model = parts[0]
        px, py, pz, pitch, yaw, scale10 = (float(x) for x in parts[1:7])
        sc = scale10 / 10.0 if scale10 > 0 else 1.0
        # Eye-space grip (right, up, back) and correction angles (pitch, yaw)
        out[os.path.basename(model)] = (
            round(-px * sc, 1),
            round(-pz * sc, 1),
            round(py * sc, 1),
            round(-pitch, 1),
            round(yaw, 1),
        )
    return out


def update_grips_cfg(grips_path: Path, entries: list[tuple[str, tuple[float, float, float, float, float]]]) -> None:
    existing_lines: list[str] = []
    if grips_path.is_file():
        in_block = False
        for line in grips_path.read_text().splitlines():
            if line.strip() == GRIPS_BEGIN:
                in_block = True
                continue
            if line.strip() == GRIPS_END:
                in_block = False
                continue
            if not in_block:
                existing_lines.append(line)
    else:
        existing_lines = [
            "# vkskeleton-vr weapon grips: model  right up back (units)  pitch yaw (degrees)",
            "# set in game with vr_grip / vr_grip_adjust (weapon in hand)",
        ]

    # Drop trailing blank lines before appending managed block
    while existing_lines and not existing_lines[-1].strip():
        existing_lines.pop()

    # Keep user entries intact; only write managed entries not overridden by user
    user_models = set()
    for line in existing_lines:
        s = line.strip()
        if s and not s.startswith("#") and not s.startswith("/"):
            user_models.add(s.split()[0].lower())

    out_lines = list(existing_lines)
    if entries:
        out_lines.append("")
        out_lines.append(GRIPS_BEGIN)
        for model, (r, u, b, p, y) in entries:
            if model.lower() in user_models:
                continue
            out_lines.append(f"{model} {r:.1f} {u:.1f} {b:.1f} {p:.1f} {y:.1f}")
        out_lines.append(GRIPS_END)

    grips_path.parent.mkdir(parents=True, exist_ok=True)
    grips_path.write_text("\n".join(out_lines) + "\n")


def uninstall(sven_dir: Path) -> None:
    addon = sven_dir / "svencoop_addon"
    manifest_path = addon / MANIFEST_REL
    if manifest_path.is_file():
        data = json.loads(manifest_path.read_text())
        removed = 0
        for rel in data.get("files", []):
            p = addon / rel
            if p.is_file():
                p.unlink()
                removed += 1
        manifest_path.unlink()
        # Prune empty directories we created
        for root, dirs, files in os.walk(addon / "models", topdown=False):
            if not dirs and not files:
                Path(root).rmdir()
        print(f"Removed {removed} ported file(s) from {addon}")
    else:
        print(f"No manifest at {manifest_path}")
    grips_path = sven_dir / "svencoop/vkvr_grips.cfg"
    if grips_path.is_file():
        update_grips_cfg(grips_path, [])
        print(f"Cleared managed grip block in {grips_path}")


def main() -> None:
    ap = argparse.ArgumentParser(description="Port Team Beef Lambda1VR & CSVR VR models to Sven Co-op (vkskeleton-vr)")
    ap.add_argument("--sven-dir", help="Path to Sven Co-op folder (auto-detected if omitted)")
    ap.add_argument("--lambda1vr-apk", type=Path, help="Local path to lambda1vr-v1.7.4.apk")
    ap.add_argument("--hlvr-dir", type=Path, help="Local path to maxmakesmods/Half-Life-VR repo (auto-detected in cache)")
    ap.add_argument("--hl-source", choices=["hlvr", "lambda1vr"], default="hlvr", help="Source for Half-Life 1 weapons (default: hlvr authentic HL1 VR models)")
    ap.add_argument("--csvr-dir", type=Path, help="Local path to cloned Team-Beef-Studios/CSVR repo")
    ap.add_argument("--no-campaigns", action="store_true", help="Only port root svencoop weapons (skip hlclassic/bshift/opfor/hunger)")
    ap.add_argument("--no-csvr-weapons", action="store_true", help="Skip CSVR CS 1.6 VR weapons pack (still installs v_hand.mdl)")
    ap.add_argument("--install-cs16-aliases", action="store_true", help="Also mirror CSVR weapons to svencoop_addon/models/cs16/")
    ap.add_argument("--uninstall", action="store_true", help="Remove all previously ported files and managed grips")
    args = ap.parse_args()

    sven_dir = find_sven_dir(args.sven_dir)
    if args.uninstall:
        uninstall(sven_dir)
        return

    addon = sven_dir / "svencoop_addon"
    sven_base = sven_dir / "svencoop"
    sven_downloads = sven_dir / "svencoop_downloads"
    cache_dir = Path(os.environ.get("XDG_CACHE_HOME", os.path.expanduser("~/.cache"))) / "vkskeleton-vr"

    apk_path = ensure_lambda1vr_apk(args.lambda1vr_apk, cache_dir)
    installed_files: list[str] = []
    grip_entries: list[tuple[str, tuple[float, float, float, float, float]]] = []
    needed_sounds: set[str] = set()

    print(f"Target Sven Co-op: {sven_dir}")
    print(f"Lambda1VR source:  {apk_path}")

    with zipfile.ZipFile(apk_path, "r") as zf:
        apk_entries = set(zf.namelist())
        # Case-insensitive sound index inside APK
        apk_sounds: dict[str, str] = {}
        for name in apk_entries:
            if name.startswith("assets/sound/"):
                apk_sounds[name[len("assets/sound/"):].lower()] = name
            elif name.startswith("assets/gearbox/sound/"):
                rel = name[len("assets/gearbox/sound/"):].lower()
                apk_sounds.setdefault(rel, name)

        # 1. Port Lambda1VR weapon viewmodels (root + campaigns + downloaded packs)
        plan = list(LAMBDA1VR_ROOT_MODELS)
        if not args.no_campaigns:
            plan.extend(LAMBDA1VR_CAMPAIGN_MODELS)
            plan.extend(LAMBDA1VR_DOWNLOAD_MODELS)

        l1_count = 0
        remapped_count = 0
        for dst_rel, src_rel, remap, grip in plan:
            # Only install subdirectory models if Sven Co-op (base or downloads) has the target
            stock_path = sven_base / "models" / dst_rel
            dl_path = sven_downloads / "models" / dst_rel
            ref_path = stock_path if stock_path.is_file() else (dl_path if dl_path.is_file() else None)
            if "/" in dst_rel and ref_path is None:
                continue
            zip_key = f"assets/{src_rel}"
            if zip_key not in apk_entries:
                print(f"  WARN: missing in APK: {zip_key}", file=sys.stderr)
                continue
            ported, snds = port_mdl_bytes(zf.read(zip_key), remap)
            needed_sounds.update(snds)

            # Verify sequence count covers Sven Co-op's target model if present
            if ref_path is not None:
                stock_nseq = struct.unpack_from("<i", ref_path.read_bytes(), 164)[0]
                got_nseq = struct.unpack_from("<i", ported, 164)[0]
                # v_9mmhandgun stock has 3 trailing credit dummy seqs (9..11)
                if got_nseq < stock_nseq and os.path.basename(dst_rel) != "v_9mmhandgun.mdl":
                    print(
                        f"  WARN: {dst_rel}: ported {got_nseq} seqs < target {stock_nseq}",
                        file=sys.stderr,
                    )

            out_rel = f"models/{dst_rel}"
            out_path = addon / out_rel
            out_path.parent.mkdir(parents=True, exist_ok=True)
            out_path.write_bytes(ported)
            installed_files.append(out_rel)
            grip_entries.append((out_rel, grip))
            l1_count += 1
            if remap is not None:
                remapped_count += 1

        # 2. Port Lambda1VR off-hand & torch models
        l1_hand_count = 0
        for dst_rel, src_rel in LAMBDA1VR_OFFHAND_MODELS:
            zip_key = f"assets/{src_rel}"
            if zip_key not in apk_entries:
                continue
            ported, _ = port_mdl_bytes(zf.read(zip_key), None)
            out_rel = f"models/{dst_rel}"
            out_path = addon / out_rel
            out_path.parent.mkdir(parents=True, exist_ok=True)
            out_path.write_bytes(ported)
            installed_files.append(out_rel)
            l1_hand_count += 1

        # 3. Install companion .wav sounds referenced by MDL events that Sven Co-op lacks
        snd_count = 0
        for snd_rel in sorted(needed_sounds):
            if (sven_base / "sound" / snd_rel).is_file():
                continue
            zip_key = apk_sounds.get(snd_rel.lower())
            if not zip_key:
                continue
            out_rel = f"sound/{snd_rel}"
            out_path = addon / out_rel
            out_path.parent.mkdir(parents=True, exist_ok=True)
            out_path.write_bytes(zf.read(zip_key))
            installed_files.append(out_rel)
            snd_count += 1

    print(
        f"Lambda1VR ported: {l1_count} weapon viewmodels ({remapped_count} sequence-remapped), "
        f"{l1_hand_count} off-hand/torch models, {snd_count} companion weapon sounds"
    )

    # 4. Port CSVR models (v_hand.mdl + CS 1.6 VR weapons + vr_weapons.cfg grips)
    csvr_models_dir: Path | None = None
    if args.csvr_dir:
        cand = args.csvr_dir / "3rdparty/cs16client-extras/models"
        if cand.is_dir():
            csvr_models_dir = cand
        elif args.csvr_dir.is_dir() and (args.csvr_dir / "v_hand.mdl").is_file():
            csvr_models_dir = args.csvr_dir
        else:
            sys.exit(f"error: CSVR models not found under {args.csvr_dir}")

    csvr_count = 0
    csvr_grips: dict[str, tuple[float, float, float, float, float]] = {}

    if csvr_models_dir:
        print(f"CSVR source:       {csvr_models_dir}")
        cfg_file = csvr_models_dir / "vr_weapons.cfg"
        csvr_grips = dict(CSVR_EXTRA_GRIPS)
        if cfg_file.is_file():
            csvr_grips.update(parse_csvr_grips(cfg_file.read_text()))

        # Off-hand v_hand.mdl (default animated hand for vkvr_offhand.c)
        hand_src = csvr_models_dir / "v_hand.mdl"
        if hand_src.is_file():
            ported, _ = port_mdl_bytes(hand_src.read_bytes(), None)
            out_rel = "models/vkvr/v_hand.mdl"
            out_path = addon / out_rel
            out_path.parent.mkdir(parents=True, exist_ok=True)
            out_path.write_bytes(ported)
            installed_files.append(out_rel)

        # CS 1.6 VR weapon models (vkvr/csvr/ + downloaded cs16/ server packs)
        csvr_dl_count = 0
        if not args.no_csvr_weapons:
            for mdl_path in sorted(csvr_models_dir.glob("v_*.mdl")):
                if mdl_path.name == "v_hand.mdl":
                    continue
                ported, _ = port_mdl_bytes(mdl_path.read_bytes(), None)
                out_rel = f"models/vkvr/csvr/{mdl_path.name}"
                out_path = addon / out_rel
                out_path.parent.mkdir(parents=True, exist_ok=True)
                out_path.write_bytes(ported)
                installed_files.append(out_rel)
                grip = csvr_grips.get(mdl_path.name, (-5.0, -7.0, -10.0, -1.0, 2.0))
                grip_entries.append((out_rel, grip))
                if args.install_cs16_aliases:
                    alias_rel = f"models/cs16/{mdl_path.name}"
                    alias_path = addon / alias_rel
                    alias_path.parent.mkdir(parents=True, exist_ok=True)
                    alias_path.write_bytes(ported)
                    installed_files.append(alias_rel)
                    grip_entries.append((alias_rel, grip))
                csvr_count += 1
            for dst_rel, csvr_name in CSVR_DOWNLOAD_MODELS:
                dl_path = sven_downloads / "models" / dst_rel
                src_path = csvr_models_dir / csvr_name
                if not dl_path.is_file() or not src_path.is_file():
                    continue
                ported, _ = port_mdl_bytes(src_path.read_bytes(), None)
                dl_nseq = struct.unpack_from("<i", dl_path.read_bytes(), 164)[0]
                got_nseq = struct.unpack_from("<i", ported, 164)[0]
                if got_nseq < dl_nseq:
                    print(
                        f"  WARN: {dst_rel}: CSVR {got_nseq} seqs < target {dl_nseq}",
                        file=sys.stderr,
                    )
                out_rel = f"models/{dst_rel}"
                out_path = addon / out_rel
                out_path.parent.mkdir(parents=True, exist_ok=True)
                out_path.write_bytes(ported)
                installed_files.append(out_rel)
                grip = csvr_grips.get(csvr_name, (-5.0, -7.0, -10.0, -1.0, 2.0))
                grip_entries.append((out_rel, grip))
                csvr_dl_count += 1
        print(
            f"CSVR ported:       v_hand.mdl + {csvr_count} pack models + "
            f"{csvr_dl_count} server cs16/cs16pvp overrides"
        )
    else:
        # Fallback: fetch CSVR v_hand.mdl directly from pinned commit
        out_rel = "models/vkvr/v_hand.mdl"
        out_path = addon / out_rel
        out_path.parent.mkdir(parents=True, exist_ok=True)
        with urllib.request.urlopen(f"{CSVR_RAW_BASE}/v_hand.mdl") as resp:
            ported, _ = port_mdl_bytes(resp.read(), None)
        out_path.write_bytes(ported)
        installed_files.append(out_rel)
        print("CSVR ported:       v_hand.mdl (pass --csvr-dir to also port all 32 CS 1.6 VR models)")

    # 5. Override Half-Life 1 weapons with authentic Half-Life-VR (SD + HD) models
    hlvr_models_dir: Path | None = None
    if args.hl_source == "hlvr":
        cand = args.hlvr_dir if args.hlvr_dir else (cache_dir / "Half-Life-VR")
        if (cand / "art/models").is_dir():
            hlvr_models_dir = cand / "art/models"
        elif (cand / "v_9mmar.mdl").is_file():
            hlvr_models_dir = cand
    if hlvr_models_dir:
        print(f"Half-Life-VR src:  {hlvr_models_dir}")
        hlvr_count = 0
        hlvr_remapped = 0
        grip_map = {m: g for m, g in grip_entries}
        for dst_rel, src_rel, remap, grip in HLVR_MODELS:
            if args.no_campaigns and "/" in dst_rel:
                continue
            stock_path = sven_base / "models" / dst_rel
            dl_path = sven_downloads / "models" / dst_rel
            ref_path = stock_path if stock_path.is_file() else (dl_path if dl_path.is_file() else None)
            if "/" in dst_rel and ref_path is None:
                continue
            src_path = hlvr_models_dir / src_rel
            if not src_path.is_file():
                continue
            ported, _ = port_mdl_bytes(src_path.read_bytes(), remap)
            if ref_path is not None:
                stock_nseq = struct.unpack_from("<i", ref_path.read_bytes(), 164)[0]
                got_nseq = struct.unpack_from("<i", ported, 164)[0]
                if got_nseq < stock_nseq and os.path.basename(dst_rel) != "v_9mmhandgun.mdl":
                    print(
                        f"  WARN: {dst_rel}: HLVR {got_nseq} seqs < target {stock_nseq}",
                        file=sys.stderr,
                    )
            out_rel = f"models/{dst_rel}"
            out_path = addon / out_rel
            out_path.parent.mkdir(parents=True, exist_ok=True)
            out_path.write_bytes(ported)
            installed_files.append(out_rel)
            grip_map[out_rel] = grip
            hlvr_count += 1
            if remap is not None:
                hlvr_remapped += 1
        for dst_rel, src_rel in HLVR_EXTRA_HANDS:
            src_path = hlvr_models_dir / src_rel
            if not src_path.is_file():
                continue
            ported, _ = port_mdl_bytes(src_path.read_bytes(), None)
            out_rel = f"models/{dst_rel}"
            out_path = addon / out_rel
            out_path.parent.mkdir(parents=True, exist_ok=True)
            out_path.write_bytes(ported)
            installed_files.append(out_rel)
        grip_entries = list(grip_map.items())
        print(
            f"Half-Life-VR port: {hlvr_count} authentic HL1 VR models ({hlvr_remapped} remapped) "
            f"+ 2 extra hands"
        )

    # 6. Convert classic 1999 SD OpFor/Sven/Hunger/RPG2 stock models into
    #    hand-stripped, hole-sealed, centered 6DoF VR models
    modded_count = 0
    grip_map = {m: g for m, g in grip_entries}
    for dst_rel, src_spec, sc, grip_u, do_strip in STOCK_VR_MOD_MODELS:
        if ":" in src_spec:
            src_root_name, src_rel = src_spec.split(":", 1)
            # Only install server mrc/ override if the server download exists
            if dst_rel.startswith("mrc/") and not (sven_downloads / "models" / dst_rel).is_file():
                continue
        else:
            src_root_name, src_rel = src_spec, dst_rel
        src_base = sven_base if src_root_name == "svencoop" else sven_downloads
        src_path = src_base / "models" / src_rel
        if not src_path.is_file():
            # Fallback to stock svencoop/models/ if svencoop_downloads/mrc isn't present
            src_path = sven_base / "models" / dst_rel
            if not src_path.is_file():
                continue
        converted, _ = convert_stock_to_vr_mdl(src_path.read_bytes(), sc, grip_u, do_strip, True)
        out_rel = f"models/{dst_rel}"
        out_path = addon / out_rel
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_path.write_bytes(converted)
        installed_files.append(out_rel)
        grip_map[out_rel] = GRIP_ZERO
        modded_count += 1
    grip_entries = list(grip_map.items())
    print(f"Stock VR modded:   {modded_count} classic SD OpFor/Sven/Hunger/RPG2 models sealed & converted to 6DoF VR")

    # 7. Mirror canonical root VR weapons into models/vkvr/weapons/ so seasonal
    #    event folders (e.g. svencoop_event_xmas/models/v_crowbar.mdl) and map
    #    GMR swaps can never shadow vkvr_vmoverride.c's client-side VR models.
    grip_map = {m: g for m, g in grip_entries}
    vkvr_wpn_dir = addon / "models/vkvr/weapons"
    vkvr_wpn_dir.mkdir(parents=True, exist_ok=True)
    canonical_count = 0
    for src_rel in [
        "models/v_357.mdl", "models/v_9mmar.mdl", "models/v_9mmhandgun.mdl",
        "models/v_bgrap.mdl", "models/v_chub.mdl", "models/v_crossbow.mdl",
        "models/v_crowbar.mdl", "models/v_desert_eagle.mdl", "models/v_displacer.mdl",
        "models/v_egon.mdl", "models/v_flamethrower.mdl", "models/v_gauss.mdl",
        "models/v_grenade.mdl", "models/v_hgun.mdl", "models/v_m16a2.mdl",
        "models/v_m40a1.mdl", "models/v_medkit.mdl", "models/v_minigun.mdl",
        "models/v_pipe_wrench.mdl", "models/v_rpg.mdl", "models/v_satchel.mdl",
        "models/v_satchel_radio.mdl", "models/v_saw.mdl", "models/v_shock.mdl",
        "models/v_shotgun.mdl", "models/v_spore_launcher.mdl", "models/v_squeak.mdl",
        "models/v_tripmine.mdl", "models/v_uzi.mdl",
        "models/opfor/v_knife.mdl", "models/opfor/v_penguin.mdl",
    ]:
        src_p = addon / src_rel
        if not src_p.is_file():
            continue
        dst_rel = f"models/vkvr/weapons/{src_p.name}"
        (addon / dst_rel).write_bytes(src_p.read_bytes())
        installed_files.append(dst_rel)
        grip_map[dst_rel] = grip_map.get(src_rel, GRIP_ZERO)
        canonical_count += 1
    grip_entries = list(grip_map.items())
    print(f"VR canonical dir:  {canonical_count} models mirrored to models/vkvr/weapons/")

    # 8. Write calibrated grips to svencoop/vkvr_grips.cfg
    grips_path = sven_base / "vkvr_grips.cfg"
    update_grips_cfg(grips_path, grip_entries)
    print(f"Updated grips:     {grips_path} ({len(grip_entries)} entries)")

    # 6. Save manifest for clean uninstall
    manifest_path = addon / MANIFEST_REL
    manifest_path.write_text(
        json.dumps(
            {
                "lambda1vr_tag": LAMBDA1VR_TAG,
                "csvr_commit": CSVR_COMMIT,
                "files": sorted(set(installed_files)),
            },
            indent=2,
        )
        + "\n"
    )
    print(f"Saved manifest:    {manifest_path} ({len(set(installed_files))} files)")


if __name__ == "__main__":
    main()
