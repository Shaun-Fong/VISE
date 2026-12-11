#!/usr/bin/env python3
"""Build and validate static data & assets for the VISE Developer Portal (site/).

Reads:
  - profiles/natives.1.0.2.1.json                       (6,829 binary-verified 1.0.2.1 natives across 58 namespaces)
  - docs/ragetools-pr-patches.json                      (1,051 verified x64 ABI diffs, NOOPs, crash hazards, aliases)
  - docs/re-deep/discovered-unnamed-natives.json        (349 binary-proven unnamed native discoveries)
  - docs/re-deep/scarlett-1.0.2.1-assets.json           (329 verified vehicles + Leonida playable map bounds)
  - docs/re-deep/ecs-components-1.0.2.1.json            (159 fixed-domain + 68 global polymorphic ECS components)
  - docs/re-deep/player-swap-and-mods-1.0.2.1.json      (Jason/Lucia swap, PersChar & 30 vehicle mod slots/parts)
  - docs/re-deep/explosions-radio-weapons-1.0.2.1.json  (69 eExplosionTag, 79 RadioGenre, 45 weapon/damage/fire enums)
  - docs/re-deep/interiors-props-timecycles-1.0.2.1.json (17 timecycles, 39 AnimPostFX, interiors/IPLs & props ABI)
  - docs/re-deep/law-peds-world-1.0.2.1.json            (6-star wanted cap, 158 LAW:: natives, DispatchType 0..13, CPedECS_C4A, sandbox ABI traps)
  - docs/re-deep/cam-hud-streaming-1.0.2.1.json         (100% radians CAMERA::, 4B blip handles, unpacked-f32 waypoint trap, 64-bit MM3-64 streaming)
  - docs/re-deep/vehicle-physics-controls-1.0.2.1.json  (90 VEHICLE:: natives, normalized [0..1] health/dirt, lights 1/2, 30 eVehicleClass, CVehicleECS_C12)
  - docs/re-deep/inventory-weapons-combat-1.0.2.1.json  (2L/2S/1C carry limits, Wallet/Bank/Stash buckets, persistent cheat bits, SET_AMMO_IN_CLIP Guid* break)
  - docs/re-deep/weather-time-water-1.0.2.1.json        (123 MISC/CLOCK/WATER natives, 7 weather hashes, Beaufort -1..12, global water offset, misnamed wind/snow)
  - docs/re-deep/ped-flags-anims-tasks-1.0.2.1.json     (1,116 ePedScriptConfigFlags, 163 eCombatAttributes, 21 eRagdollBlockingFlags, JOAAT32 anims & tasks)
  - docs/re-deep/vehicle-paints-cosmetics-1.0.2.1.json  (86 cosmetic VEHICLE:: natives, g_PaintCatalog 0x0A922F70, CPlateData 8-char plate writer, 21 light groups, 7 anomalies)
  - docs/re-deep/ped-spawning-population-1.0.2.1.json   (81 ped-spawning/group/population natives, 3x traffic cap breakthrough, 16B CPedGroup, eAcquaintanceType 0..5, 4-cell CLEAR_AREA)
  - docs/re-deep/zones-pathfind-scripts-1.0.2.1.json    (118 zones/PATH/SCRIPT/ANIMSCENE/AUDIO/telemetry natives, g_mapZones, mixed PATH:: heading units, scrVmContext/GtaThread layouts, SYSTEM::SETTIMERA trap)
  - docs/re-deep/promotion-candidates-v0.3.json         (648 deduplicated Pass 1–3 promotion candidates cross-checked against discovery passes)
  - docs/releases/v*.md & GameUI / VISE::_ADD_TEXT_MESSAGE guides (v0.3.2 release metadata & doc index in site/data/meta.json)
  - plugins/vise-menu/src/trainer.cpp                   (106 verified 32-bit weapon keys)
  - plugins/vise-menu/src/leonida_landmarks.hpp         (27 verified Leonida landmarks)
  - docs/assets/* (and docs/images/* if present)

Writes:
  - site/data/natives-index.json               (compact deterministic JSON native + discovery + deep-RE ABI index)
  - site/data/assets-index.json                (compact vehicles, weapons & Leonida map index, < 250 KiB)
  - site/data/ecs-index.json                   (compact ECS component & struct field index, < 350 KiB)
  - site/data/world-systems.json               (compact Wave-2..7 12-domain deep RE systems index, < 550 KiB)
  - site/data/meta.json                        (portal summary metadata & verified counts, < 32 KiB)
  - site/assets/*                              (synchronized showcase imagery)

Usage:
  python scripts/build-docs-site.py
  python scripts/build-docs-site.py --check
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import shutil
import sys
from pathlib import Path
from typing import Any

REPO_ROOT = Path(__file__).resolve().parent.parent
NATIVES_PATH = REPO_ROOT / "profiles" / "natives.1.0.2.1.json"
PATCHES_PATH = REPO_ROOT / "docs" / "ragetools-pr-patches.json"
DISCOVERIES_PATH = REPO_ROOT / "docs" / "re-deep" / "discovered-unnamed-natives.json"
DISCOVERIES_PASS2_PATH = REPO_ROOT / "docs" / "re-deep" / "discovered-unnamed-natives-pass2.json"
DISCOVERIES_PASS3_PATH = REPO_ROOT / "docs" / "re-deep" / "discovered-unnamed-natives-pass3.json"
ASSETS_RE_PATH = REPO_ROOT / "docs" / "re-deep" / "scarlett-1.0.2.1-assets.json"
ECS_RE_PATH = REPO_ROOT / "docs" / "re-deep" / "ecs-components-1.0.2.1.json"
PLAYER_MODS_RE_PATH = REPO_ROOT / "docs" / "re-deep" / "player-swap-and-mods-1.0.2.1.json"
EXPLOSIONS_RADIO_RE_PATH = REPO_ROOT / "docs" / "re-deep" / "explosions-radio-weapons-1.0.2.1.json"
INTERIORS_PROPS_RE_PATH = REPO_ROOT / "docs" / "re-deep" / "interiors-props-timecycles-1.0.2.1.json"
LAW_PEDS_RE_PATH = REPO_ROOT / "docs" / "re-deep" / "law-peds-world-1.0.2.1.json"
CAM_HUD_STREAMING_RE_PATH = REPO_ROOT / "docs" / "re-deep" / "cam-hud-streaming-1.0.2.1.json"
VEHICLE_PHYSICS_RE_PATH = REPO_ROOT / "docs" / "re-deep" / "vehicle-physics-controls-1.0.2.1.json"
INVENTORY_COMBAT_RE_PATH = REPO_ROOT / "docs" / "re-deep" / "inventory-weapons-combat-1.0.2.1.json"
WEATHER_TIME_WATER_RE_PATH = REPO_ROOT / "docs" / "re-deep" / "weather-time-water-1.0.2.1.json"
PED_FLAGS_ANIMS_RE_PATH = REPO_ROOT / "docs" / "re-deep" / "ped-flags-anims-tasks-1.0.2.1.json"
VEHICLE_PAINTS_RE_PATH = REPO_ROOT / "docs" / "re-deep" / "vehicle-paints-cosmetics-1.0.2.1.json"
PED_SPAWNING_RE_PATH = REPO_ROOT / "docs" / "re-deep" / "ped-spawning-population-1.0.2.1.json"
ZONES_PATHFIND_SCRIPTS_RE_PATH = REPO_ROOT / "docs" / "re-deep" / "zones-pathfind-scripts-1.0.2.1.json"
PROMOTION_CANDIDATES_PATH = REPO_ROOT / "docs" / "re-deep" / "promotion-candidates-v0.3.json"
RE_DEEP_DIR = REPO_ROOT / "docs" / "re-deep"
RELEASES_DIR = REPO_ROOT / "docs" / "releases"
GAME_UI_FRAMEWORK_DOC = REPO_ROOT / "docs" / "game-ui-framework.md"
GAME_UI_BRIDGE_DOC = REPO_ROOT / "docs" / "game-ui-native-bridge.md"
GAME_UI_DEMO_DOC = REPO_ROOT / "docs" / "game-ui-demo.md"
LUAU_COOKBOOK_DOC = REPO_ROOT / "docs" / "luau-cookbook.md"
TRAINER_CPP_PATH = REPO_ROOT / "plugins" / "vise-menu" / "src" / "trainer.cpp"

WORLD_SYSTEMS_RE_PATHS = (
    PLAYER_MODS_RE_PATH,
    EXPLOSIONS_RADIO_RE_PATH,
    INTERIORS_PROPS_RE_PATH,
    LAW_PEDS_RE_PATH,
    CAM_HUD_STREAMING_RE_PATH,
    VEHICLE_PHYSICS_RE_PATH,
    INVENTORY_COMBAT_RE_PATH,
    WEATHER_TIME_WATER_RE_PATH,
    PED_FLAGS_ANIMS_RE_PATH,
    VEHICLE_PAINTS_RE_PATH,
    PED_SPAWNING_RE_PATH,
    ZONES_PATHFIND_SCRIPTS_RE_PATH,
)
DEEP_RE_DATASET_PATHS = (
    DISCOVERIES_PATH,
    DISCOVERIES_PASS2_PATH,
    DISCOVERIES_PASS3_PATH,
    ASSETS_RE_PATH,
    ECS_RE_PATH,
    *WORLD_SYSTEMS_RE_PATHS,
)
INDEXED_RE_DEEP_JSON_PATHS = (
    *DEEP_RE_DATASET_PATHS,
    PROMOTION_CANDIDATES_PATH,
)
LANDMARKS_HPP_PATH = REPO_ROOT / "plugins" / "vise-menu" / "src" / "leonida_landmarks.hpp"

SITE_DIR = REPO_ROOT / "site"
DATA_DIR = SITE_DIR / "data"
INDEX_OUT_PATH = DATA_DIR / "natives-index.json"
ASSETS_OUT_PATH = DATA_DIR / "assets-index.json"
ECS_OUT_PATH = DATA_DIR / "ecs-index.json"
WORLD_SYSTEMS_OUT_PATH = DATA_DIR / "world-systems.json"
META_OUT_PATH = DATA_DIR / "meta.json"
ASSETS_OUT_DIR = SITE_DIR / "assets"
ASSET_SOURCE_DIRS = [REPO_ROOT / "docs" / "assets", REPO_ROOT / "docs" / "images"]
IMAGE_EXTS = {".png", ".jpg", ".jpeg", ".webp", ".svg", ".gif"}

MAX_NATIVES_INDEX_BYTES = 2 * 1024 * 1024   # 2 MiB budget
MAX_ASSETS_INDEX_BYTES = 250 * 1024         # 250 KiB budget
MAX_ECS_INDEX_BYTES = 350 * 1024            # 350 KiB budget
MAX_WORLD_SYSTEMS_BYTES = 550 * 1024        # 550 KiB budget (9 deep-RE systems)
MAX_META_BYTES = 32 * 1024                  # 32 KiB budget
MAX_TOTAL_DATA_BYTES = 2_500_000            # 2.5 MB (~2,441 KiB) combined budget

FLAG_OFFICIAL_NAMED = 1 << 0   # Official/non-underscore symbol name
FLAG_UNNAMED_HEX = 1 << 1      # Raw hex/unnamed symbol (_0x..., 0x..., N_0x...)
FLAG_ABI_PATCH = 1 << 2        # Present in docs/ragetools-pr-patches.json patches[]
FLAG_NOOP_STUB = 1 << 3        # noop_or_const_stub category
FLAG_CRASH_HAZARD = 1 << 4     # critical_crash_hazard or overflow/partial/alignment hazard
FLAG_IMPL_ALIAS = 1 << 5       # Member of an impl_aliases shared-implementation group
FLAG_BASELINE_CONF = 1 << 6    # Present in baseline_signature_differs_confirmations[]
FLAG_NEWLY_DISCOVERED = 1 << 7 # Present in discovered-unnamed-natives.json (Pass 1 or Pass 2)
FLAG_DEEP_RE_NOTE = 1 << 8     # Enriched with Wave-3/4 deep disassembly ABI notes/hazards
FLAG_ECS_TOUCH = 1 << 9        # Touches one or more fixed-domain or global polymorphic ECS components

CRASH_HAZARD_CATEGORIES = {
    "multi_cell_struct_return",
    "out_ptr_or_split_handle_mismatch",
    "unzeroed_partial_return",
}

SEVERITY_ORDER = [
    "critical_crash_hazard",
    "high_abi_mismatch",
    "medium_behavior_stub",
    "info_any_upgrade",
]

PROOF_CHANNEL_ORDER = [
    "BINARY_STRING",
    "EXCLUSIVE_CALLEE",
    "JOAAT32_CONST",
    "VTABLE_MATCH",
    "ECS_FIELD_MATCH",
    "ECS_COMPONENT_ID",
    "GETTER_SETTER_TWIN",
    "CALLEE_2HOP_EXCLUSIVE",
    "VTABLE_SLOT_MATCH",
    "ECS_STRUCT_FINGERPRINT",
    "CONST_TABLE_MATCH",
    "GLOBAL_SINGLETON_TWIN",
    "BOOTSTRAP_ANCHOR_MATCH",
]

VEHICLE_CATEGORIES_ORDERED = [
    ("super", "Super"),
    ("sports", "Sports"),
    ("sports_classics", "Sports Classics"),
    ("muscle", "Muscle"),
    ("coupes", "Coupes"),
    ("sedans", "Sedans"),
    ("compacts", "Compacts"),
    ("suvs", "SUVs"),
    ("off_road", "Off-Road"),
    ("pickups_trucks", "Pickups & Trucks"),
    ("vans", "Vans"),
    ("motorcycles", "Motorcycles"),
    ("bicycles", "Bicycles & Mobility"),
    ("boats_watercraft", "Boats & Watercraft"),
    ("helicopters", "Helicopters"),
    ("planes", "Planes"),
    ("emergency", "Emergency"),
    ("military", "Military"),
    ("commercial", "Commercial"),
    ("industrial", "Industrial"),
    ("service", "Service & Buses"),
    ("utility", "Utility"),
    ("trailers", "Trailers"),
    ("trains", "Trains"),
    ("variants_damage", "Damage Variants"),
]

WEAPON_CATEGORIES_ORDERED = [
    ("weap_cat_pistols", "pistols", "Pistols"),
    ("weap_cat_revolvers", "revolvers", "Revolvers"),
    ("weap_cat_smgs", "smgs", "SMGs"),
    ("weap_cat_shotguns", "shotguns", "Shotguns"),
    ("weap_cat_rifles", "rifles", "Assault & Tactical Rifles"),
    ("weap_cat_snipers", "snipers", "Snipers"),
    ("weap_cat_heavy", "heavy", "Heavy, LMGs & Launchers"),
    ("weap_cat_explosives", "explosives", "Explosives"),
    ("weap_cat_melee", "melee", "Melee"),
    ("weap_cat_tools_sports", "tools_sports", "Tools & Sports"),
]

MAP_REGIONS_ORDERED = [
    ("vice_city", "Vice City & Central"),
    ("vice_keys", "Vice Keys"),
    ("south_coast", "South Coast & Grassrivers"),
    ("north_nw", "Port Gellhorn & Northern Mountains"),
    ("offshore", "Offshore & Deep Ocean"),
    ("sky", "Sky Overlooks"),
]

UNNAMED_HEX_RE = re.compile(r"^(?:_?0[xX][0-9A-Fa-f]{6,}|N_0[xX][0-9A-Fa-f]{6,})$")


def normalize_hex(value: str) -> str:
    s = value.strip()
    if s.lower().startswith("0x"):
        return "0x" + s[2:].upper()
    return s.upper()


def trim_text(text: str, max_len: int) -> str:
    cleaned = " ".join(text.split())
    if len(cleaned) <= max_len:
        return cleaned
    return cleaned[: max_len - 1].rstrip() + "…"


def build_deep_re_notes_map(
    natives_doc: dict[str, Any],
    law_peds_doc: dict[str, Any],
    cam_hud_doc: dict[str, Any],
    veh_physics_doc: dict[str, Any],
    inv_combat_doc: dict[str, Any],
    weather_doc: dict[str, Any],
    ped_flags_doc: dict[str, Any],
    veh_paints_doc: dict[str, Any],
    ped_spawning_doc: dict[str, Any],
    zones_pathfind_doc: dict[str, Any],
) -> dict[str, dict[str, Any]]:
    """Build a normalized-hash -> deep-RE ABI badge & note map from Wave-3..7 datasets."""
    out: dict[str, dict[str, Any]] = {}
    profile_by_name: dict[str, dict[str, Any]] = {
        str(n["name"]): n for n in natives_doc.get("natives", []) if n.get("name") and n.get("hash")
    }

    def fmt_args(entry: dict[str, Any]) -> str:
        if "script_cells" in entry:
            return _format_native_args(entry.get("script_cells"))
        if "arg_cells" in entry:
            return _format_native_args(entry.get("arg_cells"))
        if "args" in entry:
            return _format_native_args(entry.get("args"))
        if "abi" in entry and entry.get("abi"):
            return str(entry["abi"])
        return ""

    # Curated overrides for flagship Wave-3/4/5 hazards, traps & misnamed natives
    curated: dict[str, tuple[str, str, bool, bool]] = {
        # hash -> (kind, badge_label, is_crash_hazard, is_noop_stub)
        # Wave-3/4: Law, Sandbox, Camera, HUD & Streaming
        "0x9CE61954D5D63565": ("hazard", "VMOVAPS ALIGN16", True, False),
        "0x43D5F41AED047FF0": ("hazard", "UNPACKED 3×f32", True, False),
        "0xACCB24C8CE258313": ("hazard", "SKIPPED +0x28 CELL", True, False),
        "0x7042B9CCAD69C9EC": ("hazard", "INCIDENT ID ABI", True, False),
        "0xB8555AB50D3C3625": ("hazard", "4B BLIP PTR", False, False),
        "0x344739AAF8F29535": ("misnamed", "MISNAMED TIMER", False, False),
        "0x0027EED4D15D9B32": ("misnamed", "MISNAMED STOP", False, False),
        "0x21066F23131802B8": ("noop", "NOOP STUB", False, True),
        "0x742054EA53D89812": ("abi_change", "7-CELL · VEH NO-OP", False, False),
        "0x7A68274AE9918309": ("abi_change", "VEHICLE NO-OP", False, False),
        "0x27306B56B7FA2D4E": ("abi_change", "3-CELL (-1 ROOT)", False, False),
        "0x834CDF67555CB075": ("abi_change", "4-CELL TASK ABI", False, False),
        "0xE9500D321E10C3ED": ("abi_change", "3-CELL TASK ABI", False, False),
        "0xAF7AB7A9697D509F": ("abi_change", "VMINSS 1.0 CAP", False, False),
        "0xD4074D363491668F": ("abi_change", "6-ZONE ARMOUR", False, False),
        "0xC3357AF4A6E5DEC9": ("abi_change", "6-ZONE ARMOUR", False, False),
        "0x6FC6758E4241EB7C": ("abi_change", "6-ZONE ARMOUR", False, False),
        "0x54B629567F80CD9A": ("abi_change", "RAGDOLL STRUCT*", False, False),
        "0x11DC91E6D75B42D3": ("abi_change", "6-STAR CAP", False, False),
        "0x611B6219061182BE": ("abi_change", "4-CELL DIRTY BOOL", False, False),
        "0xF52878E69C20597E": ("radians", "RADIANS · 5-CELL", False, False),
        "0x4292902F92D3BE57": ("abi_change", "EXTRA FILTER ARG", False, False),
        "0xF812ADA38B08B2CD": ("abi_change", "3-CELL · JOAAT32", False, False),
        "0x15B993B9A8320786": ("abi_change", "JOAAT32 · 4B CAM", False, False),
        "0xD81D29F467466460": ("radians", "RADIANS · JOAAT32", False, False),
        "0xF9D89F596FC8A650": ("abi_change", "REF-COUNTED FADE", False, False),
        "0x4CEEDCC24AA10604": ("abi_change", "REF-COUNTED FADE", False, False),
        "0x63C1863CA574FEE6": ("live", "REAL SCENE STOP", False, False),
        "0x8E930071290C4928": ("alias", "MM3-64 · ALIAS", False, False),
        "0xAF2E76B07C5728E9": ("alias", "VEC3 · ALIAS", False, False),
        # Wave-4/5: Vehicle Physics & Powertrain
        "0xDAE82BAE3137EEBD": ("misnamed", "MISNAMED DOOR BIT", False, False),
        "0x74B9AB107423A466": ("abi_change", "SCALE [0..1]", False, False),
        "0x0D73985FAA33551B": ("abi_change", "SCALE [0..1]", False, False),
        "0x116EA2F58A73CB9F": ("abi_change", "DIRT [0..1]", False, False),
        "0x6AD351829D60F5F1": ("abi_change", "MODES 1/2 ONLY", False, False),
        "0x2A6CF278FD7300BD": ("noop", "NOOP STUB", False, True),
        "0x178990082BD779FC": ("noop", "NOOP STUB", False, True),
        "0x56B70723DC7E6882": ("noop", "NOOP STUB", False, True),
        "0x047290F0CA65715E": ("noop", "NOOP STUB", False, True),
        "0x0F6BB7512E461A16": ("noop", "NOOP STUB", False, True),
        # Wave-4/5: Inventory, Weapons & Combat
        "0x29A34B68232D56CB": ("hazard", "GUID* ABI BREAK", True, False),
        "0xF14EF1058EFF53D6": ("hazard", "INCOMING DMG TRAP", False, False),
        "0x1CBAF3CD83359F0E": ("noop", "NOOP STUB", False, True),
        "0x080FFE81EDA3499E": ("misnamed", "FIRE AMMO BIT 1", False, False),
        "0xFC2FB742A0E6A6F3": ("abi_change", "PERSISTENT BIT 0", False, False),
        "0x8534B36C6846E0EF": ("abi_change", "CARRY CAP MAX 50", False, False),
        "0x45784518C096EBA4": ("abi_change", "NPC LOOT ONLY", False, False),
        "0x797B3E4A563769F1": ("abi_change", "NPC LOOT ONLY", False, False),
        # Wave-4/5: Weather, Clock & Water
        "0xA0A82DD5D52BBF6E": ("misnamed", "WETNESS OVERRIDE", False, False),
        "0xA117AF47CF2C2E11": ("misnamed", "CLEAR WETNESS", False, False),
        "0x670513015E5CCC78": ("misnamed", "ENV WEATHER BLEND", False, False),
        "0xD97CF029E6C203FA": ("noop", "ORPHAN WRITE-ONLY", False, True),
        "0x393BEE86D6E94CF2": ("noop", "NOOP STUB", False, True),
        "0x06E9466BDBC31217": ("noop", "NOOP STUB", False, True),
        "0x04D21127C5AD3A60": ("abi_change", "4-ARG SKIP_TIME", False, False),
        "0x6D40C881B2E5A6F3": ("hazard", "SCRTHREAD CRASH", True, False),
        "0x5E2192A205C1C357": ("abi_change", "4-ARG · JOAAT32", False, False),
        "0x23FB56602FF3D27D": ("abi_change", "MIN FLOOR ONLY", False, False),
        "0x077EC09603F21411": ("abi_change", "BEAUFORT -1..12", False, False),
        "0x0E6AB09603F21411": ("abi_change", "GLOBAL FLOOD Z", False, False),
        "0xD77EC09603574DC0": ("abi_change", "PACKED 16B VEC3", False, False),
        "0x5D9D3FC0230C96F5": ("abi_change", "PACKED 16B VEC3", False, False),
        # Wave-4/5: Ped Flags, Anims & Tasks
        "0xB818030E885E113A": ("abi_change", "0x90 STRUCT*", False, False),
        "0xD3102DEA56E81C60": ("hazard", "SKIPPED +0x18 · KEY64", True, False),
        "0xB0E190742894A84B": ("hazard", "80B PACKED STRUCT", True, False),
        "0x9A6288581D5D55D0": ("hazard", "SKIPPED +0x40 CELL", True, False),
        "0x2DC73A2E11F7366D": ("abi_change", "SKIPPED +0x10", False, False),
        "0xB92F63573DF1AF55": ("abi_change", "8-CELL · TIMEOUT!=0", False, False),
        "0xCDE06B4B579D5D52": ("abi_change", "JOAAT32 ANIM DICT", False, False),
        "0xFF64BF35D8009017": ("abi_change", "JOAAT32 ANIM DICT", False, False),
        "0xAC5CC2B9B89CEBAF": ("abi_change", "JOAAT32 ANIM DICT", False, False),
        "0xF280EAF2AC80BB34": ("abi_change", "JOAAT32 ANIM DICT", False, False),
        "0x857DFED91089EE4A": ("abi_change", "JOAAT32 CLIP SET", False, False),
        "0x25E33C4DE0DC2949": ("abi_change", "JOAAT32 CLIP SET", False, False),
        "0x1183290F7E805E4E": ("abi_change", "JOAAT32 CLIP SET", False, False),
        "0x40BE3B9CE6EC01B3": ("abi_change", "1,116 SCRIPT FLAGS", False, False),
        "0xF86A1FE660886B8C": ("abi_change", "163 COMBAT ATTRS", False, False),
        "0x988D727BD996A138": ("abi_change", "21-BIT MASK", False, False),
        # Wave-6: Vehicle Paints, Plates, Lights & Cosmetics
        "0xD1B461FC37233075": ("hazard", "NULL-DEREF OUT PTR", True, False),
        "0xC69FD0AC27EBDCDC": ("misnamed", "ENGINE RPM (NOT ENVEFF)", False, False),
        "0x330984446DA4D737": ("misnamed", "HAZARD LIGHTS", False, False),
        "0x7B4F18B61EF608EC": ("abi_change", "BOOL PRESENCE ONLY", False, False),
        "0x26C8AB6462ED073B": ("abi_change", "3 MODELS ONLY", False, False),
        "0x1B9107B9A2DDFF65": ("abi_change", "SIREN MODE 4", False, False),
        "0xCC9674C536710C5C": ("abi_change", "MOD ITEM HASH", False, False),
        # Wave-6: Ped Spawning, Groups & Population
        "0xCF9B81F4F8A39054": ("hazard", "NOT CPEDGROUP TRAP", True, False),
        "0xC3A8018F37C83A00": ("hazard", "PAD +0x30 · RES!= -1", True, False),
        "0x84FAC91ED5FE7B56": ("hazard", "PAD +0x38 · RES!= -1", True, False),
        "0x8028290CFD9E5C58": ("hazard", "PAD +0x20 · RES!= -1", True, False),
        "0xF6BF758C39719D5A": ("hazard", "PAD +0x20 · RES!= -1", True, False),
        "0x066C9A3A33F10EBF": ("hazard", "16B VMOVUPS ZERO", True, False),
        "0x42E65B68B32C7387": ("hazard", "16B VMOVUPS ZERO", True, False),
        "0x5500241FDEFFE663": ("abi_change", "3X TRAFFIC CAP", False, False),
        "0xFA3FF61B2CBDA50C": ("misnamed", "PERSISTENT VEH CAP", False, False),
        "0x15882A4EC477D569": ("abi_change", "4-CELL · U64 MASK", False, False),
        "0xD6A6DBC9C781CF9A": ("abi_change", "JOAAT32 (NOT STR)", False, False),
        "0xAB9A0431D587E69F": ("abi_change", "16B GRP · 3RD BOOL", False, False),
        "0x5E3FC76785AA9EBC": ("abi_change", "REDUCTION ONLY <=1", False, False),
        "0x1DF591DA54F2AAC0": ("abi_change", "REDUCTION ONLY <=1", False, False),
        "0x20E10293D13ADD21": ("live", "UNCLAMPED 0x..3x", False, False),
        # Wave-7: Zones, Pathfinding, Script VM & Cutscenes/Audio/Telemetry
        "0x0DBE8AFEE93E1FA1": ("misnamed", "MISNAMED GC SETTER", True, False),
        "0xBF3948AADF480964": ("misnamed", "BGSCRIPT MGR", False, False),
        "0xDDEDEFC91E014B73": ("hazard", "IN RAD · OUT DEG", True, False),
        "0xA4747B395C86E46E": ("hazard", "DEGREES · ALIGN16", True, False),
        "0x5A8F016DECD0AD44": ("hazard", "SKIP +0x10/+0x18", True, False),
        "0xBF48C5826C1F247B": ("hazard", "SKIP +0x18/+0x28", True, False),
        "0xA0F855F83DB2884B": ("hazard", "SKIP +0x18/+0x28", True, False),
        "0x37E7EAF72A7ECC79": ("hazard", "PACKED 2D CELL 0", True, False),
        "0xDB211E0471728D00": ("hazard", "VMOVAPS ALIGN16", True, False),
        "0x34DBCCABDC3002B3": ("hazard", "RAD · ALIGN16", True, False),
        "0x9F9D0EB5D053DCA5": ("hazard", "RAD · ALIGN16", True, False),
        "0x2083D368D7ACC242": ("noop", "NOOP STUB", False, True),
        "0xA30F4C78C1697E9D": ("abi_change", "JOAAT32 (NOT STR)", False, False),
        "0xCA4D7C2F8DB34762": ("abi_change", "RETURNS JOAAT32", False, False),
        "0x27059BE8B91651C9": ("abi_change", "LOCKLESS · 2-CELL", False, False),
        "0x5ACCC56D14E3983C": ("hazard", "GC OBJ* AT +0x08", True, False),
        "0x5856A33AB305C4EB": ("hazard", "MANAGED GC STR*", True, False),
        "0xAFF7A1B9425F81A6": ("abi_change", "JOAAT32 (NOT STR)", False, False),
        "0x316D9E331851B805": ("hazard", "SKIPPED +0x00 CELL", True, False),
    }

    wave7_override_hashes = {
        "0x0DBE8AFEE93E1FA1",
        "0xBF3948AADF480964",
        "0xDDEDEFC91E014B73",
        "0xA4747B395C86E46E",
        "0x5A8F016DECD0AD44",
        "0xBF48C5826C1F247B",
        "0xA0F855F83DB2884B",
        "0x37E7EAF72A7ECC79",
        "0xDB211E0471728D00",
        "0x34DBCCABDC3002B3",
        "0x9F9D0EB5D053DCA5",
        "0x2083D368D7ACC242",
        "0xA30F4C78C1697E9D",
        "0xCA4D7C2F8DB34762",
        "0x27059BE8B91651C9",
        "0x5ACCC56D14E3983C",
        "0x5856A33AB305C4EB",
        "0xAFF7A1B9425F81A6",
        "0x316D9E331851B805",
    }

    wave6_override_hashes = {
        "0xD1B461FC37233075",
        "0xC69FD0AC27EBDCDC",
        "0x330984446DA4D737",
        "0x7B4F18B61EF608EC",
        "0x26C8AB6462ED073B",
        "0x1B9107B9A2DDFF65",
        "0xCC9674C536710C5C",
        "0xCF9B81F4F8A39054",
        "0xC3A8018F37C83A00",
        "0x84FAC91ED5FE7B56",
        "0x8028290CFD9E5C58",
        "0xF6BF758C39719D5A",
        "0x066C9A3A33F10EBF",
        "0x42E65B68B32C7387",
        "0x5500241FDEFFE663",
        "0xFA3FF61B2CBDA50C",
        "0x15882A4EC477D569",
        "0xD6A6DBC9C781CF9A",
        "0xAB9A0431D587E69F",
        "0x5E3FC76785AA9EBC",
        "0x1DF591DA54F2AAC0",
        "0x20E10293D13ADD21",
    }

    # Index extra trap findings by hash from law_peds_doc and veh_paints_doc
    law_trap_text: dict[str, str] = {}
    for tr in law_peds_doc.get("sandbox_natives_audit", {}).get("critical_abi_traps", []):
        if tr.get("hash") and tr.get("finding"):
            law_trap_text[normalize_hex(str(tr["hash"]))] = str(tr["finding"])
    for cf in veh_paints_doc.get("critical_findings", []):
        if cf.get("hash") and cf.get("proof"):
            law_trap_text[normalize_hex(str(cf["hash"]))] = str(cf["proof"])

    def register(entry: dict[str, Any], tab: str, group: str, force_override: bool = False) -> None:
        raw_h = entry.get("hash")
        if not raw_h:
            return
        hashes = [normalize_hex(part) for part in str(raw_h).split("/") if part.strip()]
        for h in hashes:
            if h in out and not force_override:
                continue
            st = str(entry.get("status") or "live")
            st_u = st.upper()
            raw_u = str(entry.get("angle_or_fov_unit") or entry.get("unit") or "").strip()
            unit = "" if raw_u in ("", "—", "-") else raw_u
            args_s = fmt_args(entry)
            ret_s = str(entry.get("return_type") or entry.get("return") or entry.get("ret") or "void")
            note_s = (
                law_trap_text.get(h)
                or entry.get("gta5_to_gta6_diff")
                or entry.get("breaking_change")
                or entry.get("abi_notes")
                or entry.get("notes")
                or entry.get("proof")
                or entry.get("behavior")
                or entry.get("clamp_range")
                or ""
            )
            if not note_s and "(" in st and ")" in st:
                note_s = st
            if h in curated:
                kind, label, is_crash, is_noop = curated[h]
            else:
                is_crash = "CRASH TRAP" in st_u
                is_noop = "NOOP" in st_u or "STUBBED" in st_u or "ORPHAN" in st_u or "NO-OP" in str(note_s).upper()
                note_u = str(note_s).upper()
                if is_crash:
                    kind, label = "hazard", "CRASH TRAP"
                elif is_noop:
                    kind, label = "noop", "NOOP STUB"
                elif "MISNAMED" in st_u or "CONTRADICTS UPSTREAM" in note_u:
                    kind, label = "misnamed", "MISNAMED"
                elif "ALIAS" in st_u:
                    kind, label = "alias", "IMPL ALIAS"
                elif "RADIANS" in unit.upper():
                    kind, label = "radians", "RADIANS"
                elif "DEGREES" in unit.upper():
                    kind, label = "fov_deg", "FOV DEGREES"
                elif "TAKES_PED_GUID" in st_u:
                    kind, label = "abi_change", "PED GUID ABI"
                elif "BREAKING" in note_u or "BREAKING" in st_u or "CHANGED_FROM_GTAV" in st_u or "ACTIVE_BEHAVIOR_CHANGED" in st_u:
                    kind, label = "abi_change", "1.0.2.1 ABI"
                elif group == "streaming" and "MM3-64" in args_s.upper():
                    kind, label = "abi_change", "MM3-64 MODEL"
                elif group == "hud_map" and "4B" in (args_s + " " + ret_s):
                    kind, label = "abi_change", "4B BLIP"
                elif group == "weather_time_water" and "JOAAT32" in args_s.upper():
                    kind, label = "abi_change", "JOAAT32 HASH"
                elif group == "anim_task" and "JOAAT32" in note_u:
                    kind, label = "abi_change", "JOAAT32 HASH"
                else:
                    kind, label = "live", "DEEP RE"

            rec: dict[str, Any] = {
                "k": kind,
                "l": label,
                "tab": tab,
                "crash": is_crash,
                "noop": is_noop,
            }
            if note_s:
                rec["nt"] = trim_text(str(note_s), 240)
            if args_s and args_s != "void":
                rec["ag"] = trim_text(args_s, 180)
            if ret_s and ret_s != "void":
                rec["rt"] = trim_text(ret_s, 60)
            if entry.get("impl_rva"):
                rec["ir"] = str(entry["impl_rva"])
            out[h] = rec

    # Wave-3/4: Law & Sandbox
    w_law = law_peds_doc.get("wanted_and_law_system", {})
    for e in w_law.get("player_wanted_natives", []):
        register(e, "law-sandbox", "player_wanted")
    law_ns = w_law.get("law_namespace_summary", {})
    for e in law_ns.get("stubbed_natives", []):
        register(e, "law-sandbox", "law")
    for e in law_ns.get("key_natives", []):
        register(e, "law-sandbox", "law")
    for e in law_peds_doc.get("sandbox_natives_audit", {}).get("natives", []):
        register(e, "law-sandbox", "sandbox")

    # Wave-4: Camera, HUD & Streaming
    for e in cam_hud_doc.get("camera", {}).get("natives", []):
        register(e, "cam-hud-streaming", "camera")
    for e in cam_hud_doc.get("hud_and_map", {}).get("natives", []):
        register(e, "cam-hud-streaming", "hud_map")
    for e in cam_hud_doc.get("streaming", {}).get("natives", []):
        register(e, "cam-hud-streaming", "streaming")

    # Wave-4/5: Vehicle Physics & Powertrain
    for e in veh_physics_doc.get("natives", []):
        if e.get("hash") and str(e.get("status", "")).upper() != "REMOVED":
            register(e, "vehicles-powertrain", "vehicle")
    for e in veh_physics_doc.get("all_stubbed_noop_vehicle_natives", []):
        register(
            {
                "name": e.get("name"),
                "hash": e.get("hash"),
                "stub_rva": e.get("stub_rva"),
                "status": "STUBBED_NOOP",
                "notes": "One of only 5 true stubbed no-op VEHICLE:: handlers in 1.0.2.1 (locks/unlocks 0x0AAD44E0 with zero side effects).",
            },
            "vehicles-powertrain",
            "vehicle",
        )

    # Wave-4/5: Inventory, Weapons & Combat
    inv_audit = inv_combat_doc.get("inventory_architecture", {}).get("inventory_natives_audit", {})
    for e in inv_audit.get("stubbed_list", []):
        register(e, "inventory-combat", "inventory")
    for e in inv_audit.get("key_safe_natives", []):
        register(e, "inventory-combat", "inventory")
    gc_warn = inv_audit.get("script_managed_object_natives_warning", {})
    gc_reason = str(gc_warn.get("reason", ""))
    for gc_name in gc_warn.get("affected_natives", []):
        prof_n = profile_by_name.get(str(gc_name))
        if prof_n:
            h_gc = normalize_hex(str(prof_n["hash"]))
            curated.setdefault(h_gc, ("hazard", "SCRIPT GC OBJ*", True, False))
            register(
                {
                    "name": gc_name,
                    "hash": h_gc,
                    "stub_rva": prof_n.get("rva"),
                    "status": "SCRIPT_GC_OBJECT_REQUIRED",
                    "notes": gc_reason,
                },
                "inventory-combat",
                "inventory",
            )
    for e in inv_combat_doc.get("money_wallet_bank_system", {}).get("non_wallet_money_natives_warning", []):
        register(e, "inventory-combat", "money")
    for b in inv_combat_doc.get("combat_and_weapon_toggles", {}).get("player_cheat_bitfield", {}).get("bits", []):
        if b.get("script_native_hash"):
            register(
                {
                    "name": b.get("script_native"),
                    "hash": b.get("script_native_hash"),
                    "stub_rva": b.get("script_native_rva"),
                    "impl_rva": b.get("impl_rva"),
                    "status": "LIVE",
                    "notes": b.get("notes") or f"Persistent bit {b.get('bit')} ({b.get('mask')}) {b.get('name')} in CPlayerInfo+0x10A.",
                },
                "inventory-combat",
                "combat",
            )
    for e in inv_combat_doc.get("combat_and_weapon_toggles", {}).get("weapon_natives", []):
        register(e, "inventory-combat", "weapon")
    for e in inv_combat_doc.get("combat_and_weapon_toggles", {}).get("damage_modifier_architecture", {}).get("natives", []):
        register(e, "inventory-combat", "combat")
    for e in inv_combat_doc.get("combat_and_weapon_toggles", {}).get("ped_combat_component", {}).get("natives", []):
        register(e, "inventory-combat", "combat")

    # Wave-4/5: Weather, Clock & Water
    for e in weather_doc.get("weather_and_wind", {}).get("natives", []):
        register(e, "weather-time-water", "weather_time_water")
    for e in weather_doc.get("clock_and_time", {}).get("natives", []):
        register(e, "weather-time-water", "weather_time_water")
    for e in weather_doc.get("water_and_ocean", {}).get("natives", []):
        register(e, "weather-time-water", "weather_time_water")

    # Wave-4/5: Ped Flags, Anims & Tasks
    for e in ped_flags_doc.get("ped_flags_and_ragdoll_natives", []):
        register(e, "ped-flags-anims", "ped_flags")
    for e in ped_flags_doc.get("anim_and_task_natives", []):
        register(e, "ped-flags-anims", "anim_task")

    # Wave-6: Vehicle Paints, Plates, Lights & Cosmetics
    for cat_key, cat_list in veh_paints_doc.get("natives", {}).items():
        if not isinstance(cat_list, list):
            continue
        for e in cat_list:
            h_raw = str(e.get("hash") or "")
            h_norm = normalize_hex(h_raw) if h_raw and "/" not in h_raw else ""
            register(e, "paints-cosmetics", str(cat_key), force_override=(h_norm in wave6_override_hashes))

    # Wave-6: Ped Spawning, Groups & Population
    for sec_key in ("ped_spawning_and_deletion", "groups_bodyguards_relationships", "world_traffic_and_ped_population"):
        for e in ped_spawning_doc.get(sec_key, {}).get("natives", []):
            h_raw = str(e.get("hash") or "")
            h_norm = normalize_hex(h_raw) if h_raw and "/" not in h_raw else ""
            register(e, "ped-spawning", sec_key, force_override=(h_norm in wave6_override_hashes))

    # Wave-7: Zones, Pathfinding, Script VM & Cutscenes/Audio/Telemetry
    for sec_key in (
        "zones_and_map_areas",
        "pathfinding_and_streets",
        "script_threads_and_vm",
        "cutscenes_audio_telemetry",
    ):
        for e in zones_pathfind_doc.get(sec_key, {}).get("natives", []):
            h_raw = str(e.get("hash") or "")
            h_norm = normalize_hex(h_raw) if h_raw and "/" not in h_raw else ""
            register(e, "zones-pathfind-scripts", sec_key, force_override=(h_norm in wave7_override_hashes))

    return out


def build_ecs_native_map(ecs_re_doc: dict[str, Any] | None) -> dict[str, list[str]]:
    if not ecs_re_doc:
        return {}
    by_hash: dict[str, set[str]] = {}
    for domain_obj in ecs_re_doc.get("domains", {}).values():
        if not isinstance(domain_obj, dict):
            continue
        for tag, comp in domain_obj.get("components", {}).items():
            if not isinstance(comp, dict):
                continue
            comp_tag = str(comp.get("tag") or tag)
            for nat in comp.get("natives", []):
                h_raw = nat.get("hash") if isinstance(nat, dict) else None
                if h_raw:
                    by_hash.setdefault(normalize_hex(str(h_raw)), set()).add(comp_tag)
    for tag, comp in ecs_re_doc.get("polymorphic_components", {}).items():
        if not isinstance(comp, dict):
            continue
        comp_tag = str(comp.get("tag") or tag)
        for nat in comp.get("natives", []):
            h_raw = nat.get("hash") if isinstance(nat, dict) else None
            if h_raw:
                by_hash.setdefault(normalize_hex(str(h_raw)), set()).add(comp_tag)
    return {h: sorted(tags) for h, tags in by_hash.items()}


def build_index_payload(
    natives_doc: dict[str, Any],
    patches_doc: dict[str, Any],
    discoveries_doc: dict[str, Any],
    deep_re_notes: dict[str, dict[str, Any]] | None = None,
    discoveries_pass2_doc: dict[str, Any] | None = None,
    discoveries_pass3_doc: dict[str, Any] | None = None,
    ecs_re_doc: dict[str, Any] | None = None,
) -> dict[str, Any]:
    raw_natives = natives_doc.get("natives", [])
    if not isinstance(raw_natives, list) or not raw_natives:
        raise ValueError("profiles/natives.1.0.2.1.json contains no natives")

    # Index patches by normalized 64-bit hash
    patches_by_hash: dict[str, dict[str, Any]] = {}
    for entry in patches_doc.get("patches", []):
        patches_by_hash[normalize_hex(entry["hash"])] = entry

    baseline_by_hash: dict[str, dict[str, Any]] = {}
    for entry in patches_doc.get("baseline_signature_differs_confirmations", []):
        baseline_by_hash[normalize_hex(entry["hash"])] = entry

    # Index binary-proven unnamed native discoveries (Pass 1 + Pass 2) by normalized 64-bit hash
    proof_channels: list[str] = list(PROOF_CHANNEL_ORDER)
    discoveries_by_hash: dict[str, tuple[int, dict[str, Any]]] = {}
    for entry in discoveries_doc.get("discoveries", []):
        h = normalize_hex(entry["hash"])
        discoveries_by_hash[h] = (1, entry)
        for ch in entry.get("proof_channels", []):
            if ch not in proof_channels:
                proof_channels.append(ch)
    if discoveries_pass2_doc:
        for entry in discoveries_pass2_doc.get("discoveries", []):
            h = normalize_hex(entry["hash"])
            if h in discoveries_by_hash:
                raise ValueError(f"Duplicate discovery hash across Pass 1 and Pass 2: {h}")
            discoveries_by_hash[h] = (2, entry)
            for ch in entry.get("proof_channels", []):
                if ch not in proof_channels:
                    proof_channels.append(ch)
    if discoveries_pass3_doc:
        for entry in discoveries_pass3_doc.get("discoveries", []):
            h = normalize_hex(entry["hash"])
            if h in discoveries_by_hash:
                raise ValueError(
                    f"Duplicate discovery hash across Pass {discoveries_by_hash[h][0]} and Pass 3: {h}"
                )
            discoveries_by_hash[h] = (3, entry)
            for ch in entry.get("proof_channels", []):
                if ch not in proof_channels:
                    proof_channels.append(ch)
    proof_channel_idx = {ch: idx for idx, ch in enumerate(proof_channels)}

    # Index ECS component cross-references for all touching natives
    ecs_by_hash = build_ecs_native_map(ecs_re_doc)
    ecs_tag_set: set[str] = set()
    for tags in ecs_by_hash.values():
        ecs_tag_set.update(tags)
    ecs_tag_list = sorted(ecs_tag_set)
    ecs_tag_idx = {tag: idx for idx, tag in enumerate(ecs_tag_list)}

    # Index shared implementation alias groups by hash
    alias_by_hash: dict[str, dict[str, Any]] = {}
    for group in patches_doc.get("impl_aliases", []):
        impl_va = normalize_hex(group.get("final_impl_va", ""))
        members = group.get("natives", [])
        full_names = [f"{m['namespace']}::{m['name']}" for m in members]
        for m in members:
            h = normalize_hex(m["hash"])
            own = f"{m['namespace']}::{m['name']}"
            peers = [n for n in full_names if n != own]
            alias_by_hash[h] = {"va": impl_va, "peers": peers}

    # Build ordered category table from patches summary + actual patch entries
    category_list: list[str] = list(
        patches_doc.get("summary", {}).get("by_category", {}).keys()
    )
    for entry in patches_doc.get("patches", []):
        for cat in entry.get("categories", []):
            if cat not in category_list:
                category_list.append(cat)
    category_idx = {c: idx for idx, c in enumerate(category_list)}
    severity_idx = {s: idx for idx, s in enumerate(SEVERITY_ORDER)}

    # Collect namespaces in sorted order and compute per-namespace stats
    ns_names = sorted({n["name"].split("::", 1)[0] for n in raw_natives})
    ns_idx = {ns: idx for idx, ns in enumerate(ns_names)}
    ns_stats = [
        {"n": ns, "c": 0, "p": 0, "h": 0, "z": 0, "d": 0}
        for ns in ns_names
    ]

    # Sort natives deterministically by (namespace, symbol, hash)
    def sort_key(item: dict[str, Any]) -> tuple[str, str, str]:
        ns, sym = item["name"].split("::", 1)
        return (ns, sym, normalize_hex(item["hash"]))

    sorted_natives = sorted(raw_natives, key=sort_key)

    official_named = 0
    community_named = 0
    unnamed_hex = 0
    abi_patches = 0
    structural_diffs = 0
    any_upgrades = 0
    crash_hazards = 0
    critical_crash = 0
    high_abi_mismatch = 0
    noops = 0
    discovered_total = 0
    discovered_pass1 = 0
    discovered_pass2 = 0
    discovered_pass3 = 0
    discovered_high = 0
    discovered_medium = 0
    discovered_contradictions = 0
    deep_re_audited = 0
    ecs_linked_natives = 0
    deep_re_map = deep_re_notes or {}

    compact_natives: list[dict[str, Any]] = []

    for item in sorted_natives:
        full_name: str = item["name"]
        if "::" not in full_name:
            raise ValueError(f"Native name missing namespace separator: {full_name}")
        ns, sym = full_name.split("::", 1)
        h_norm = normalize_hex(item["hash"])
        rva_norm = normalize_hex(item["rva"])

        ni = ns_idx[ns]
        ns_stat = ns_stats[ni]
        ns_stat["c"] += 1

        flags = 0
        is_unnamed = bool(UNNAMED_HEX_RE.match(sym))
        if is_unnamed:
            flags |= FLAG_UNNAMED_HEX
            unnamed_hex += 1
        elif not sym.startswith("_"):
            flags |= FLAG_OFFICIAL_NAMED
            official_named += 1
        else:
            community_named += 1

        patch = patches_by_hash.get(h_norm)
        baseline = baseline_by_hash.get(h_norm)
        alias = alias_by_hash.get(h_norm)
        disc_pair = discoveries_by_hash.get(h_norm)
        ecs_tags_for_native = ecs_by_hash.get(h_norm)

        entry_obj: dict[str, Any] = {
            "i": ni,
            "s": sym,
            "h": h_norm,
            "r": rva_norm,
            "f": flags,
        }

        if patch is not None:
            flags |= FLAG_ABI_PATCH
            abi_patches += 1
            ns_stat["p"] += 1

            sev = patch.get("severity", "")
            cats = patch.get("categories", [])
            if sev == "info_any_upgrade":
                any_upgrades += 1
            else:
                structural_diffs += 1

            if "noop_or_const_stub" in cats:
                flags |= FLAG_NOOP_STUB
                noops += 1
                ns_stat["z"] += 1

            if sev == "critical_crash_hazard":
                critical_crash += 1
            elif sev == "high_abi_mismatch":
                high_abi_mismatch += 1

            if sev == "critical_crash_hazard" or (set(cats) & CRASH_HAZARD_CATEGORIES):
                flags |= FLAG_CRASH_HAZARD
                crash_hazards += 1
                ns_stat["h"] += 1

            patch_compact: dict[str, Any] = {
                "sv": severity_idx.get(sev, -1),
                "ct": [category_idx[c] for c in cats],
            }
            if patch.get("upstream_sig"):
                patch_compact["us"] = patch["upstream_sig"]
            if patch.get("verified_x64_sig"):
                patch_compact["xs"] = patch["verified_x64_sig"]
            if patch.get("impl_va"):
                patch_compact["va"] = normalize_hex(patch["impl_va"])
            if patch.get("upstream_confidence"):
                patch_compact["uc"] = patch["upstream_confidence"]
            if patch.get("note"):
                patch_compact["nt"] = patch["note"]
            entry_obj["p"] = patch_compact
        elif baseline is not None:
            flags |= FLAG_BASELINE_CONF
            patch_compact = {
                "sv": -1,
                "ct": [],
            }
            if baseline.get("upstream_sig"):
                patch_compact["us"] = baseline["upstream_sig"]
            if baseline.get("verified_x64_sig"):
                patch_compact["xs"] = baseline["verified_x64_sig"]
            if baseline.get("impl_va"):
                patch_compact["va"] = normalize_hex(baseline["impl_va"])
            if baseline.get("upstream_confidence"):
                patch_compact["uc"] = baseline["upstream_confidence"]
            if baseline.get("note"):
                patch_compact["nt"] = baseline["note"]
            entry_obj["p"] = patch_compact

        if alias is not None:
            flags |= FLAG_IMPL_ALIAS
            entry_obj["a"] = alias

        if disc_pair is not None:
            disc_pass, disc = disc_pair
            flags |= FLAG_NEWLY_DISCOVERED
            discovered_total += 1
            if disc_pass == 3:
                discovered_pass3 += 1
            elif disc_pass == 2:
                discovered_pass2 += 1
            else:
                discovered_pass1 += 1
            ns_stat["d"] += 1
            conf = str(disc.get("confidence", "MEDIUM")).upper()
            if conf == "HIGH":
                discovered_high += 1
            else:
                discovered_medium += 1

            ver_status = disc.get("verification_status", "binary_confirmed")
            is_contradict = ver_status != "binary_confirmed"
            if is_contradict:
                discovered_contradictions += 1

            proposed = disc.get("proposed_name") or full_name
            disc_compact: dict[str, Any] = {
                "p": proposed,
                "c": conf,
                "v": "contradicts" if is_contradict else "confirmed",
                "ps": disc_pass,
                "ch": [proof_channel_idx[ch] for ch in disc.get("proof_channels", [])],
            }
            if disc.get("original_handlers_name"):
                disc_compact["on"] = disc["original_handlers_name"]
            prior_name = disc.get("prior_vi_name")
            if prior_name and prior_name != proposed:
                disc_compact["pn"] = prior_name
            if disc.get("abi_sig"):
                disc_compact["as"] = disc["abi_sig"]
            if disc.get("impl_rva"):
                disc_compact["ir"] = normalize_hex(disc["impl_rva"])

            ev_strings = []
            seen_ev: set[str] = set()
            for s in disc.get("evidence_strings", []):
                if isinstance(s, str) and s and s not in seen_ev:
                    seen_ev.add(s)
                    ev_strings.append(trim_text(s, 110))
                if len(ev_strings) >= 6:
                    break
            if ev_strings:
                disc_compact["ev"] = ev_strings

            ecs_tags = sorted({t for t in disc.get("ecs_components", []) if isinstance(t, str) and t})
            if ecs_tags:
                disc_compact["ec"] = ecs_tags

            if disc.get("notes"):
                disc_compact["nt"] = trim_text(str(disc["notes"]), 240)

            entry_obj["d"] = disc_compact

        deep_note = deep_re_map.get(h_norm)
        if deep_note is not None:
            flags |= FLAG_DEEP_RE_NOTE
            deep_re_audited += 1
            if deep_note.get("crash") and not (flags & FLAG_CRASH_HAZARD):
                flags |= FLAG_CRASH_HAZARD
                crash_hazards += 1
                ns_stat["h"] += 1
            if deep_note.get("noop") and not (flags & FLAG_NOOP_STUB):
                flags |= FLAG_NOOP_STUB
                noops += 1
                ns_stat["z"] += 1
            w_compact: dict[str, Any] = {
                "k": deep_note["k"],
                "l": deep_note["l"],
                "tab": deep_note["tab"],
            }
            if deep_note.get("nt"):
                w_compact["nt"] = deep_note["nt"]
            if deep_note.get("ag"):
                w_compact["ag"] = deep_note["ag"]
            if deep_note.get("rt"):
                w_compact["rt"] = deep_note["rt"]
            if deep_note.get("ir"):
                w_compact["ir"] = deep_note["ir"]
            entry_obj["w"] = w_compact

        if ecs_tags_for_native:
            flags |= FLAG_ECS_TOUCH
            ecs_linked_natives += 1
            entry_obj["ec"] = [ecs_tag_idx[t] for t in ecs_tags_for_native]

        entry_obj["f"] = flags
        compact_natives.append(entry_obj)

    if discovered_total != len(discoveries_by_hash):
        raise ValueError(
            f"Discovery merge mismatch: matched {discovered_total} of {len(discoveries_by_hash)}"
        )

    summary = patches_doc.get("summary", {})
    binary_info = patches_doc.get("binary", {})

    return {
        "schema": "vise.docs_site_index.v2",
        "build": natives_doc.get("build", "1.0.2.1"),
        "binary": binary_info.get("name", "game_scarlett_master.exe"),
        "image_base": normalize_hex(binary_info.get("image_base", "0x140000000")),
        "stats": {
            "total": len(compact_natives),
            "namespaces": len(ns_stats),
            "official_named": official_named,
            "community_named": community_named,
            "unnamed_hex": unnamed_hex,
            "abi_patches": abi_patches,
            "structural_diffs": structural_diffs,
            "any_upgrades": any_upgrades,
            "crash_hazards": crash_hazards,
            "critical_crash": critical_crash,
            "high_abi_mismatch": high_abi_mismatch,
            "noops": noops,
            "impl_alias_groups": summary.get("impl_alias_groups", 0),
            "impl_alias_natives": summary.get("impl_alias_natives", 0),
            "signature_differs_resolved": summary.get("upstream_signature_differs_resolved", 0),
            "baseline_confirmations": summary.get("baseline_signature_differs_confirmations", 0),
            "discovered_total": discovered_total,
            "discovered_pass1": discovered_pass1,
            "discovered_pass2": discovered_pass2,
            "discovered_pass3": discovered_pass3,
            "discovered_high": discovered_high,
            "discovered_medium": discovered_medium,
            "discovered_contradictions": discovered_contradictions,
            "deep_re_audited": deep_re_audited,
            "ecs_linked_natives": ecs_linked_natives,
        },
        "severities": SEVERITY_ORDER,
        "categories": category_list,
        "proof_channels": proof_channels,
        "ecs_tags": ecs_tag_list,
        "namespaces": ns_stats,
        "natives": compact_natives,
    }


def parse_weapons_from_trainer_cpp(src_text: str) -> tuple[list[dict[str, Any]], list[dict[str, Any]]]:
    match = re.search(r"kWeaponCatalog\s*=\s*\{\{(.*?)\}\};", src_text, re.S)
    if not match:
        raise ValueError("Could not locate kWeaponCatalog in plugins/vise-menu/src/trainer.cpp")

    raw_rows = re.findall(
        r"\{(0x[0-9A-Fa-f]+)u?,\s*\"([^\"]+)\",\s*\"([^\"]+)\",\s*(\d+)u?\}",
        match.group(1),
    )
    if not raw_rows:
        raise ValueError("Parsed 0 weapons from kWeaponCatalog")

    cat_map: dict[str, tuple[int, str, str]] = {}
    categories: list[dict[str, Any]] = []
    for idx, (raw_id, short_id, label) in enumerate(WEAPON_CATEGORIES_ORDERED):
        cat_map[raw_id] = (idx, short_id, label)
        categories.append({"id": short_id, "label": label, "count": 0})

    items: list[dict[str, Any]] = []
    for raw_key, display_name, raw_cat, ammo_str in raw_rows:
        if raw_cat not in cat_map:
            short_id = raw_cat.replace("weap_cat_", "")
            label = short_id.replace("_", " ").title()
            idx = len(categories)
            cat_map[raw_cat] = (idx, short_id, label)
            categories.append({"id": short_id, "label": label, "count": 0})
        ci = cat_map[raw_cat][0]
        categories[ci]["count"] += 1
        items.append({
            "k": normalize_hex(raw_key),
            "n": display_name,
            "c": ci,
            "a": int(ammo_str),
        })

    return categories, items


def parse_landmarks_from_hpp(src_text: str) -> list[dict[str, Any]]:
    match = re.search(r"kTeleportPresets\s*=\s*\{\{(.*?)\}\};", src_text, re.S)
    if not match:
        raise ValueError("Could not locate kTeleportPresets in plugins/vise-menu/src/leonida_landmarks.hpp")

    pattern = re.compile(
        r"\{\s*\"([^\"]+)\",\s*\"([^\"]+)\",\s*\"([^\"]+)\",\s*\"([^\"]+)\","
        r"\s*([-0-9.]+)f?,\s*([-0-9.]+)f?,\s*([-0-9.]+)f?,\s*([-0-9.]+)f?,\s*(true|false)\s*\}",
        re.S,
    )
    rows = pattern.findall(match.group(1))
    if not rows:
        raise ValueError("Parsed 0 landmarks from kTeleportPresets")

    landmarks: list[dict[str, Any]] = []
    for name, desc, tag, section, x_s, y_s, z_s, _hdg_s, need_g in rows:
        landmarks.append({
            "n": name,
            "desc": desc,
            "tag": tag,
            "r": section,
            "x": round(float(x_s), 3),
            "y": round(float(y_s), 3),
            "z": round(float(z_s), 2),
            "g": 1 if need_g == "true" else 0,
        })
    return landmarks


def build_assets_payload(
    assets_re_doc: dict[str, Any],
    trainer_cpp_text: str,
    landmarks_hpp_text: str,
) -> dict[str, Any]:
    raw_vehicles = assets_re_doc.get("vehicles", {}).get("catalog", [])
    if not isinstance(raw_vehicles, list) or not raw_vehicles:
        raise ValueError("scarlett-1.0.2.1-assets.json contains no vehicles")

    veh_cat_order: dict[str, int] = {}
    veh_categories: list[dict[str, Any]] = []
    for idx, (cid, label) in enumerate(VEHICLE_CATEGORIES_ORDERED):
        veh_cat_order[cid] = idx
        veh_categories.append({"id": cid, "label": label, "count": 0})

    veh_items: list[dict[str, Any]] = []
    binary_verified_count = 0

    for v in raw_vehicles:
        cid = str(v.get("category", "utility"))
        if cid not in veh_cat_order:
            veh_cat_order[cid] = len(veh_categories)
            veh_categories.append({"id": cid, "label": cid.replace("_", " ").title(), "count": 0})
        ci = veh_cat_order[cid]
        veh_categories[ci]["count"] += 1
        is_ver = bool(v.get("binary_verified", False))
        if is_ver:
            binary_verified_count += 1
        veh_items.append({
            "m": str(v["model"]),
            "d": str(v.get("display_name") or v["model"]),
            "c": ci,
            "h": normalize_hex(str(v["mm3_lo64"])),
            "j": normalize_hex(str(v.get("joaat32", "0x00000000"))),
            "v": 1 if is_ver else 0,
        })

    veh_items.sort(key=lambda x: (x["c"], x["d"].lower(), x["m"].lower()))

    weapon_categories, weapon_items = parse_weapons_from_trainer_cpp(trainer_cpp_text)
    landmarks = parse_landmarks_from_hpp(landmarks_hpp_text)

    # Extract playable map XY clamp bounds
    world_bounds_list = assets_re_doc.get("leonida_map_coordinates", {}).get("world_bounds", [])
    playable_bounds = None
    for wb in world_bounds_list:
        if "Playable" in str(wb.get("name", "")):
            playable_bounds = wb
            break
    if playable_bounds is None and world_bounds_list:
        playable_bounds = world_bounds_list[0]

    min_xy = playable_bounds.get("min", [-10156.0, -8574.0]) if playable_bounds else [-10156.0, -8574.0]
    max_xy = playable_bounds.get("max", [4712.0, 10742.0]) if playable_bounds else [4712.0, 10742.0]
    bounds_obj = {
        "min_x": float(min_xy[0]),
        "max_x": float(max_xy[0]),
        "min_y": float(min_xy[1]),
        "max_y": float(max_xy[1]),
        "span_x": round(float(max_xy[0]) - float(min_xy[0]), 1),
        "span_y": round(float(max_xy[1]) - float(min_xy[1]), 1),
        "code_ref_va": normalize_hex(str(playable_bounds.get("code_ref_va", "0x142949508"))) if playable_bounds else "0x142949508",
    }

    region_counts: dict[str, int] = {}
    for lm in landmarks:
        region_counts[lm["r"]] = region_counts.get(lm["r"], 0) + 1
    regions = [
        {"id": rid, "label": label, "count": region_counts.get(rid, 0)}
        for rid, label in MAP_REGIONS_ORDERED
    ]

    return {
        "schema": "vise.docs_site_assets.v1",
        "build": assets_re_doc.get("build", "1.0.2.1"),
        "binary": assets_re_doc.get("binary", {}).get("filename", "game_scarlett_master.exe"),
        "stats": {
            "vehicles": len(veh_items),
            "vehicles_binary_verified": binary_verified_count,
            "vehicle_categories": len(veh_categories),
            "weapons": len(weapon_items),
            "weapon_categories": len(weapon_categories),
            "landmarks": len(landmarks),
        },
        "vehicles": {
            "categories": veh_categories,
            "items": veh_items,
        },
        "weapons": {
            "categories": weapon_categories,
            "items": weapon_items,
        },
        "map": {
            "bounds": bounds_obj,
            "regions": regions,
            "landmarks": landmarks,
        },
    }


def compact_ecs_fields(raw_fields: list[dict[str, Any]], max_fields: int = 32) -> list[list[Any]]:
    sorted_fields = sorted(
        raw_fields,
        key=lambda f: (-int(f.get("native_count", 0)), int(f.get("offset_dec", 0)), str(f.get("path", ""))),
    )
    out: list[list[Any]] = []
    for fld in sorted_fields[:max_fields]:
        sample_natives = [str(n) for n in fld.get("natives", [])[:3]]
        out.append([
            str(fld.get("path", fld.get("offset", ""))),
            str(fld.get("type", "")),
            str(fld.get("access", "")),
            int(fld.get("native_count", 0)),
            str(fld.get("bitmask", "")),
            sample_natives,
        ])
    return out


def build_ecs_payload(ecs_re_doc: dict[str, Any]) -> dict[str, Any]:
    domains_raw = ecs_re_doc.get("domains", {})
    poly_raw = ecs_re_doc.get("polymorphic_components", {})
    summary_raw = ecs_re_doc.get("summary", {})
    arch_raw = ecs_re_doc.get("architecture", {})

    domain_order = ["CVehicleECS", "CPedECS", "CObjectECS", "GlobalECS"]
    domain_idx = {d: idx for idx, d in enumerate(domain_order)}

    domains_meta: list[dict[str, Any]] = []
    components: list[dict[str, Any]] = []

    for dname in ("CVehicleECS", "CPedECS", "CObjectECS"):
        dobj = domains_raw.get(dname, {})
        comps = dobj.get("components", {})
        domains_meta.append({
            "name": dname,
            "domain_id": dobj.get("domain_id"),
            "resolver_rva": normalize_hex(str(dobj.get("resolver_rva", "0x0"))),
            "rtti_hash": normalize_hex(str(dobj.get("rtti_hash", "0x0"))),
            "pools_rva": normalize_hex(str(dobj.get("pools_rva", "0x0"))),
            "index_table_rva": normalize_hex(str(dobj.get("index_table_rva", "0x0"))),
            "domain_tag": normalize_hex(str(dobj.get("domain_tag", "0x0"))),
            "count": len(comps),
        })

        sorted_comps = sorted(
            comps.values(),
            key=lambda c: (int(c.get("component_id", 0)), str(c.get("tag", ""))),
        )
        for c in sorted_comps:
            comp_obj: dict[str, Any] = {
                "t": str(c["tag"]),
                "d": domain_idx[dname],
                "id": int(c.get("component_id", 0)),
                "hx": normalize_hex(str(c.get("component_id_hex", "0x00"))),
                "po": str(c.get("pool_table_offset", "0x0")),
                "g": [normalize_hex(r) for r in c.get("getter_rvas", [])],
                "nc": int(c.get("native_count", 0)),
                "fc": int(c.get("observed_field_count", 0)),
            }
            if c.get("known_name"):
                comp_obj["kn"] = str(c["known_name"])
            if c.get("notes"):
                comp_obj["nt"] = str(c["notes"])
            if c.get("visitor_dispatcher_rvas"):
                comp_obj["v"] = [normalize_hex(r) for r in c["visitor_dispatcher_rvas"]]
            if c.get("pool_index_getter_rvas"):
                comp_obj["pi"] = [normalize_hex(r) for r in c["pool_index_getter_rvas"]]
            if c.get("backing_pool_rvas"):
                comp_obj["bp"] = [normalize_hex(r) for r in c["backing_pool_rvas"]]
            if c.get("namespaces"):
                comp_obj["ns"] = c["namespaces"]

            native_names = sorted({str(n["name"]) for n in c.get("natives", []) if n.get("name")})
            if native_names:
                comp_obj["nv"] = native_names

            fields = compact_ecs_fields(c.get("observed_fields", []), max_fields=24)
            if fields:
                comp_obj["f"] = fields

            components.append(comp_obj)

    poly_reg = arch_raw.get("polymorphic_domain_registry", {})
    domains_meta.append({
        "name": "GlobalECS",
        "domain_id": None,
        "resolver_rva": normalize_hex(str(poly_reg.get("base_rva", "0x0ABBF3B0"))),
        "rtti_hash": "POLYMORPHIC",
        "pools_rva": normalize_hex(str(poly_reg.get("base_rva", "0x0ABBF3B0"))),
        "index_table_rva": str(poly_reg.get("descriptor_stride", "0x238")),
        "domain_tag": "0x38..+0x237",
        "count": len(poly_raw),
    })

    sorted_poly = sorted(
        poly_raw.values(),
        key=lambda c: (int(c.get("global_component_id", 0)), str(c.get("tag", ""))),
    )
    for c in sorted_poly:
        comp_obj = {
            "t": str(c["tag"]),
            "d": domain_idx["GlobalECS"],
            "id": int(c.get("global_component_id", 0)),
            "hx": normalize_hex(str(c.get("global_component_id_hex", "0x00"))),
            "po": str(c.get("domain_desc_map_offset", "0x38")),
            "g": [normalize_hex(r) for r in c.get("getter_rvas", [])],
            "nc": int(c.get("native_count", 0)),
            "fc": int(c.get("observed_field_count", 0)),
        }
        if c.get("known_name"):
            comp_obj["kn"] = str(c["known_name"])
        if c.get("notes"):
            comp_obj["nt"] = str(c["notes"])
        if c.get("dispatcher_rvas"):
            comp_obj["v"] = [normalize_hex(r) for r in c["dispatcher_rvas"]]
        if c.get("namespaces"):
            comp_obj["ns"] = c["namespaces"]

        native_names = sorted({str(n["name"]) for n in c.get("natives", []) if n.get("name")})
        if native_names:
            comp_obj["nv"] = native_names

        fields = compact_ecs_fields(c.get("observed_fields", []), max_fields=24)
        if fields:
            comp_obj["f"] = fields

        components.append(comp_obj)

    named_count = sum(1 for c in components if c.get("kn"))
    with_fields_count = sum(1 for c in components if c.get("fc", 0) > 0)

    return {
        "schema": "vise.docs_site_ecs.v1",
        "build": ecs_re_doc.get("build", "1.0.2.1"),
        "binary": ecs_re_doc.get("binary", "game_scarlett_master.exe"),
        "image_base": normalize_hex(str(ecs_re_doc.get("image_base", "0x140000000"))),
        "architecture": {
            "entity_handle_offset": arch_raw.get("entity_handle_offset", "0x9C"),
            "slot_mask": arch_raw.get("entity_handle_bits", {}).get("slot_index", {}).get("mask", "0x0001FFFF"),
            "domain_mask": arch_raw.get("entity_handle_bits", {}).get("domain_id", {}).get("mask", "0x003E0000"),
            "unattached_sentinel": arch_raw.get("unattached_component_sentinel", "0xFFFF"),
            "unsupported_sentinel": arch_raw.get("unsupported_domain_map_sentinel", "0xFF"),
            "registry_base_rva": normalize_hex(str(poly_reg.get("base_rva", "0x0ABBF3B0"))),
            "descriptor_stride": str(poly_reg.get("descriptor_stride", "0x238")),
        },
        "summary": {
            "total_components": len(components),
            "fixed_domain_unique": int(summary_raw.get("fixed_domain_unique_components", 0)),
            "global_polymorphic_unique": int(summary_raw.get("polymorphic_unique_global_ids", 0)),
            "natives_touching_ecs": int(summary_raw.get("natives_touching_ecs", 0)),
            "fixed_getter_rvas": int(summary_raw.get("fixed_domain_total_getter_rvas", 0)),
            "polymorphic_rvas": int(summary_raw.get("polymorphic_total_rvas", 0)),
            "observed_struct_fields": int(summary_raw.get("total_observed_struct_fields", 0)),
            "named_components": named_count,
            "with_fields": with_fields_count,
        },
        "domains": domains_meta,
        "components": components,
    }


def _format_native_args(raw_args: Any) -> str:
    if not raw_args:
        return "void"
    if isinstance(raw_args, str):
        return raw_args.strip() or "void"
    parts: list[str] = []
    for item in raw_args:
        if isinstance(item, str):
            parts.append(item)
        elif isinstance(item, dict):
            off = item.get("offset", "")
            ty = item.get("type", "")
            nm = item.get("name", "")
            seg = f"{off} {ty} {nm}".strip()
            parts.append(seg)
    return ", ".join(parts) if parts else "void"


def _compact_wave2_native(
    entry: dict[str, Any],
    group: str,
    status_override: str | None = None,
) -> dict[str, Any]:
    raw_status = status_override or entry.get("status") or entry.get("layer") or "live"
    status_str = str(raw_status)
    ret_str = str(entry.get("return_type") or entry.get("return") or entry.get("ret") or "")

    args_text = ""
    if "script_cells" in entry:
        args_text = _format_native_args(entry.get("script_cells"))
    elif "arg_cells" in entry:
        args_text = _format_native_args(entry.get("arg_cells"))
    elif "args" in entry:
        args_text = _format_native_args(entry.get("args"))
    elif "abi" in entry and entry.get("abi"):
        abi_raw = str(entry["abi"])
        args_text = abi_raw
        if not ret_str and "(" in abi_raw:
            ret_str = abi_raw.split("(", 1)[0].strip()
    elif "cells" in entry:
        args_text = f"{entry['cells']} cells"
    if not ret_str:
        ret_str = "void"

    notes_parts = []
    for key in ("gta5_to_gta6_diff", "breaking_change", "abi_notes", "notes", "proof", "behavior", "clamp_range"):
        val = entry.get(key)
        if val and str(val).strip():
            sval = str(val).strip()
            if sval not in notes_parts:
                notes_parts.append(sval)
    if entry.get("unread_padding_slots"):
        pad_str = "UNREAD PADDING: " + ", ".join(str(x) for x in entry["unread_padding_slots"])
        notes_parts.insert(0, pad_str)
    notes = " · ".join(notes_parts[:2]) if notes_parts else ""
    thread_safety = entry.get("thread_safety") or ""
    raw_unit = str(entry.get("angle_or_fov_unit") or entry.get("unit") or "").strip()
    unit_str = "" if raw_unit in ("", "—", "-") else raw_unit

    # Detect ABI warning badge category
    warn = ""
    st_upper = status_str.upper()
    notes_upper = f"{notes} {thread_safety}".upper()
    args_upper = args_text.upper()
    if (
        "DEAD" in st_upper
        or "NOOP" in st_upper
        or "STUBBED" in st_upper
        or "ORPHAN" in st_upper
        or "INLINE NO-OP" in notes_upper
    ):
        if "VEHICLE_NOOP" in st_upper:
            warn = "abi_note"
        else:
            warn = "dead_stub"
    elif (
        "EVENT_0X24A" in st_upper
        or "MISNAMED" in st_upper
        or "HAZARD LIGHTS" in st_upper
        or "ACTIVE_BEHAVIOR_CHANGED" in st_upper
        or "CONTRADICTS UPSTREAM" in notes_upper
        or "CRITICAL ANOMALY" in notes_upper
    ):
        warn = "misnamed_or_event"
    elif (
        "CRASH TRAP" in st_upper
        or "LIVE_TRAP" in st_upper
        or "UNREAD" in notes_upper
        or "NEVER -1" in args_upper
        or "VMOVUPS" in notes_upper
        or "VMOVAPS" in notes_upper
        or "ALIGN16" in st_upper
        or "UNPACKED" in args_upper
        or "SKIPPED_CELL" in st_upper
        or "SKIPPED" in notes_upper
        or "NOT PLAYERINDEX" in args_upper
        or "OVERFLOW" in notes_upper
        or "SCRIPT_GC_OBJECT" in st_upper
        or "CRITICAL TRAP" in notes_upper
        or "CRITICAL PACKED-STRUCT" in notes_upper
        or "GUID*" in args_upper
        or "WITHOUT NULL-CHECKING" in notes_upper
        or "NON-NULL PTR" in args_upper
    ):
        warn = "crash_trap"
    elif "NOT RENDER-THREAD SAFE" in notes_upper or "REQUIRES_SCRTHREAD" in st_upper or "CRASHES OUTSIDE SCRIPT THREAD" in notes_upper:
        warn = "thread_trap"
    elif (
        "CHANGED_FROM_GTAV" in st_upper
        or "BREAKING" in notes_upper
        or "ABI BREAK" in notes_upper
        or "64-BIT" in notes_upper
        or "MM3-64" in notes_upper
        or "MM3-64" in args_upper
        or "NEW TRAILING BOOL" in notes_upper
        or "NOT STRING" in args_upper
        or "NOT CONST CHAR" in notes_upper
        or "INCOMING DAMAGE" in notes_upper
        or "BREAKING" in st_upper
        or "MODEL-RESTRICTED" in st_upper
        or "SIREN MODE 4" in st_upper
        or "REDUCTION ONLY" in notes_upper
    ):
        warn = "abi_note"

    impl_raw = str(entry.get("impl_rva") or "0x0")
    impl_str = impl_raw if ("->" in impl_raw or ".." in impl_raw) else normalize_hex(impl_raw)
    stub_raw = str(entry.get("stub_rva") or "0x0")
    stub_str = stub_raw if ".." in stub_raw else normalize_hex(stub_raw)
    hash_raw = str(entry.get("hash") or "")
    if not hash_raw:
        hash_str = "REMOVED"
    elif "/" in hash_raw:
        hash_str = " / ".join(normalize_hex(p) for p in hash_raw.split("/") if p.strip())
    else:
        hash_str = normalize_hex(hash_raw)

    obj: dict[str, Any] = {
        "n": str(entry["name"]),
        "h": hash_str,
        "sr": stub_str,
        "ir": impl_str,
        "g": group,
        "st": status_str,
        "rt": ret_str,
    }
    if args_text:
        obj["ag"] = trim_text(args_text, 200)
    if notes:
        obj["nt"] = trim_text(str(notes), 240)
    if thread_safety:
        obj["ts"] = trim_text(str(thread_safety), 160)
    if unit_str:
        obj["u"] = unit_str
    if warn:
        obj["w"] = warn
    return obj


def build_world_systems_payload(
    natives_doc: dict[str, Any],
    player_mods_doc: dict[str, Any],
    explosions_radio_doc: dict[str, Any],
    interiors_props_doc: dict[str, Any],
    law_peds_doc: dict[str, Any],
    cam_hud_doc: dict[str, Any],
    veh_physics_doc: dict[str, Any],
    inv_combat_doc: dict[str, Any],
    weather_doc: dict[str, Any],
    ped_flags_doc: dict[str, Any],
    veh_paints_doc: dict[str, Any],
    ped_spawning_doc: dict[str, Any],
    zones_pathfind_doc: dict[str, Any],
) -> dict[str, Any]:
    profile_by_name: dict[str, dict[str, Any]] = {
        str(n["name"]): n for n in natives_doc.get("natives", []) if n.get("name") and n.get("hash")
    }
    # --- 1. Explosions, Radio & Weapon Enums ---
    exp_raw = explosions_radio_doc.get("explosions", {})
    exp_tags = [
        {
            "id": int(t["id"]),
            "n": t.get("name"),
            "st": str(t.get("status", "BINARY_HASH_ONLY")),
            "hl": normalize_hex(str(t["joaat32_lower"])),
            "hc": normalize_hex(str(t["joaat32_case_sensitive"])),
            "er": normalize_hex(str(t.get("par_enum_entry_rva", "0x0"))),
        }
        for t in sorted(exp_raw.get("tags", []), key=lambda x: int(x["id"]))
    ]
    exp_natives = [_compact_wave2_native(n, "explosion") for n in exp_raw.get("natives", [])]

    radio_raw = explosions_radio_doc.get("radio", {})
    genre_raw = radio_raw.get("radio_genre_enum", {})
    radio_genres = [
        {
            "i": int(g["index"]),
            "n": g.get("name"),
            "st": str(g.get("status", "BINARY_HASH_ONLY")),
            "hl": normalize_hex(str(g["joaat32_lower"])),
            "hc": normalize_hex(str(g["joaat32_case_sensitive"])),
        }
        for g in sorted(genre_raw.get("entries", []), key=lambda x: int(x["index"]))
    ]
    radio_stations = [
        {
            "n": str(s["name"]),
            "h": str(s["joaat32_lower"]),
            "pf": trim_text(str(s.get("proof", "")), 240),
        }
        for s in radio_raw.get("binary_verified_station_identifiers", [])
    ]
    radio_natives = [_compact_wave2_native(n, "radio") for n in radio_raw.get("natives", [])]

    weap_raw = explosions_radio_doc.get("weapons_and_ammo", {})
    weap_enums_raw = weap_raw.get("enums", {})
    weap_enums: dict[str, dict[str, Any]] = {}
    for enum_key in ("eWeaponAttachPoint", "eDamageType", "eFireType"):
        ed = weap_enums_raw.get(enum_key, {})
        entries = [
            {
                "i": int(e["index"]),
                "v": int(e["value"]),
                "n": e.get("name"),
                "st": str(e.get("status", "BINARY_HASH_ONLY")),
                "hc": normalize_hex(str(e["joaat32_case_sensitive"])),
            }
            for e in sorted(ed.get("entries", []), key=lambda x: int(x["index"]))
        ]
        weap_enums[enum_key] = {
            "count": len(entries),
            "rva": normalize_hex(str(ed.get("values_table_rva", "0x0"))),
            "entries": entries,
        }

    weap_verified_hashes = [
        {
            "n": str(w["name"]),
            "h": normalize_hex(str(w["joaat32_lower"])),
            "cnt": int(w.get("text_imm_count", 0)),
            "fn": normalize_hex(str(w.get("example_fn_rva", "0x0"))),
        }
        for w in weap_raw.get("binary_verified_weapon_hashes", [])
    ]
    weap_verified_groups = [
        {
            "n": str(w["name"]),
            "h": normalize_hex(str(w["joaat32_lower"])),
            "sw": w.get("switch_index_0x0049F170"),
            "cnt": int(w.get("text_imm_count", 0)),
        }
        for w in weap_raw.get("binary_verified_weapon_groups", [])
    ]
    weap_natives = [_compact_wave2_native(n, "weapon") for n in weap_raw.get("natives", [])]

    # --- 2. Player Swap (Jason <-> Lucia), PersChar & Vehicle Mods ---
    ps_raw = player_mods_doc.get("player_swap_and_perschar", {})
    protagonists = [
        {
            "n": str(p["name"]),
            "sn": str(p["short_name"]),
            "ph": normalize_hex(str(p["perschar_hash"])),
            "sj": normalize_hex(str(p["short_name_joaat32"])),
            "slot": normalize_hex(str(p["story_slot_id"])),
            "sh": normalize_hex(str(p["secondary_hash"])),
            "m64": normalize_hex(str(p["mm3_lo64"])),
            "pf": [normalize_hex(x) for x in p.get("binary_proof", [])],
        }
        for p in ps_raw.get("protagonists", [])
    ]

    player_traps: list[dict[str, Any]] = [
        {
            "sev": "dead_stub",
            "title": "PLAYER::SET_PLAYER_MODEL — Dead Write-Only Queue",
            "native": "PLAYER::SET_PLAYER_MODEL",
            "hash": "0x895CEAF912BFC7FF",
            "detail": (
                "Enqueues into a write-only buffer that is NEVER drained in 1.0.2.1; "
                "does NOT swap the player ped. Use PLAYER::_CHANGE_PLAYER_TO_PED or "
                "PLAYER::_CHANGE_PLAYER_PERSCHAR_ASYNC instead."
            ),
        },
    ]
    for corr in ps_raw.get("critical_corrections", []):
        nat = str(corr["native"])
        finding = str(corr["finding"])
        sev = "crash_trap" if "CRASH" in finding.upper() else (
            "misnamed_or_event" if "DOES NOT INVOKE" in finding.upper() else "abi_note"
        )
        player_traps.append({
            "sev": sev,
            "title": nat,
            "native": nat,
            "hash": normalize_hex(str(corr["hash"])),
            "detail": trim_text(finding, 320),
        })

    player_natives = [_compact_wave2_native(n, "player_swap") for n in ps_raw.get("player_natives", [])]
    perschar_natives = [_compact_wave2_native(n, "perschar") for n in ps_raw.get("perschar_natives", [])]

    vm_raw = player_mods_doc.get("vehicle_mod_system", {})
    mod_slots = [
        {
            "h": normalize_hex(str(s["hash"])),
            "n": s.get("name"),
            "cr": 1 if s.get("cracked") else 0,
            "rl": str(s.get("role", "")) if s.get("role") else "",
            "pf": [str(x) for x in s.get("proof", [])[:4]],
        }
        for s in vm_raw.get("binary_verified_mod_slots_and_categories", [])
    ]
    mod_parts = [
        {
            "h": normalize_hex(str(p["hash"])),
            "n": p.get("name"),
            "sl": p.get("slot") or "",
            "cr": 1 if p.get("cracked") else 0,
            "ti": p.get("tier"),
            "fm": str(p.get("flag_mask", "")) if p.get("flag_mask") else "",
            "pf": [str(x) for x in p.get("proof", [])[:4]],
        }
        for p in vm_raw.get("binary_verified_mod_parts", [])
    ]
    mod_natives = [_compact_wave2_native(n, "vehicle_mod") for n in vm_raw.get("mod_natives", [])]

    ped_raw = player_mods_doc.get("ped_model_discovery_and_enumeration", {})
    ped_models = [
        {
            "lb": str(m.get("label", "")),
            "n": str(m["name"]),
            "m64": normalize_hex(str(m["mm3_lo64"])),
            "rl": str(m.get("role", "")),
            "pf": trim_text(str(m.get("proof", "")), 180),
        }
        for m in ped_raw.get("binary_verified_ped_models", [])
    ]

    # --- 3. Timecycles, AnimPostFX, Interiors/IPLs & Props/PropSets ---
    bin_hashes = interiors_props_doc.get("binary", {}).get("hash_functions", {})
    hash_rules = [
        {
            "alg": "MM3-64",
            "bits": 64,
            "rva": normalize_hex(str(bin_hashes.get("mm3_64", {}).get("rva", "0x04F66DE0"))),
            "disp": normalize_hex(str(bin_hashes.get("mm3_64", {}).get("dispatcher_rva", "0x04F66800"))),
            "formula": str(bin_hashes.get("mm3_64", {}).get("formula", "")),
            "used_for": [str(u) for u in bin_hashes.get("mm3_64", {}).get("used_for", [])],
        },
        {
            "alg": "JOAAT32",
            "bits": 32,
            "rva": normalize_hex(str(bin_hashes.get("joaat32", {}).get("rva", "0x04FC21D0"))),
            "disp": normalize_hex(str(bin_hashes.get("joaat32", {}).get("dispatcher_rva", "0x04FC2180"))),
            "formula": "Jenkins one-at-a-time 32-bit lowercase hash",
            "used_for": [str(u) for u in bin_hashes.get("joaat32", {}).get("used_for", [])],
        },
    ]

    tc_raw = interiors_props_doc.get("timecycles_and_postfx", {})
    timecycles = [
        {
            "h": normalize_hex(str(t["joaat32"])),
            "n": t.get("resolved_name"),
            "rc": int(t.get("ref_count", 0)),
            "rl": trim_text(str(t.get("binary_role", "")), 200),
            "xr": [f"{x.get('api', '')}@{normalize_hex(str(x.get('call_rva', '0x0')))}" for x in t.get("xrefs", [])[:3]],
        }
        for t in tc_raw.get("binary_verified_timecycle_hashes", [])
    ]

    animpostfx = [
        {
            "h": normalize_hex(str(fx["joaat32"])),
            "n": fx.get("resolved_name"),
            "cf": fx.get("preimage_confidence") or "",
            "rc": int(fx.get("ref_count", 0)),
            "rl": trim_text(str(fx.get("binary_role", "")), 200),
            "xr": [f"{x.get('api', '')}@{normalize_hex(str(x.get('call_rva', '0x0')))}" for x in fx.get("xrefs", [])[:3]],
        }
        for fx in tc_raw.get("binary_verified_animpostfx_stack_hashes", [])
    ]
    animpostfx_inputs = [
        {"h": normalize_hex(str(x["joaat32"])), "rc": int(x.get("ref_count", 0))}
        for x in tc_raw.get("binary_verified_animpostfx_getstack_inputs", [])
    ]
    animpostfx_tags = [
        {"h": normalize_hex(str(x["joaat32"])), "rc": int(x.get("ref_count", 0))}
        for x in tc_raw.get("binary_verified_animpostfx_tags", [])
    ]

    tc_natives = [_compact_wave2_native(n, "timecycle") for n in tc_raw.get("timecycle_natives", [])]
    fx_natives = [_compact_wave2_native(n, "animpostfx") for n in tc_raw.get("animpostfx_and_vision_natives", [])]

    ipl_raw = interiors_props_doc.get("ipls_and_interiors", {})
    ipl_sum = ipl_raw.get("summary", {})
    ipl_contradictions = [
        {
            "n": str(c["native"]),
            "h": normalize_hex(str(c["hash"])),
            "sr": normalize_hex(str(c.get("stub_rva", "0x0"))),
            "detail": trim_text(str(c.get("actual_behavior", "")), 240),
        }
        for c in ipl_sum.get("upstream_naming_contradictions", [])
    ]
    ipl_entity_sets = [
        {
            "h": normalize_hex(str(es["joaat32"])),
            "rva": normalize_hex(str(es.get("rdata_rva", "0x0"))),
            "fn": normalize_hex(str(es.get("func_rva", "0x0"))),
            "si": int(es.get("state_index", 0)),
            "nt": trim_text(str(es.get("notes", "")), 200),
        }
        for es in ipl_raw.get("binary_verified_interior_entity_sets", [])
    ]
    ipl_natives = [_compact_wave2_native(n, "ipl") for n in ipl_raw.get("ipl_natives", [])]
    interior_natives = [_compact_wave2_native(n, "interior") for n in ipl_raw.get("interior_natives", [])]

    props_raw = interiors_props_doc.get("props_and_objects", {})
    props_sum = props_raw.get("summary", {})
    props_warnings = [trim_text(str(w), 280) for w in props_sum.get("critical_abi_warnings", [])]
    props_arch_raw = props_raw.get("binary_verified_props_and_archetypes", {})
    verified_props: list[dict[str, Any]] = []
    for sp in props_arch_raw.get("spawnable_props", []):
        verified_props.append({
            "kind": "spawnable_prop",
            "n": str(sp["name"]),
            "m64": normalize_hex(str(sp["mm3_64"])),
            "j32": normalize_hex(str(sp["joaat32"])),
            "cat": str(sp.get("category", "")),
            "pf": trim_text(str(sp.get("binary_proof", "")), 200),
        })
    for bl in props_arch_raw.get("batchlod_heavy_equipment_archetypes", []):
        verified_props.append({
            "kind": "batchlod_archetype",
            "n": str(bl["name"]),
            "m64": normalize_hex(str(bl["mm3_64"])),
            "j32": normalize_hex(str(bl["joaat32"])),
            "cat": str(bl.get("category", "")),
            "pf": trim_text(str(bl.get("binary_proof", "")), 200),
        })
    for hc in props_arch_raw.get("hardcoded_unhashed_cmodelinfo_lookups", []):
        verified_props.append({
            "kind": "unhashed_lookup",
            "n": hc.get("resolved_name") or "(unhashed CModelInfo lookup)",
            "m64": normalize_hex(str(hc["mm3_64"])),
            "j32": "",
            "cat": "cmodelinfo_mm3_64",
            "pf": trim_text(str(hc.get("binary_proof", "")), 200),
        })
    for pk in props_arch_raw.get("propset_metadata_keys", []):
        verified_props.append({
            "kind": "propset_key",
            "n": str(pk["name"]),
            "m64": normalize_hex(str(pk["mm3_64"])),
            "j32": normalize_hex(str(pk["joaat32"])),
            "cat": "propset_metadata",
            "pf": trim_text(str(pk.get("role", "")), 200),
        })

    object_natives = [_compact_wave2_native(n, "object") for n in props_raw.get("object_natives", [])]
    propset_natives = [_compact_wave2_native(n, "propset") for n in props_raw.get("propset_natives", [])]

    world_traps: list[dict[str, Any]] = []
    for idx, w in enumerate(props_warnings):
        sev = "crash_trap" if ("UNREAD" in w.upper() or "OVERFLOW" in w.upper() or "NOT RENDER-THREAD" in w.upper()) else "hash_width"
        world_traps.append({
            "sev": sev,
            "title": f"Props / Object ABI Trap #{idx + 1}",
            "detail": w,
        })
    for c in ipl_contradictions:
        world_traps.append({
            "sev": "misnamed_or_event",
            "title": f"Misnamed Upstream Native: {c['n']}",
            "native": c["n"],
            "hash": c["h"],
            "detail": c["detail"],
        })
    for ns_stub in ipl_sum.get("noop_stubs", []):
        world_traps.append({
            "sev": "dead_stub",
            "title": "NOOP Stub (Interior)",
            "detail": str(ns_stub),
        })

    # --- 4. Law, Wanted & Sandbox (Wave-3) ---
    wl_raw = law_peds_doc.get("wanted_and_law_system", {})
    max_w_raw = wl_raw.get("max_wanted_level_proof", {})
    c4a_raw = wl_raw.get("cped_ecs_c4a_layout", {})
    cinc_raw = wl_raw.get("cincident_layout", {})
    par_enums_raw = wl_raw.get("par_enum_data", {}).get("enums", [])
    law_ns_raw = wl_raw.get("law_namespace_summary", {})
    sb_raw = law_peds_doc.get("sandbox_natives_audit", {})

    law_enums: list[dict[str, Any]] = []
    dispatch_count = 0
    for pe in par_enums_raw:
        ename = pe.get("name") or pe.get("role") or "UnnamedEnum"
        vals = [
            {
                "v": int(v["value"]),
                "h": normalize_hex(str(v["hash"])),
                "n": v.get("name"),
            }
            for v in pe.get("values", [])
        ]
        if pe.get("name") == "DispatchType":
            dispatch_count = len(vals)
        law_enums.append({
            "n": str(ename),
            "nh": normalize_hex(str(pe.get("name_hash", "0x0"))),
            "rva": normalize_hex(str(pe.get("values_rdata_rva", "0x0"))),
            "drva": normalize_hex(str(pe.get("data_rva", "0x0"))),
            "cnt": len(vals),
            "vals": vals,
        })

    c4a_fields = [
        {
            "o": str(f["offset"]),
            "t": str(f["type"]),
            "n": str(f["name"]),
            "pf": trim_text(str(f.get("proof", "")), 160),
        }
        for f in c4a_raw.get("fields", [])
    ]
    c4a_flags = [
        {
            "b": int(fl["bit"]),
            "m": normalize_hex(str(fl["mask"])),
            "n": str(fl["name"]),
            "sn": str(fl.get("setter_native", "")),
            "rva": normalize_hex(str(fl.get("proof_rva", "0x0"))),
        }
        for fl in c4a_raw.get("law_flags_at_0x10", [])
    ]
    cinc_fields = [
        {
            "o": str(f["offset"]),
            "t": str(f["type"]),
            "n": str(f["name"]),
            "pf": trim_text(str(f.get("proof", "")), 160),
        }
        for f in cinc_raw.get("fields", [])
    ]

    law_player_natives = [_compact_wave2_native(n, "player_wanted") for n in wl_raw.get("player_wanted_natives", [])]
    law_stub_natives = [
        _compact_wave2_native(n, "law_stub", status_override="NOOP_STUB")
        for n in law_ns_raw.get("stubbed_natives", [])
    ]
    law_key_natives = [_compact_wave2_native(n, "law") for n in law_ns_raw.get("key_natives", [])]
    law_all_ns_natives = law_stub_natives + law_key_natives
    sandbox_natives = [_compact_wave2_native(n, "sandbox") for n in sb_raw.get("natives", [])]

    law_traps: list[dict[str, Any]] = [
        {
            "sev": "abi_note",
            "title": "Ped-Handle Wanted ABI Breaks (16B Ped GUID)",
            "native": "PLAYER::SET_PLAYER_WANTED_LEVEL",
            "hash": "0x88C97E5E37D82C5F",
            "detail": (
                "SET/GET/CLEAR_PLAYER_WANTED_LEVEL, SET_POLICE_IGNORE_PLAYER & SET_EVERYONE_IGNORE_PLAYER "
                "now take 16-byte Ped scrGuid instead of integer playerIndex; SET_PLAYER_WANTED_LEVEL applies "
                "immediately (replaces absent SET_PLAYER_WANTED_LEVEL_NOW) and auto-raises g_MaxWantedLevel up to 6."
            ),
        },
        {
            "sev": "crash_trap",
            "title": "PLAYER::SET_DISPATCH_COPS_FOR_PLAYER — Takes incidentId!",
            "native": "PLAYER::SET_DISPATCH_COPS_FOR_PLAYER",
            "hash": "0x7042B9CCAD69C9EC",
            "detail": (
                "CRITICAL: Arg0 (+0x00 i32) is CIncident::m_incidentId (+0x2C2C), NOT playerIndex! "
                "Obtain it from LAW::_GET_WANTED_INCIDENT_FOR_PED (0xC6083B9EAAA46238)."
            ),
        },
        {
            "sev": "abi_note",
            "title": "TASK::CLEAR_PED_TASKS_IMMEDIATELY — 4-Cell ABI (+2 BOOLs)",
            "native": "TASK::CLEAR_PED_TASKS_IMMEDIATELY",
            "hash": "0x834CDF67555CB075",
            "detail": (
                "Expanded from 1 arg to 4 script cells: (Ped 16B, BOOL bClearSecondaryOrKeepAttachments, "
                "BOOL bResetMotionState). Similarly TASK::CLEAR_PED_TASKS (0xE9500D321E10C3ED) now takes 3 cells."
            ),
        },
    ]
    for tr in sb_raw.get("critical_abi_traps", []):
        nat = str(tr["native"])
        finding = str(tr["finding"])
        fu = finding.upper()
        if "MISNAMED" in fu or "REPURPOSED" in fu:
            sev = "misnamed_or_event"
        elif "VMOVAPS" in fu or "SKIPPED" in fu or "ALIGNAS(16)" in fu:
            sev = "crash_trap"
        else:
            sev = "abi_note"
        law_traps.append({
            "sev": sev,
            "title": nat,
            "native": nat,
            "hash": normalize_hex(str(tr["hash"])),
            "detail": trim_text(finding, 300),
        })

    law_removed_gtav = [
        {
            "gtav": str(r["gtav_native"]),
            "rep": trim_text(str(r["replacement"]), 240),
        }
        for r in sb_raw.get("removed_from_gtav", [])
    ]
    law_globals = [
        [str(k), normalize_hex(str(v))]
        for k, v in wl_raw.get("engine_globals", {}).items()
    ]

    # --- 5. Camera, HUD & Streaming (Wave-4) ---
    chs_bin = cam_hud_doc.get("binary", {})
    cam_raw = cam_hud_doc.get("camera", {})
    cam_sum = cam_raw.get("summary", {})
    cam_int = cam_raw.get("engine_internals", {})
    hud_raw = cam_hud_doc.get("hud_and_map", {})
    hud_sum = hud_raw.get("summary", {})
    hud_int = hud_raw.get("engine_internals", {})
    hud_hashes = hud_raw.get("binary_verified_hashes_and_strings", {})
    str_raw = cam_hud_doc.get("streaming", {})
    str_sum = str_raw.get("summary", {})
    str_int = str_raw.get("engine_internals", {})

    camera_natives = [_compact_wave2_native(n, "camera") for n in cam_raw.get("natives", [])]
    hud_map_natives = [_compact_wave2_native(n, "hud_map") for n in hud_raw.get("natives", [])]
    streaming_natives = [_compact_wave2_native(n, "streaming") for n in str_raw.get("natives", [])]

    chs_traps: list[dict[str, Any]] = [
        {
            "sev": "abi_note",
            "title": "CAMERA:: 100% RADIANS vs FOV DEGREES [1.0..130.0]",
            "native": "CAMERA::SET_CAM_ROT",
            "hash": "0xF52878E69C20597E",
            "detail": (
                "100% of CAMERA:: rotation, heading & pitch getters/setters use RAW RADIANS (zero deg conversion). "
                "FOV remains DEGREES clamped [1.0, 130.0]. SET_CAM_COORD (+0x18) & SET_CAM_ROT (+0x20) gained a new trailing dirty BOOL."
            ),
        },
        {
            "sev": "crash_trap",
            "title": "HUD::_SET_NEW_WAYPOINT_AT_COORD — 3 UNPACKED f32 Cells!",
            "native": "HUD::_SET_NEW_WAYPOINT_AT_COORD",
            "hash": "0x43D5F41AED047FF0",
            "detail": (
                "CRITICAL ABI TRAP: Takes 3 SEPARATE float cells (+0x00 x, +0x08 y, +0x10 z) + u16/i32 (+0x18), "
                "NOT a packed 16-byte Vector3! Passing packed Vec3 corrupts Y/Z."
            ),
        },
        {
            "sev": "misnamed_or_event",
            "title": "STREAMING::NEW_LOAD_SCENE_STOP — Misnamed! Use LOAD_SCENE_STOP",
            "native": "STREAMING::NEW_LOAD_SCENE_STOP",
            "hash": "0x0027EED4D15D9B32",
            "detail": (
                "CRITICAL UPSTREAM MISNAMING: NEW_LOAD_SCENE_STOP (0x02761320) does NOT stop the load scene — "
                "it only zeroes timer 0x09DD7DE0 when flag 0x08 matches owning scrThread. Always call "
                "STREAMING::LOAD_SCENE_STOP (0x63C1863CA574FEE6 -> 0x02761170)!"
            ),
        },
        {
            "sev": "crash_trap",
            "title": "4-Byte Blip Handles (MAP::REMOVE_BLIP Zeroes 4B, Not 16B)",
            "native": "MAP::REMOVE_BLIP",
            "hash": "0xB8555AB50D3C3625",
            "detail": (
                "Blips & Cameras use 4-byte i32 handles (res 0x10 / 0x12). REMOVE_BLIP zeroes 4B dword [rsi]=0. "
                "GET_BLIP_FROM_ENTITY gained a 2nd arg (+0x10 filter); SET_BLIP_SPRITE gained a 3rd arg (+0x10 BOOL bUpdateLabel)."
            ),
        },
        {
            "sev": "abi_note",
            "title": "CREATE_CAMERA (JOAAT32) & Ref-Counted Screen Fade",
            "native": "CAMERA::CREATE_CAMERA",
            "hash": "0x15B993B9A8320786",
            "detail": (
                "CREATE_CAM / DO_SCREEN_FADE_IN / DO_SCREEN_FADE_OUT are removed. Use CREATE_CAMERA(u32 JOAAT32, bActivate) "
                "and ref-counted _INITIATE_SCREEN_FADE_OUT (8 cells) / _REVOKE_SCREEN_FADE_OUT (3 cells)."
            ),
        },
        {
            "sev": "hash_width",
            "title": "64-bit MM3-64 Streaming & Blocking LOAD_SCENE Removed",
            "native": "STREAMING::LOAD_SCENE_START_SPHERE",
            "hash": "0x40D0E830AEC0755A",
            "detail": (
                "EVERY model streaming native requires 64-bit MM3-64 (32-bit JOAAT32 fails silently). Blocking LOAD_SCENE is absent; "
                "use LOAD_SCENE_START_SPHERE + IS_LOAD_SCENE_LOADED + LOAD_SCENE_STOP (all blocked during PlayerSwitch 0x051ED070)."
            ),
        },
    ]

    cracked_color_blip: list[dict[str, Any]] = []
    for c in hud_hashes.get("cracked_colors", []):
        cracked_color_blip.append({
            "n": str(c["name"]),
            "h": normalize_hex(str(c["joaat32"])),
            "k": "hud_color",
            "cr": 1,
            "pf": trim_text(str(c.get("proof", "")), 180),
        })
    for b in hud_hashes.get("cracked_blip_styles_and_sprites", []):
        cracked_color_blip.append({
            "n": str(b["name"]),
            "h": normalize_hex(str(b["joaat32"])),
            "k": str(b.get("kind", "blip_sprite")),
            "cr": 1,
            "pf": trim_text(str(b.get("proof", "")), 180),
        })
    cracked_color_blip_count = len(cracked_color_blip)

    verified_cam_hashes: list[dict[str, Any]] = [
        {
            "n": str(ch["name"]),
            "h": normalize_hex(str(ch["joaat32"])),
            "k": str(ch.get("kind", "camera_type")),
            "cr": 1,
            "pf": trim_text(str(ch.get("proof", "")), 180),
        }
        for ch in cam_raw.get("binary_verified_hashes", [])
    ]
    rdata_hud_strings: list[dict[str, Any]] = [
        {
            "n": str(rs["string"]),
            "h": normalize_hex(str(rs["joaat32"])),
            "k": "rdata_string",
            "cr": 1,
            "pf": f".rdata:{normalize_hex(str(rs.get('rdata_rva', '0x0')))}",
        }
        for rs in hud_hashes.get("rdata_minimap_and_blip_strings", [])
    ]
    uncracked_hud_hashes: list[dict[str, Any]] = [
        {
            "n": None,
            "h": normalize_hex(str(uc["joaat32"])),
            "k": "uncracked_color",
            "cr": 0,
            "pf": f"HudColorMgr::GetColorByHash caller @ {normalize_hex(str(uc.get('caller_rva', '0x0')))}",
        }
        for uc in hud_hashes.get("uncracked_binary_color_hashes", [])
    ] + [
        {
            "n": None,
            "h": normalize_hex(str(ub["joaat32"])),
            "k": f"uncracked_{ub.get('kind', 'blip')}",
            "cr": 0,
            "pf": trim_text(str(ub.get("proof", "")), 180),
        }
        for ub in hud_hashes.get("uncracked_binary_blip_hashes", [])
    ]

    chs_removed_gtav: list[dict[str, str]] = (
        [{"g": "CAMERA", "n": str(x)} for x in cam_sum.get("removed_classic_gtav_natives", [])]
        + [{"g": "HUD / MAP", "n": str(x)} for x in hud_sum.get("removed_classic_gtav_natives", [])]
        + [{"g": "STREAMING", "n": str(x)} for x in str_sum.get("removed_classic_gtav_natives", [])]
    )

    # --- 6. Vehicles & Powertrain (Wave-4/5) ---
    vp_sum = veh_physics_doc.get("summary", {})
    vp_live_natives: list[dict[str, Any]] = []
    vp_removed_gtav: list[dict[str, Any]] = []
    seen_vp_hashes: set[str] = set()
    for n in veh_physics_doc.get("natives", []):
        if str(n.get("status", "")).upper() == "REMOVED" or not n.get("hash"):
            vp_removed_gtav.append({
                "n": str(n["name"]),
                "cat": str(n.get("category", "")),
                "rep": trim_text(str(n.get("gta5_to_gta6_diff") or n.get("notes") or "Removed in 1.0.2.1"), 220),
            })
        else:
            h_norm = normalize_hex(str(n["hash"]))
            seen_vp_hashes.add(h_norm)
            vp_live_natives.append(_compact_wave2_native(n, str(n.get("category", "vehicle"))))

    vp_stubbed_noops: list[dict[str, Any]] = []
    for sn in veh_physics_doc.get("all_stubbed_noop_vehicle_natives", []):
        h_norm = normalize_hex(str(sn["hash"]))
        vp_stubbed_noops.append({
            "n": str(sn["name"]),
            "h": h_norm,
            "sr": normalize_hex(str(sn.get("stub_rva", "0x0"))),
        })
        if h_norm not in seen_vp_hashes:
            seen_vp_hashes.add(h_norm)
            vp_live_natives.append(
                _compact_wave2_native(
                    {
                        "name": sn["name"],
                        "hash": h_norm,
                        "stub_rva": sn.get("stub_rva", "0x0"),
                        "impl_rva": "0x0",
                        "status": "STUBBED_NOOP",
                        "return_type": "void",
                        "notes": "One of only 5 true stubbed no-op VEHICLE:: handlers in 1.0.2.1 (locks/unlocks 0x0AAD44E0 with zero side effects).",
                    },
                    "stubbed_noop",
                )
            )

    vp_enums: list[dict[str, Any]] = []
    vp_enum_entry_total = 0
    vp_vehicle_class_count = 30
    for ek, ed in veh_physics_doc.get("par_enum_data", {}).items():
        ents = [
            {
                "v": int(e["value"]),
                "n": str(e["name"]) if e.get("name") else None,
                "h": normalize_hex(str(e["name_hash"])),
            }
            for e in ed.get("entries", [])
        ]
        vp_enum_entry_total += len(ents)
        if ek == "eVehicleClass":
            vp_vehicle_class_count = len(ents)
        vp_enums.append({
            "k": str(ek),
            "rva": normalize_hex(str(ed.get("values_rva", "0x0"))),
            "nh": normalize_hex(str(ed.get("name_hash", "0x0"))),
            "cnt": len(ents),
            "nt": trim_text(str(ed.get("notes", "")), 180),
            "vals": ents,
        })

    vp_layouts: list[dict[str, Any]] = []
    for lk, lv in veh_physics_doc.get("cvehicle_and_ecs_layouts", {}).items():
        if not isinstance(lv, dict):
            continue
        fields_compact = [
            {
                "o": str(f.get("offset", "")),
                "t": str(f.get("type", "")),
                "n": trim_text(str(f.get("field", "")), 140),
                "pf": trim_text(str(f.get("proof", "")), 80),
            }
            for f in lv.get("fields", [])
        ]
        if fields_compact:
            vp_layouts.append({
                "tag": str(lk),
                "nm": str(lv.get("inferred_name", lk)),
                "cid": str(lv.get("component_id", lv.get("entity_type_byte", ""))),
                "g": [normalize_hex(str(x)) for x in lv.get("getters", [])[:3]],
                "f": fields_compact,
            })

    vp_lookups_raw = veh_physics_doc.get("script_lookup_tables", {})
    vp_lookups = {
        "wheels": [
            [int(r["script_tyre_index"]), int(r["hierarchy_id"]), str(r["hierarchy_name"])]
            for r in vp_lookups_raw.get("wheel_index_to_hierarchy_id", {}).get("mapping", [])
        ],
        "windows": [
            [int(r["script_window_index"]), int(r["hierarchy_id"]), str(r["hierarchy_name"])]
            for r in vp_lookups_raw.get("window_index_to_hierarchy_id", {}).get("mapping", [])
        ],
        "seat_formula": str(vp_lookups_raw.get("script_seat_index_mapping", {}).get("formula", "")),
        "door_field": str(vp_lookups_raw.get("script_door_index_mapping", {}).get("field", "")),
    }

    vp_traps: list[dict[str, Any]] = [
        {
            "sev": "abi_note",
            "title": "Normalized [0.0..1.0] Engine Health, Body Health & Dirt!",
            "native": "VEHICLE::SET_VEHICLE_ENGINE_HEALTH",
            "hash": "0x74B9AB107423A466",
            "detail": (
                "BREAKING SCALE CHANGE vs GTA V: Engine/Body health use normalized [0.0..1.0] (damage = 1.0f - health, NOT -4000..1000). "
                "SET_VEHICLE_DIRT_LEVEL (0x116EA2F58A73CB9F) STRICTLY rejects values outside [0.0..1.0] (NOT 0..15)!"
            ),
        },
        {
            "sev": "abi_note",
            "title": "VEHICLE::SET_VEHICLE_LIGHTS — ONLY Modes 1 (Off) & 2 (On)!",
            "native": "VEHICLE::SET_VEHICLE_LIGHTS",
            "hash": "0x6AD351829D60F5F1",
            "detail": (
                "GTA V modes 3 (force on) & 4 (force off) are REJECTED (cmp edi, 3; setae) and mode 0 is a no-op. "
                "Only mode=1 (off) and mode=2 (on) work; use _SET_VEHICLE_ALL_LIGHTS_ON for forced all-lights."
            ),
        },
        {
            "sev": "misnamed_or_event",
            "title": "VEHICLE::IS_VEHICLE_EXTRA_TURNED_ON — Reads CVehicleDoor Bit!",
            "native": "VEHICLE::IS_VEHICLE_EXTRA_TURNED_ON",
            "hash": "0xDAE82BAE3137EEBD",
            "detail": (
                "CRITICAL ANOMALY: Does NOT inspect vehicle extras! Queries CVehicleECS_C0F (doors) via 0x051F88F0(doorId) "
                "and returns CVehicleDoor+0x58 bit 17 (0x20000). Classic extras/colors/liveries moved to shop mod items."
            ),
        },
        {
            "sev": "dead_stub",
            "title": "Only 5 True Stubbed No-Ops Across All 699 VEHICLE:: Natives",
            "native": "VEHICLE::SET_VEHICLE_DOORS_LOCKED_FOR_ALL_PLAYERS",
            "hash": "0x56B70723DC7E6882",
            "detail": (
                "DETACH_VEHICLE_FROM_ANY_TOW_TRUCK, SET_DISABLE_RANDOM_TRAINS_THIS_FRAME, "
                "SET_VEHICLE_DOORS_LOCKED_FOR_ALL_PLAYERS, SET_VEHICLE_DOORS_LOCKED_FOR_PLAYER, and _GET_IS_VEHICLE_STUCK "
                "lock/unlock 0x0AAD44E0 and return immediately."
            ),
        },
        {
            "sev": "abi_note",
            "title": "CVehicleECS_C12 (Powertrain): Nitrous +0xA4 & Fuel +0xA8",
            "native": "VEHICLE::_SET_VEHICLE_NITROUS_LEVEL",
            "hash": "0x7F3D1A180D94F488",
            "detail": (
                "Live nitrous & fuel state live directly on CVehicleECS_C12 (getters 0x050572A0 / 0x00A57F00): "
                "+0x10 m_engineFlags, +0xA4 m_nitrousLevel, +0xA8 m_fuelLevel. eVehicleClass expanded to 30 classes (0..29)."
            ),
        },
    ]

    # --- 7. Inventory, Weapons & Combat (Wave-4/5) ---
    inv_arch = inv_combat_doc.get("inventory_architecture", {})
    inv_audit = inv_arch.get("inventory_natives_audit", {})
    inv_money = inv_combat_doc.get("money_wallet_bank_system", {})
    inv_combat = inv_combat_doc.get("combat_and_weapon_toggles", {})
    inv_ns_counts = inv_combat_doc.get("namespace_native_counts", {})

    inv_natives: list[dict[str, Any]] = []
    for n in inv_audit.get("key_safe_natives", []):
        inv_natives.append(_compact_wave2_native(n, "inventory"))
    for n in inv_audit.get("stubbed_list", []):
        inv_natives.append(_compact_wave2_native(n, "inventory_stub", status_override="STUBBED"))
    gc_warn = inv_audit.get("script_managed_object_natives_warning", {})
    gc_reason = str(gc_warn.get("reason", ""))
    for gc_name in gc_warn.get("affected_natives", []):
        prof_n = profile_by_name.get(str(gc_name))
        if prof_n:
            inv_natives.append(
                _compact_wave2_native(
                    {
                        "name": gc_name,
                        "hash": prof_n["hash"],
                        "stub_rva": prof_n["rva"],
                        "impl_rva": "0x0",
                        "status": "SCRIPT_GC_OBJECT_REQUIRED",
                        "notes": gc_reason,
                    },
                    "inventory_gc_trap",
                )
            )
    for n in inv_money.get("non_wallet_money_natives_warning", []):
        inv_natives.append(_compact_wave2_native(n, "money_warning"))

    inv_weapon_natives: list[dict[str, Any]] = [
        _compact_wave2_native(n, "weapon") for n in inv_combat.get("weapon_natives", [])
    ]
    inv_combat_natives: list[dict[str, Any]] = []
    for b in inv_combat.get("player_cheat_bitfield", {}).get("bits", []):
        if b.get("script_native_hash"):
            inv_combat_natives.append(
                _compact_wave2_native(
                    {
                        "name": b["script_native"],
                        "hash": b["script_native_hash"],
                        "stub_rva": b.get("script_native_rva", "0x0"),
                        "impl_rva": b.get("impl_rva", "0x0"),
                        "status": "LIVE",
                        "abi": "void(uint8_t playerIdx, bool enable)",
                        "notes": b.get("notes") or f"Persistent cheat bit {b['bit']} ({b['mask']}) {b['name']} in CPlayerInfo+0x10A.",
                    },
                    "cheat_bit",
                )
            )
    for n in inv_combat.get("damage_modifier_architecture", {}).get("natives", []):
        inv_combat_natives.append(_compact_wave2_native(n, "damage_mod"))
    for n in inv_combat.get("ped_combat_component", {}).get("natives", []):
        inv_combat_natives.append(_compact_wave2_native(n, "ped_combat"))

    carry_raw = inv_arch.get("weapon_carry_limits", {})
    carry_fields = [
        {
            "o": str(f.get("c_inventory_offset", "")),
            "wo": str(f.get("c_weapon_inv_offset", "")),
            "n": str(f.get("name", "")),
            "def": f.get("default_value"),
            "max": f.get("hard_clamp_max"),
            "sn": str(f.get("setter_native", "")),
        }
        for f in carry_raw.get("fields", [])
    ]
    inv_slots = [
        {
            "h": normalize_hex(str(s["hash"])),
            "n": str(s["name"]),
            "rl": trim_text(str(s.get("role", "")), 160),
            "pf": [normalize_hex(str(x)) for x in s.get("proof_rvas", [])[:3]],
        }
        for s in inv_arch.get("slot_hashes", [])
    ]
    inv_buckets = [
        {
            "h": normalize_hex(str(b["hash"])),
            "n": str(b["name"]),
            "rl": trim_text(str(b.get("role", "")), 160),
            "pf": [normalize_hex(str(x)) for x in b.get("proof_rvas", [])[:3]],
        }
        for b in inv_money.get("pathset_buckets", [])
    ]
    inv_cheat_bits = [
        {
            "b": int(b["bit"]),
            "m": normalize_hex(str(b["mask"])),
            "n": str(b["name"]),
            "sn": b.get("script_native") or "(engine-only — direct ObfuscatedByte write)",
            "h": normalize_hex(str(b["script_native_hash"])) if b.get("script_native_hash") else "",
            "per": bool(b.get("persistent", True)),
            "nt": trim_text(str(b.get("notes") or (b.get("engine_readers") or [""])[0]), 180),
        }
        for b in inv_combat.get("player_cheat_bitfield", {}).get("bits", [])
    ]
    inv_dmg_fields = [
        {
            "o": str(f["offset"]),
            "t": str(f["type"]),
            "dir": str(f.get("direction", "")),
            "def": f.get("default"),
            "nt": trim_text(str(f.get("notes", "")), 180),
        }
        for f in inv_combat.get("damage_modifier_architecture", {}).get("fields", [])
    ]
    inv_removed = [
        {
            "n": str(r["legacy_name"]),
            "h": normalize_hex(str(r["legacy_hash"])),
            "rep": trim_text(str(r["replacement_1_0_2_1"]), 220),
        }
        for r in inv_combat.get("removed_gtav_rdr2_natives", [])
    ]

    inv_traps: list[dict[str, Any]] = [
        {
            "sev": "crash_trap",
            "title": "WEAPON::SET_AMMO_IN_CLIP — arg1 is Guid*, NOT weaponHash!",
            "native": "WEAPON::SET_AMMO_IN_CLIP",
            "hash": "0x29A34B68232D56CB",
            "detail": (
                "BREAKING ABI CRASH vs GTA V: arg1 (+0x10) is a 64-bit Guid* unpacked via 0x010FF7B0, NOT a u32 weaponHash! "
                "Passing a weapon hash dereferences garbage memory. Use _REFILL_AMMO_IN_CURRENT_PED_WEAPON or query item GUID first."
            ),
        },
        {
            "sev": "crash_trap",
            "title": "PED::_SET_TOTAL_PED_DAMAGE_MODIFIER — INCOMING Damage Trap!",
            "native": "PED::_SET_TOTAL_PED_DAMAGE_MODIFIER",
            "hash": "0xF14EF1058EFF53D6",
            "detail": (
                "Modifies INCOMING damage TAKEN by target ped (CPedDamageModifier+0x20), NOT outgoing damage! "
                "Setting >1.0 on player makes you one-shot killed! For One-Hit Kill use PED::_SET_DAMAGE_MODIFIER_FOR_DAMAGE_TYPE(ped, 0..18, 100.0f)."
            ),
        },
        {
            "sev": "abi_note",
            "title": "2 Longarms / 2 Shortarms / 1 Class-1 Carry Cap (Max 50)",
            "native": "INVENTORY::_SET_LONGARM_CARRY_LIMIT",
            "hash": "0x8534B36C6846E0EF",
            "detail": (
                "Default carry caps: 2 longarms (+0x3C4), 2 shortarms (+0x3C8), 1 class-1 item — explaining why dumping 68 weapons overflows! "
                "Raise up to 50 via INVENTORY::_SET_LONGARM_CARRY_LIMIT / _SET_SHORTARM_CARRY_LIMIT."
            ),
        },
        {
            "sev": "abi_note",
            "title": "MONEY:: Removed (0 Natives) — Wallet / Bank / Stash Pathsets",
            "native": "INVENTORY::_INVENTORY_GET_ITEM_QUANTITY_IN_PATHSET",
            "hash": "0xF130826A5222E183",
            "detail": (
                "Currency lives as CURRENCY_CASH (0x7C407083, int64 qty@+0x18) across PATHSET_PLAYER_CURRENCY (Wallet 0x96F2DE61), "
                "BANK (0x545AA73A) & STASH (0xA1768710). PED::GET/SET_PED_MONEY only touches NPC loot-drop uint16!"
            ),
        },
        {
            "sev": "misnamed_or_event",
            "title": "Persistent Obfuscated Cheat Bits (Fire/Explosive/Melee/SuperJump)",
            "native": "PLAYER::_SET_FORCE_PLAYER_CHEAT_FLAG",
            "hash": "0x080FFE81EDA3499E",
            "detail": (
                "CPlayerInfo+0x10A holds active-low persistent cheat bits: Bit 0 Explosive Ammo (_SET_EXPLOSIVE_AMMO_CHEAT), "
                "Bit 1 Fire Ammo (_SET_FORCE_PLAYER_CHEAT_FLAG!), Bit 2 Explosive Melee & Bit 3 Super Jump (engine-live, no native; top nibble MUST stay 0xF or int3!)."
            ),
        },
        {
            "sev": "crash_trap",
            "title": "9 INVENTORY:: Mutation Natives Require Script-VM GC Objects",
            "native": "INVENTORY::_INVENTORY_ADD_ITEM_BY_GUID",
            "hash": "0x89A26B655BE4EE2C",
            "detail": (
                "_INVENTORY_ADD_ITEM_BY_GUID, _SPEND_ITEM, _SELL_ITEM, _MOVE/_SWAP/_COMMIT_ITEMS validate [rcx+0x10] == script GC typeHash; "
                "passing raw C++ structs from a native plugin fails validation or crashes."
            ),
        },
    ]

    # --- 8. Weather, Clock & Water (Wave-4/5) ---
    ww_raw = weather_doc.get("weather_and_wind", {})
    ww_sum = ww_raw.get("summary", {})
    ck_raw = weather_doc.get("clock_and_time", {})
    ck_sum = ck_raw.get("summary", {})
    wt_raw = weather_doc.get("water_and_ocean", {})
    wt_sum = wt_raw.get("summary", {})

    wtw_weather_natives = [_compact_wave2_native(n, "weather") for n in ww_raw.get("natives", [])]
    wtw_clock_natives = [_compact_wave2_native(n, "clock") for n in ck_raw.get("natives", [])]
    wtw_water_natives = [_compact_wave2_native(n, "water") for n in wt_raw.get("natives", [])]

    wtw_weather_hashes = [
        {
            "n": str(wh["name"]),
            "h": normalize_hex(str(wh["joaat32"])),
            "pt": str(wh.get("proof_type", "")),
            "pf": trim_text(" · ".join(str(x) for x in wh.get("binary_proof", [])[:2]), 200),
        }
        for wh in ww_raw.get("binary_verified_weather_hashes", [])
    ]

    wtw_removed = (
        [{"g": "WEATHER / WIND", "n": str(x)} for x in ww_sum.get("classic_gta5_natives_removed", [])]
        + [{"g": "CLOCK", "n": str(x)} for x in ck_sum.get("classic_gta5_natives_removed", [])]
        + [{"g": "WATER", "n": str(x)} for x in wt_sum.get("classic_gta5_natives_removed", [])]
    )

    cweather = ww_raw.get("engine_internals", {}).get("CWeather", {})
    cclock = ck_raw.get("engine_internals", {}).get("CClock", {})
    cwater = wt_raw.get("engine_internals", {}).get("CWater", {})

    wtw_traps: list[dict[str, Any]] = [
        {
            "sev": "misnamed_or_event",
            "title": "MISC::SET_WIND_DIRECTION Is Actually SET_WETNESS_OVERRIDE!",
            "native": "MISC::SET_WIND_DIRECTION",
            "hash": "0xA0A82DD5D52BBF6E",
            "detail": (
                "Writes f32 g_wetnessOverride (0x14AB46410), NOT wind direction! _CLEAR_WIND_DIRECTION writes -0.01f to clear wetness. "
                "MISC::SET_SNOW (0x670513015E5CCC78) is actually _SET_SCRIPTED_ENVIRONMENT_WEATHER_BLEND!"
            ),
        },
        {
            "sev": "dead_stub",
            "title": "MISC::SET_RAIN Is Orphaned Write-Only (ZERO Readers in .text!)",
            "native": "MISC::SET_RAIN",
            "hash": "0xD97CF029E6C203FA",
            "detail": (
                "Writes float to 0x14AB46404 which has ZERO readers in .text (rain is driven by volumetric cloud sim 0x149E6FC4C/50). "
                "_EXCLUDE_WEATHER_TYPE & _RESET_WEATHER_OVERRIDES are complete no-op stubs."
            ),
        },
        {
            "sev": "abi_note",
            "title": "CLOCK::SET_CLOCK_TIME Takes 4 Args (+bTriggerSkipTimeEvent)",
            "native": "CLOCK::SET_CLOCK_TIME",
            "hash": "0x04D21127C5AD3A60",
            "detail": (
                "4 args: (h, m, s, BOOL bTriggerSkipTimeEvent dispatches SKIP_TIME 0x9636DA06). Default msPerGameMinute = 5000 "
                "(120 real min/day vs 48 in GTA V). Base year 1970 (1970..2499, month 0..11)."
            ),
        },
        {
            "sev": "crash_trap",
            "title": "CLOCK::PAUSE_CLOCK Crashes Outside scrThread Context!",
            "native": "CLOCK::PAUSE_CLOCK",
            "hash": "0x6D40C881B2E5A6F3",
            "detail": (
                "Writes 0x1492E0031 AND dereferences [0x00A54D90() + 0x123] without null-checking current scrThread — "
                "always call from a live script thread tick, never from a render/detached thread."
            ),
        },
        {
            "sev": "abi_note",
            "title": "Beaufort Scale (-1..12) & Global Flood Offset (_SET_GLOBAL_WATER_HEIGHT_OFFSET)",
            "native": "WATER::_OVERRIDE_OCEAN_BEAUFORT_SCALE",
            "hash": "0x077EC09603F21411",
            "detail": (
                "SET_DEEP_OCEAN_SCALER / MODIFY_WATER removed. Use _OVERRIDE_OCEAN_BEAUFORT_SCALE(i32 -1..12, BOOL immediate), "
                "SET_CALMED_WAVE_HEIGHT_SCALER (>0.0f), and _SET_GLOBAL_WATER_HEIGHT_OFFSET(f32 @ 0x14A91D744)."
            ),
        },
        {
            "sev": "abi_note",
            "title": "All WATER:: Height/Probe Natives Take Packed 16B Vec3!",
            "native": "WATER::GET_WATER_HEIGHT",
            "hash": "0xD77EC09603574DC0",
            "detail": (
                "GET_WATER_HEIGHT, GET_WATER_HEIGHT_NO_WAVES & TEST_VERTICAL_PROBE_AGAINST_ALL_WATER take a packed 16-byte Vector3 "
                "(2 script cells), NOT 3 separate floats. _SET_WATER_GRID_CENTRE_COORDS takes packed 8-byte vec2."
            ),
        },
    ]

    # --- 9. Ped Flags, Anims & Tasks (Wave-4/5) ---
    pf_natives = [_compact_wave2_native(n, "ped_flags_ragdoll") for n in ped_flags_doc.get("ped_flags_and_ragdoll_natives", [])]
    at_natives = [_compact_wave2_native(n, "anim_task") for n in ped_flags_doc.get("anim_and_task_natives", [])]

    pf_tables_raw = ped_flags_doc.get("parenum_tables", {})
    pf_enum_summaries: list[dict[str, Any]] = []
    pf_total_enum_capacity = 0
    pf_verified_enum_entries = 0
    for tk, tv in pf_tables_raw.items():
        cnt = int(tv.get("count", 0))
        pf_total_enum_capacity += cnt
        raw_ents = tv.get("verified_entries") or tv.get("entries") or []
        ents_compact = []
        for e in raw_ents:
            ents_compact.append({
                "i": int(e.get("index", e.get("value", 0))),
                "v": int(e.get("value", e.get("index", 0))),
                "n": str(e["name"]) if e.get("name") else None,
                "h": normalize_hex(str(e.get("atLiteralHashValue", "0x0"))),
                "bm": str(e.get("bitmask", "")) if e.get("bitmask") else "",
            })
        for unc in tv.get("disassembly_proven_uncracked_flags", []):
            ents_compact.append({
                "i": int(unc.get("index", 0)),
                "v": int(unc.get("index", 0)),
                "n": f"(proven) {trim_text(str(unc.get('proven_semantics', '')), 70)}",
                "h": normalize_hex(str(unc.get("atLiteralHashValue", "0x0"))),
                "bm": "",
            })
        pf_verified_enum_entries += len(ents_compact)
        pf_enum_summaries.append({
            "k": str(tk),
            "cnt": cnt,
            "ver": len(ents_compact),
            "rva": normalize_hex(str(tv.get("rdata_rva", "0x0"))),
            "bp": trim_text(str(tv.get("bounds_check_proof") or tv.get("role") or tv.get("notes") or ""), 170),
            "vals": ents_compact,
        })

    pf_ecs_list: list[dict[str, Any]] = []
    for ck, cv in ped_flags_doc.get("ecs_components", {}).items():
        fields_c = []
        for f in cv.get("fields", []):
            if isinstance(f, dict):
                fields_c.append({
                    "o": str(f.get("offset", "")),
                    "t": str(f.get("type", "")),
                    "n": trim_text(str(f.get("name") or f.get("field") or ""), 130),
                })
        pf_ecs_list.append({
            "tag": str(ck),
            "cid": str(cv.get("local_component_id", "")),
            "g": [normalize_hex(str(x)) for x in cv.get("getters", [])[:3]],
            "rl": trim_text(str(cv.get("role") or cv.get("notes") or ""), 170),
            "f": fields_c,
        })

    pf_removed = [
        {
            "n": str(r.get("name") or r.get("legacy_name") or ""),
            "rep": trim_text(str(r.get("replacement") or r.get("notes") or "Removed in 1.0.2.1"), 220),
        }
        for r in ped_flags_doc.get("removed_legacy_natives", [])
    ]

    pf_traps: list[dict[str, Any]] = [
        {
            "sev": "abi_note",
            "title": "100% JOAAT32 Anim Dicts & Clip Sets (Zero String Natives!)",
            "native": "STREAMING::REQUEST_ANIM_DICT",
            "hash": "0xCDE06B4B579D5D52",
            "detail": (
                "REQUEST/HAS/REMOVE/DOES_ANIM_DICT_EXIST, REQUEST/HAS/REMOVE_CLIP_SET, IS_ENTITY_PLAYING_ANIM, "
                "GET_ENTITY_ANIM_CURRENT_TIME & STOP_ANIM_TASK ALL take 32-bit JOAAT32 hashes, NEVER const char*!"
            ),
        },
        {
            "sev": "abi_note",
            "title": "TASK::PLAY_ENTITY_SCRIPTED_ANIM — 0x90-Byte Struct* (No GC)",
            "native": "TASK::PLAY_ENTITY_SCRIPTED_ANIM",
            "hash": "0xB818030E885E113A",
            "detail": (
                "Replaces removed TASK_PLAY_ANIM / TASK_PLAY_ANIM_ADVANCED! Takes a raw 0x90-byte ScriptedAnimParams* "
                "(ZERO GC header check; +0x38 64-bit eAnimFlags, +0x48 64-bit eIkControlFlags)."
            ),
        },
        {
            "sev": "crash_trap",
            "title": "TASK::TASK_GO_STRAIGHT_TO_COORD — 80B AVX2 Packed Struct ABI!",
            "native": "TASK::TASK_GO_STRAIGHT_TO_COORD",
            "hash": "0xB0E190742894A84B",
            "detail": (
                "Cells +0x10..+0x5F (80 bytes / 10 cells) are copied raw via 3 ymm loads into the task struct! "
                "TASK_START_SCENARIO_IN_PLACE skips +0x18 & takes a 64-bit Swiss-table key at +0x10."
            ),
        },
        {
            "sev": "crash_trap",
            "title": "TASK::TASK_VEHICLE_DRIVE_TO_COORD — Skipped +0x40 Cell!",
            "native": "TASK::TASK_VEHICLE_DRIVE_TO_COORD",
            "hash": "0x9A6288581D5D55D0",
            "detail": (
                "Takes packed 16B Vec3 at +0x20 AND skips cell +0x40 in the stub — you MUST still pad +0x40 so drivingFlags align! "
                "TASK_ENTER_VEHICLE (8 cells) silently aborts if timeoutMs == 0."
            ),
        },
        {
            "sev": "abi_note",
            "title": "ePedScriptConfigFlags (1,116) & eCombatAttributes (163)",
            "native": "PED::SET_PED_CONFIG_FLAG",
            "hash": "0x40BE3B9CE6EC01B3",
            "detail": (
                "Flagship IDs: 6=Seatbelt (DisableExitThroughWindscreen), 51=PreventAutoShuffle, 209=NoCriticalHits, "
                "211=DrownsInWater, 540=InfiniteStamina! CombatAttr 107=UseInfiniteClips; eRagdollBlockingFlags = 21-bit mask 0x1FFFFF."
            ),
        },
    ]

    # --- 10. Vehicle Paints, Plates, Lights & Cosmetics (Wave-6) ---
    pc_sum = veh_paints_doc.get("summary", {})
    pc_natives: list[dict[str, Any]] = []
    for cat_key, cat_list in veh_paints_doc.get("natives", {}).items():
        if not isinstance(cat_list, list):
            continue
        for n in cat_list:
            pc_natives.append(_compact_wave2_native(n, str(cat_key)))

    pc_traps: list[dict[str, Any]] = []
    for cf in veh_paints_doc.get("critical_findings", []):
        raw_sev = str(cf.get("severity", ""))
        if raw_sev == "crash_trap":
            sev = "crash_trap"
        elif raw_sev == "breaking_misname":
            sev = "misnamed_or_event"
        else:
            sev = "abi_note"
        pc_traps.append({
            "sev": sev,
            "title": f"{cf.get('native', '')} — {str(cf.get('id', '')).replace('_', ' ').title()}",
            "native": str(cf.get("native", "")),
            "hash": normalize_hex(str(cf.get("hash", "0x0"))),
            "detail": trim_text(str(cf.get("proof", "")), 280),
        })

    pc_light_groups = [
        {
            "h": normalize_hex(str(lg["hash"])),
            "rva": normalize_hex(str(lg.get("rdata_rva", "0x0"))),
            "rl": str(lg.get("role", "")),
            "pf": trim_text(str(lg.get("proof", "")), 160),
        }
        for lg in veh_paints_doc.get("verified_light_group_hashes", [])
    ]
    pc_paint_slots = [
        {
            "h": normalize_hex(str(ps["hash"])),
            "n": ps.get("name"),
            "rl": str(ps.get("role") or "Primary/Secondary/Tertiary paint slot"),
            "pf": trim_text(str(ps.get("proof", "")), 140),
        }
        for ps in veh_paints_doc.get("verified_paint_slots", [])
    ]
    pc_mod_traits = [
        {
            "id": int(mt["trait_id"]),
            "hx": str(mt.get("hex", "")),
            "th": normalize_hex(str(mt.get("type_hash", "0x0"))),
            "cr": normalize_hex(str(mt.get("ctor_rva", "0x0"))),
            "rl": trim_text(str(mt.get("role", "")), 180),
        }
        for mt in veh_paints_doc.get("verified_mod_item_traits", [])
    ]
    pc_catalogs = [
        {
            "rva": normalize_hex(str(cg["rva"])),
            "n": str(cg["name"]),
            "t": str(cg.get("type", "")),
            "k": str(cg.get("key", "")),
            "rl": trim_text(str(cg.get("role", "")), 160),
        }
        for cg in veh_paints_doc.get("catalogs_and_globals", [])
    ]
    pc_structs: list[dict[str, Any]] = []
    for sk, sv in veh_paints_doc.get("structs", {}).items():
        if not isinstance(sv, dict):
            continue
        offs = [
            {"o": str(ok), "d": trim_text(str(ov), 150)}
            for ok, ov in sv.get("offsets", {}).items()
        ]
        meta_bits = []
        if sv.get("size"):
            meta_bits.append(f"size {sv['size']}")
        if sv.get("getter_rva"):
            meta_bits.append(f"getter {sv['getter_rva']}")
        if sv.get("set_text_rva"):
            meta_bits.append(f"SetPlateText {sv['set_text_rva']}")
        if sv.get("vtable"):
            meta_bits.append(f"vtable {sv['vtable']}")
        pc_structs.append({
            "n": str(sk),
            "m": " · ".join(meta_bits),
            "rl": trim_text(str(sv.get("role") or sv.get("set_text_sig") or ""), 150),
            "f": offs,
        })
    pc_enums: list[dict[str, Any]] = []
    pc_enum_entry_total = 0
    for ek, ev in veh_paints_doc.get("par_enum_tables", {}).items():
        ents = [
            {
                "v": int(e["value"]),
                "h": normalize_hex(str(e["hash"])),
                "n": str(e["name"]) if e.get("name") else None,
            }
            for e in ev.get("entries", [])
        ]
        pc_enum_entry_total += len(ents)
        pc_enums.append({
            "k": str(ek),
            "rva": normalize_hex(str(ev.get("rdata_rva", "0x0"))),
            "nh": normalize_hex(str(ev.get("name_hash", "0x0"))),
            "cnt": len(ents),
            "vals": ents,
        })
    pc_removed = [str(x) for x in veh_paints_doc.get("removed_classic_gtav_natives", [])]
    cplate_raw = veh_paints_doc.get("structs", {}).get("CPlateData", {})

    # --- 11. Ped Spawning, Groups & Population (Wave-6) ---
    ps_spawn_sec = ped_spawning_doc.get("ped_spawning_and_deletion", {})
    ps_grp_sec = ped_spawning_doc.get("groups_bodyguards_relationships", {})
    ps_pop_sec = ped_spawning_doc.get("world_traffic_and_ped_population", {})
    ps_spawn_arch = ps_spawn_sec.get("engine_architecture", {})
    ps_grp_arch = ps_grp_sec.get("engine_architecture", {})

    ps_spawn_natives = [_compact_wave2_native(n, "ped_spawn") for n in ps_spawn_sec.get("natives", [])]
    ps_group_natives = [_compact_wave2_native(n, "ped_group") for n in ps_grp_sec.get("natives", [])]
    ps_pop_natives = [_compact_wave2_native(n, "population") for n in ps_pop_sec.get("natives", [])]

    ps_rel_groups = [
        {
            "n": str(rg["name"]),
            "h": normalize_hex(str(rg["joaat32"])),
            "pf": trim_text(str(rg.get("proof", "")), 160),
        }
        for rg in ps_grp_sec.get("binary_verified_relationship_group_hashes", [])
    ]
    ps_enums: list[dict[str, Any]] = []
    ps_enum_entry_total = 0
    for ek, ev in ps_grp_sec.get("par_enum_tables", {}).items():
        ents = []
        for e in ev.get("entries", []):
            val = e.get("value") if "value" in e else e.get("internal_id", 0)
            nm = e.get("name")
            if nm == "BINARY_HASH_ONLY":
                nm = None
            row_e: dict[str, Any] = {
                "v": int(val),
                "h": normalize_hex(str(e["hash"])),
                "n": str(nm) if nm else None,
            }
            if "script_id" in e and e["script_id"] is not None:
                row_e["sid"] = int(e["script_id"])
            if e.get("note"):
                row_e["nt"] = trim_text(str(e["note"]), 120)
            ents.append(row_e)
        ps_enum_entry_total += len(ents)
        ps_enums.append({
            "k": str(ek),
            "rva": normalize_hex(str(ev.get("rdata_rva", "0x0"))),
            "nh": normalize_hex(str(ev.get("type_hash", "0x0"))),
            "cnt": len(ents),
            "vals": ents,
        })
    ps_globals = [
        {
            "rva": str(g["rva"]),
            "t": str(g.get("type", "")),
            "n": str(g["name"]),
            "rst": trim_text(str(g.get("per_frame_reset", "")), 110),
            "sc": trim_text(str(g.get("setter_clamp", "")), 130),
            "cc": trim_text(str(g.get("consumer_clamp", "")), 130),
        }
        for g in ps_pop_sec.get("globals", [])
    ]
    ps_removed = [
        {
            "n": str(r.get("legacy_name", "")),
            "rep": trim_text(str(r.get("proof", "")), 220),
        }
        for r in ped_spawning_doc.get("removed_legacy_natives", [])
    ]
    ps_traps: list[dict[str, Any]] = [
        {
            "sev": "abi_note",
            "title": "3x Traffic Chaos Breakthrough: _SET_VEHICLE_DENSITY_MULTIPLIER_CAP!",
            "native": "VEHICLE::_SET_VEHICLE_DENSITY_MULTIPLIER_CAP",
            "hash": "0x5500241FDEFFE663",
            "detail": (
                "Per-frame density multipliers are vminss-capped by PERSISTENT globals 0x0A4A7D1C & 0x0A4A7D24 (default 1.0f)! "
                "Call _SET_VEHICLE_DENSITY_MULTIPLIER_CAP(3.0f) + per-frame 3.0f for 3x Traffic Chaos; 0.0f + _CLEAR_AMBIENT_VEHICLE_POPULATION for Ghost Town."
            ),
        },
        {
            "sev": "crash_trap",
            "title": "PLAYER::GET_PLAYER_GROUP Trap — NOT a 16B CPedGroup!",
            "native": "PLAYER::GET_PLAYER_GROUP",
            "hash": "0xCF9B81F4F8A39054",
            "detail": (
                "TRAP: Queries interaction-option object (RTTI 0x6FB75677) +0x170 and returns an i32, NOT a 16-byte CPedGroup scrGuid! "
                "Always use PED::GET_PED_GROUP_INDEX(playerPed) (0x4B18598A0E9D1ECC) for bodyguards/groups (max 19 members)."
            ),
        },
        {
            "sev": "crash_trap",
            "title": "Async _CREATE_PED_* Padding Slots (+0x30/+0x38/+0x20) & scriptResourceId=0",
            "native": "PED::_CREATE_PED_OUTFIT",
            "hash": "0xC3A8018F37C83A00",
            "detail": (
                "CREATE_PED/CLONE_PED removed! _CREATE_PED_OUTFIT (+0x30), _CREATE_PED_OUTFIT_VARIANT (+0x38), and _CLONE_PED_*ASYNC (+0x20) "
                "have UNREAD padding cells, take RADIANS heading (-pi..+pi], require active scrThread TLS, and crash OOB if scriptResourceId == -1 (pass 0!)."
            ),
        },
        {
            "sev": "crash_trap",
            "title": "PED::DELETE_PED Zeroes ALL 16 Bytes via vmovups!",
            "native": "PED::DELETE_PED",
            "hash": "0x066C9A3A33F10EBF",
            "detail": (
                "Takes Ped_16B* pointer and zeroes 16 bytes via vmovups [rsi], xmm0 (0x01A23369). Passing &int32 or &uint64 corrupts caller stack! "
                "Requires GtaScriptHandler ownership (call SET_ENTITY_AS_MISSION_ENTITY first)."
            ),
        },
        {
            "sev": "abi_note",
            "title": "MISC::CLEAR_AREA — 4-Cell ABI (Single 64-Bit Bitmask)",
            "native": "MISC::CLEAR_AREA",
            "hash": "0x15882A4EC477D569",
            "detail": (
                "Replaces removed CLEAR_AREA_OF_VEHICLES/OBJECTS/COPS/PROJECTILES! Only 4 cells (0x20 bytes): "
                "(packed 16B Vec3 pos, f32 radius, u64 clearFlagsBitmask)."
            ),
        },
        {
            "sev": "abi_note",
            "title": "eAcquaintanceType 0=NONE / 1=RESPECT & PCF_NeverLeavesGroup=222",
            "native": "PED::SET_RELATIONSHIP_BETWEEN_GROUPS",
            "hash": "0xC8A5C85240DA1476",
            "detail": (
                "0 is ACQUAINTANCE_TYPE_PED_NONE (NOT Companion as in GTA V); 1=RESPECT, 5=HATE. ADD_RELATIONSHIP_GROUP takes JOAAT32 (not string!). "
                "SET_PED_NEVER_LEAVES_GROUP removed -> use SET_PED_CONFIG_FLAG(ped, 222, true)."
            ),
        },
    ]

    # --- 12. Zones, Pathfinding, Script VM & Cutscenes/Audio/Telemetry (Wave-7) ---
    zps_zones_sec = zones_pathfind_doc.get("zones_and_map_areas", {})
    zps_path_sec = zones_pathfind_doc.get("pathfinding_and_streets", {})
    zps_script_sec = zones_pathfind_doc.get("script_threads_and_vm", {})
    zps_cat_sec = zones_pathfind_doc.get("cutscenes_audio_telemetry", {})

    zps_zone_natives = [_compact_wave2_native(n, "zones") for n in zps_zones_sec.get("natives", [])]
    zps_path_natives = [_compact_wave2_native(n, "pathfind") for n in zps_path_sec.get("natives", [])]
    zps_script_natives = [_compact_wave2_native(n, "script_vm") for n in zps_script_sec.get("natives", [])]
    zps_cat_natives = [_compact_wave2_native(n, "cutscene_audio") for n in zps_cat_sec.get("natives", [])]

    zps_zone_hashes = [
        {
            "n": str(zh["name"]),
            "h": normalize_hex(str(zh["joaat32"])),
            "k": str(zh.get("kind", "")),
            "pf": trim_text(str(zh.get("proof", "")), 150),
        }
        for zh in zps_zones_sec.get("binary_verified_zone_hashes", [])
    ]

    zps_layouts: list[dict[str, Any]] = []
    for lay_key, lay_label in (
        ("tls_slot0_layout", "TLS slot0 (gs:[0x58]->[0])"),
        ("scrVmContext_layout", "scrVmContext (VISE hook rcx)"),
        ("GtaThread_layout", "GtaThread ([scrVmContext+0x08])"),
    ):
        lay = zps_script_sec.get(lay_key, {})
        fields = [
            {
                "o": str(f.get("offset", "")),
                "t": str(f.get("type", "")),
                "n": str(f.get("name") or f.get("purpose") or ""),
                "pf": trim_text(str(f.get("proof") or f.get("purpose") or ""), 130),
            }
            for f in lay.get("fields", [])
        ]
        zps_layouts.append({
            "n": lay_label,
            "d": trim_text(str(lay.get("description") or lay.get("base") or ""), 150),
            "f": fields,
        })
    zps_struct_field_count = sum(len(l["f"]) for l in zps_layouts)

    zps_globals: list[dict[str, Any]] = []
    for gk, gv in zps_zones_sec.get("engine_internals", {}).items():
        if isinstance(gv, str):
            zps_globals.append({"c": "Zones", "n": str(gk), "v": trim_text(gv, 140)})
    for gk, gv in zps_path_sec.get("engine_internals", {}).items():
        if isinstance(gv, str):
            zps_globals.append({"c": "Pathfind", "n": str(gk), "v": trim_text(gv, 140)})
    for gk, gv in zps_script_sec.get("engine_globals", {}).items():
        if isinstance(gv, str):
            zps_globals.append({"c": "Script VM", "n": str(gk), "v": trim_text(gv, 140)})
    for sub_k, sub_v in zps_cat_sec.get("engine_globals", {}).items():
        if isinstance(sub_v, dict):
            cat_lbl = sub_k.replace("_", "/").title()
            for gk, gv in sub_v.items():
                if isinstance(gv, str):
                    zps_globals.append({"c": cat_lbl, "n": str(gk), "v": trim_text(gv, 140)})

    zps_removed: list[dict[str, Any]] = []
    for r in zps_zones_sec.get("summary", {}).get("removed_gtav_natives", []):
        zps_removed.append({"n": str(r), "rep": "ZONE:: 100% removed -> use MAP::_GET_ALL_ZONES_OF_TYPE_AT_COORD / MISC::_TRY_GET_LOCATION_ZONE_*"})
    for r in zps_path_sec.get("summary", {}).get("removed_gtav_natives", []):
        zps_removed.append({"n": str(r), "rep": "Classic PATHFIND:: removed -> use 1.0.2.1 PATH:: equivalents"})
    for r in zps_script_sec.get("summary", {}).get("removed_gtav_natives", []):
        zps_removed.append({"n": str(r), "rep": "Classic string SCRIPT::/SYSTEM:: removed -> use JOAAT32 *_WITH_NAME_HASH* & BUILTIN::*"})

    zps_traps: list[dict[str, Any]] = [
        {
            "sev": "crash_trap",
            "title": "SYSTEM::SETTIMERA — Misnamed Upstream GC Handle Setter!",
            "native": "SYSTEM::SETTIMERA",
            "hash": "0x0DBE8AFEE93E1FA1",
            "detail": (
                "NOT a timer! Identical to BUILTIN::_SET_THIS_SCRIPT_STATE_CALLBACK: writes a managed GC handle slot at [GtaThread+0x2B0] "
                "under per-arena GC locks. Passing an integer timer crashes or corrupts the GC heap."
            ),
        },
        {
            "sev": "crash_trap",
            "title": "PATH::_GET_POSITION_BY_SIDE_OF_ROAD_USING_HEADING — Mixed Units!",
            "native": "PATH::_GET_POSITION_BY_SIDE_OF_ROAD_USING_HEADING",
            "hash": "0xDDEDEFC91E014B73",
            "detail": (
                "CRITICAL MIXED-UNIT QUIRK: Input desiredHeading (+0x10) is RADIANS, while *outHeading (+0x20) is DEGREES (atan2f * 57.29578f)! "
                "GET_SPAWN_COORDS_FOR_VEHICLE_NODE also outputs DEGREES, whereas GET_CLOSEST_VEHICLE_NODE_WITH_HEADING outputs RADIANS."
            ),
        },
        {
            "sev": "crash_trap",
            "title": "PATH:: Skipped Cells (+0x10/+0x18, +0x18/+0x28) & alignas(16) vmovaps!",
            "native": "PATH::GET_CLOSEST_ROAD",
            "hash": "0x5A8F016DECD0AD44",
            "detail": (
                "GET_CLOSEST_ROAD skips +0x10/+0x18 (9 cells); GET_RANDOM_VEHICLE_NODE & _GET_RANDOM_WATER_NODE skip +0x18/+0x28 (8 cells). "
                "Six PATH:: out-vector natives store via aligned vmovaps — pass alignas(16) Vector3* or crash with #GP!"
            ),
        },
        {
            "sev": "crash_trap",
            "title": "PATH::_IS_ROAD_NODE_REGION_LOADED — Packed 2D Floats in Cell 0!",
            "native": "PATH::_IS_ROAD_NODE_REGION_LOADED",
            "hash": "0x37E7EAF72A7ECC79",
            "detail": (
                "Reads vmovss xmm0, [rax] AND vmovss xmm1, [rax+4] from a single 8-byte cell 0 (NOT +0x00 and +0x08). "
                "Meanwhile GET_APPROX_HEIGHT/FLOOR_FOR_POINT and ADD_NAVMESH_REQUIRED_REGION use unpacked separate cells."
            ),
        },
        {
            "sev": "abi_note",
            "title": "SCRIPT:: JOAAT32 Hashes, Lockless 2-Cell IS_THREAD_ACTIVE & GC Arg",
            "native": "SCRIPT::DOES_SCRIPT_EXIST",
            "hash": "0xA30F4C78C1697E9D",
            "detail": (
                "DOES_SCRIPT_EXIST takes u32 JOAAT32 (not string); GET_NAME_OF_SCRIPT_WITH_THIS_ID returns u32 hash [GtaThread+0x2B8]. "
                "IS_THREAD_ACTIVE is lockless & 2 cells. START_NEW_SCRIPT_WITH_NAME_HASH takes managed GC obj* at +0x08 (pass 0 from C++)."
            ),
        },
        {
            "sev": "misnamed_or_event",
            "title": "AUDIO::_IS_AUDIO_MIX_SCENE_ACTIVE -> g_bgScriptMgr & ZONE::/CUTSCENE:: Removed",
            "native": "AUDIO::_IS_AUDIO_MIX_SCENE_ACTIVE",
            "hash": "0xBF3948AADF480964",
            "detail": (
                "MISNAMED UPSTREAM: queries g_bgScriptMgr (.data:0x0AAE3B18), not audio mix scenes. "
                "Classic ZONE:: (0 natives) is replaced by g_mapZones/g_locationZoneTable; CUTSCENE:: is 100% replaced by ANIMSCENE:: (9 natives)."
            ),
        },
    ]

    weapon_enum_total = sum(v["count"] for v in weap_enums.values())
    animpostfx_resolved = sum(1 for x in animpostfx if x.get("n"))
    mod_slots_cracked = sum(1 for x in mod_slots if x["cr"])
    mod_parts_cracked = sum(1 for x in mod_parts if x["cr"])
    all_wave2_natives_count = (
        len(exp_natives) + len(radio_natives) + len(weap_natives)
        + len(player_natives) + len(perschar_natives) + len(mod_natives)
        + len(tc_natives) + len(fx_natives) + len(ipl_natives)
        + len(interior_natives) + len(object_natives) + len(propset_natives)
    )
    law_sandbox_natives_count = len(law_player_natives) + len(law_all_ns_natives) + len(sandbox_natives)
    cam_hud_streaming_natives_count = len(camera_natives) + len(hud_map_natives) + len(streaming_natives)
    veh_physics_natives_count = len(vp_live_natives) + len(vp_removed_gtav)
    inv_combat_natives_count = len(inv_natives) + len(inv_weapon_natives) + len(inv_combat_natives)
    weather_time_water_natives_count = len(wtw_weather_natives) + len(wtw_clock_natives) + len(wtw_water_natives)
    ped_flags_anims_natives_count = len(pf_natives) + len(at_natives)
    paints_cosmetics_natives_count = len(pc_natives)
    ped_spawning_natives_count = len(ps_spawn_natives) + len(ps_group_natives) + len(ps_pop_natives)
    zones_pathfind_scripts_natives_count = (
        len(zps_zone_natives) + len(zps_path_natives) + len(zps_script_natives) + len(zps_cat_natives)
    )
    all_world_natives_count = (
        all_wave2_natives_count
        + law_sandbox_natives_count
        + cam_hud_streaming_natives_count
        + veh_physics_natives_count
        + inv_combat_natives_count
        + weather_time_water_natives_count
        + ped_flags_anims_natives_count
        + paints_cosmetics_natives_count
        + ped_spawning_natives_count
        + zones_pathfind_scripts_natives_count
    )

    return {
        "schema": "vise.docs_site_world_systems.v4",
        "build": player_mods_doc.get("build", "1.0.2.1"),
        "binary": player_mods_doc.get("binary", {}).get("filename", "game_scarlett_master.exe"),
        "stats": {
            "explosion_tags": len(exp_tags),
            "explosion_dual_verified": int(exp_raw.get("dual_hash_verified_count", 0)),
            "explosion_hash_only": int(exp_raw.get("hash_only_count", 0)),
            "radio_genres": len(radio_genres),
            "radio_dual_verified": int(genre_raw.get("dual_hash_verified_count", 0)),
            "radio_hash_only": int(genre_raw.get("hash_only_count", 0)),
            "weapon_attach_points": weap_enums["eWeaponAttachPoint"]["count"],
            "damage_types": weap_enums["eDamageType"]["count"],
            "fire_types": weap_enums["eFireType"]["count"],
            "weapon_enum_entries": weapon_enum_total,
            "protagonists": len(protagonists),
            "player_swap_natives": len(player_natives),
            "perschar_natives": len(perschar_natives),
            "vehicle_mod_slots": len(mod_slots),
            "vehicle_mod_slots_cracked": mod_slots_cracked,
            "vehicle_mod_parts": len(mod_parts),
            "vehicle_mod_parts_cracked": mod_parts_cracked,
            "vehicle_mods_total": len(mod_slots) + len(mod_parts),
            "vehicle_mod_natives": len(mod_natives),
            "ped_models_verified": len(ped_models),
            "timecycle_hashes": len(timecycles),
            "animpostfx_stack_hashes": len(animpostfx),
            "animpostfx_resolved": animpostfx_resolved,
            "animpostfx_getstack_inputs": len(animpostfx_inputs),
            "animpostfx_tags": len(animpostfx_tags),
            "timecycle_natives": len(tc_natives),
            "postfx_natives": len(fx_natives),
            "ipl_natives": len(ipl_natives),
            "interior_natives": len(interior_natives),
            "object_natives": len(object_natives),
            "propset_natives": len(propset_natives),
            "verified_props_archetypes": len(verified_props),
            "max_wanted_stars": int(max_w_raw.get("max_stars", 6)),
            "law_namespace_total": int(law_ns_raw.get("total_natives", 158)),
            "dispatch_types": dispatch_count,
            "cped_c4a_fields": len(c4a_fields),
            "cped_c4a_law_flags": len(c4a_flags),
            "cincident_fields": len(cinc_fields),
            "law_wanted_natives": len(law_player_natives) + len(law_all_ns_natives),
            "sandbox_natives": len(sandbox_natives),
            "law_sandbox_natives": law_sandbox_natives_count,
            "camera_natives": len(camera_natives),
            "hud_map_natives": len(hud_map_natives),
            "streaming_natives": len(streaming_natives),
            "cam_hud_streaming_natives": cam_hud_streaming_natives_count,
            "cracked_color_blip_hashes": cracked_color_blip_count,
            "verified_cam_hashes": len(verified_cam_hashes),
            "vehicle_physics_natives": veh_physics_natives_count,
            "vehicle_physics_live": len(vp_live_natives),
            "vehicle_stubbed_noops": len(vp_stubbed_noops),
            "vehicle_classes": vp_vehicle_class_count,
            "vehicle_enum_entries": vp_enum_entry_total,
            "inventory_combat_natives": inv_combat_natives_count,
            "inventory_natives_total": int(inv_ns_counts.get("INVENTORY", 97)),
            "currency_buckets": len(inv_buckets),
            "cheat_bits": len(inv_cheat_bits),
            "weather_time_water_natives": weather_time_water_natives_count,
            "weather_natives": len(wtw_weather_natives),
            "clock_natives": len(wtw_clock_natives),
            "water_natives": len(wtw_water_natives),
            "weather_hashes_verified": len(wtw_weather_hashes),
            "ped_flags_anims_natives": ped_flags_anims_natives_count,
            "ped_script_config_flags": int(pf_tables_raw.get("ePedScriptConfigFlags", {}).get("count", 1116)),
            "combat_attributes": int(pf_tables_raw.get("eCombatAttributes", {}).get("count", 163)),
            "ragdoll_blocking_bits": int(pf_tables_raw.get("eRagdollBlockingFlags", {}).get("count", 21)),
            "ped_enum_total_capacity": pf_total_enum_capacity,
            "ped_enum_verified_entries": pf_verified_enum_entries,
            "paints_cosmetics_natives": paints_cosmetics_natives_count,
            "light_group_hashes": len(pc_light_groups),
            "cosmetic_anomalies": len(pc_traps),
            "cosmetic_enum_entries": pc_enum_entry_total,
            "ped_spawning_natives": ped_spawning_natives_count,
            "relationship_groups": len(ps_rel_groups),
            "population_globals": len(ps_globals),
            "ped_spawn_enum_entries": ps_enum_entry_total,
            "zones_pathfind_scripts_natives": zones_pathfind_scripts_natives_count,
            "zones_natives": len(zps_zone_natives),
            "pathfind_natives": len(zps_path_natives),
            "script_vm_natives": len(zps_script_natives),
            "cutscene_audio_telemetry_natives": len(zps_cat_natives),
            "verified_zone_hashes": len(zps_zone_hashes),
            "script_vm_struct_fields": zps_struct_field_count,
            "world_systems_datasets": len(WORLD_SYSTEMS_RE_PATHS),
            "deep_re_datasets": len(DEEP_RE_DATASET_PATHS),
            "wave2_natives": all_wave2_natives_count,
            "wave34_natives": law_sandbox_natives_count + cam_hud_streaming_natives_count,
            "wave45_natives": (
                veh_physics_natives_count
                + inv_combat_natives_count
                + weather_time_water_natives_count
                + ped_flags_anims_natives_count
            ),
            "wave6_natives": paints_cosmetics_natives_count + ped_spawning_natives_count,
            "wave7_natives": zones_pathfind_scripts_natives_count,
            "total_world_natives": all_world_natives_count,
        },
        "explosions_audio": {
            "explosions": {
                "valid_range": exp_raw.get("valid_id_range", [-1, 67]),
                "par_enum_rva": normalize_hex(str(exp_raw.get("par_enum_values_rva", "0x061FA8F0"))),
                "hash_table_rva": normalize_hex(str(exp_raw.get("lower_hash_table_rva", "0x061FC9D0"))),
                "bounds_proof": trim_text(str(exp_raw.get("bounds_check_proof", "")), 220),
                "migration_warning": trim_text(str(exp_raw.get("gtav_migration_warning", "")), 320),
                "tags": exp_tags,
                "natives": exp_natives,
            },
            "radio": {
                "arch": trim_text(str(radio_raw.get("architecture_summary", "")), 320),
                "enum_recipe": trim_text(str(radio_raw.get("runtime_enumeration_recipe", "")), 320),
                "genre_enum_rva": normalize_hex(str(genre_raw.get("values_table_rva", "0x061D8A10"))),
                "stations": radio_stations,
                "genres": radio_genres,
                "natives": radio_natives,
            },
            "weapons": {
                "arch": trim_text(str(weap_raw.get("architecture_summary", "")), 320),
                "recipes": {k: trim_text(str(v), 240) for k, v in weap_raw.get("runtime_enumeration_recipes", {}).items()},
                "enums": weap_enums,
                "verified_hashes": weap_verified_hashes,
                "verified_groups": weap_verified_groups,
                "natives": weap_natives,
            },
        },
        "player_mods": {
            "protagonists": protagonists,
            "traps": player_traps,
            "player_natives": player_natives,
            "perschar_natives": perschar_natives,
            "mod_slots": mod_slots,
            "mod_parts": mod_parts,
            "mod_natives": mod_natives,
            "ped_models": ped_models,
            "mod_hash_alg": str(player_mods_doc.get("binary", {}).get("mod_and_perschar_hash_algorithm", "JOAAT32")),
            "model_hash_alg": str(player_mods_doc.get("binary", {}).get("model_hash_algorithm", "MM3-64")),
        },
        "timecycles_props": {
            "hash_rules": hash_rules,
            "traps": world_traps,
            "classic_tc_removed": [str(x) for x in tc_raw.get("summary", {}).get("classic_string_natives_removed", [])],
            "timecycles": timecycles,
            "animpostfx": animpostfx,
            "animpostfx_inputs": animpostfx_inputs,
            "animpostfx_tags": animpostfx_tags,
            "timecycle_natives": tc_natives,
            "postfx_natives": fx_natives,
            "interiors": {
                "ipl_hash_alg": str(ipl_sum.get("ipl_hash_algorithm", "")),
                "mlo_hash_alg": str(ipl_sum.get("interior_mlo_name_hash_algorithm", "")),
                "entity_set_alg": str(ipl_sum.get("interior_entity_set_hash_algorithm", "")),
                "refresh_removed": bool(ipl_sum.get("refresh_interior_removed", True)),
                "coordinates_note": trim_text(str(ipl_raw.get("coordinates_note", "")), 260),
                "entity_sets": ipl_entity_sets,
                "ipl_natives": ipl_natives,
                "interior_natives": interior_natives,
            },
            "props": {
                "model_hash_alg": str(props_sum.get("object_model_hash_algorithm", "")),
                "propset_hash_alg": str(props_sum.get("propset_hash_algorithm", "")),
                "verified_items": verified_props,
                "object_natives": object_natives,
                "propset_natives": propset_natives,
            },
        },
        "law_sandbox": {
            "max_wanted": {
                "max_stars": int(max_w_raw.get("max_stars", 6)),
                "star_range": max_w_raw.get("star_range", [0, 6]),
                "clamp_rva": normalize_hex(str(max_w_raw.get("clamp_function_rva", "0x03E960C0"))),
                "clamp_insn": str(max_w_raw.get("clamp_instructions", "")),
                "score_rva": normalize_hex(str(max_w_raw.get("score_to_level_rva", "0x009B1490"))),
                "core_rva": normalize_hex(str(max_w_raw.get("set_wanted_core_rva", "0x02367480"))),
                "parenum_rva": normalize_hex(str(max_w_raw.get("parenum_values_rva", "0x061BFFB0"))),
                "auto_raises": trim_text(str(max_w_raw.get("auto_raises_max_wanted_level", "")), 200),
            },
            "law_ns_total": int(law_ns_raw.get("total_natives", 158)),
            "traps": law_traps,
            "enums": law_enums,
            "cped_c4a": {
                "tag": str(c4a_raw.get("component_tag", "CPedECS_C4A")),
                "domain_tag": normalize_hex(str(c4a_raw.get("domain_tag", "0x60000"))),
                "local_id": normalize_hex(str(c4a_raw.get("local_component_id", "0x4A"))),
                "getters": [normalize_hex(str(g)) for g in c4a_raw.get("getters", [])],
                "pool_getter": normalize_hex(str(c4a_raw.get("pool_index_getter", "0x007E0720"))),
                "presence": normalize_hex(str(c4a_raw.get("presence_check", "0x04FD55E0"))),
                "fields": c4a_fields,
                "law_flags": c4a_flags,
            },
            "cincident": {
                "pool_rva": normalize_hex(str(cinc_raw.get("pool_global_rva", "0x0A02CEB8"))),
                "by_id_rva": normalize_hex(str(cinc_raw.get("lookup_by_id_rva", "0x01397390"))),
                "by_handle_rva": normalize_hex(str(cinc_raw.get("lookup_by_handle_rva", "0x052FB8A0"))),
                "fields": cinc_fields,
            },
            "globals": law_globals,
            "removed_gtav": law_removed_gtav,
            "player_wanted_natives": law_player_natives,
            "law_natives": law_all_ns_natives,
            "sandbox_natives": sandbox_natives,
        },
        "cam_hud_streaming": {
            "hash_widths": [
                [str(k), str(v)]
                for k, v in chs_bin.get("hash_widths", {}).items()
            ],
            "camera_summary": {
                "cam_ns_count": sum(int(v) for v in cam_sum.get("namespaces", {}).values()),
                "rot_verdict": trim_text(str(cam_sum.get("rotation_unit_verdict", "")), 220),
                "fov_verdict": trim_text(str(cam_sum.get("fov_unit_verdict", "")), 220),
                "handle_bytes": int(cam_sum.get("cam_handle_width_bytes", 4)),
                "res_type": str(cam_sum.get("cam_script_resource_type", "0x12")),
                "tile_packing": trim_text(str(cam_int.get("world_tile_coord_packing", "")), 220),
                "m2e_rva": normalize_hex(str(cam_sum.get("rot_order_support", {}).get("matrix_to_euler_rva", "0x01B4F1D0"))),
                "e2m_rva": normalize_hex(str(cam_sum.get("rot_order_support", {}).get("euler_to_matrix_rva", "0x01B3AEA0"))),
                "pool_va": normalize_hex(str(cam_int.get("g_camPool_ptr_va", "0x149A631F0"))),
            },
            "hud_summary": {
                "map_ns_count": int(hud_sum.get("namespaces", {}).get("MAP", 76)),
                "hud_ns_count": int(hud_sum.get("namespaces", {}).get("HUD", 192)),
                "handle_bytes": int(hud_sum.get("blip_handle_width_bytes", 4)),
                "res_type": str(hud_sum.get("blip_script_resource_type", "0x10")),
                "waypoint_verdict": trim_text(str(hud_sum.get("waypoint_lookup_verdict", "")), 260),
                "blip_arch": trim_text(str(hud_sum.get("blip_style_and_color_architecture", "")), 260),
                "waypoint_va": normalize_hex(str(hud_int.get("g_waypointMgr_ptr_va", "0x1474FC268"))),
                "minimap_va": normalize_hex(str(hud_int.get("g_minimapMgr_ptr_va", "0x1474FC260"))),
                "blip_pool_va": normalize_hex(str(hud_int.get("g_blipPool_ptr_va", "0x147BC6828"))),
            },
            "streaming_summary": {
                "ns_count": int(str_sum.get("namespace_count", 120)),
                "model_verdict": trim_text(str(str_sum.get("model_hash_width_verdict", "")), 220),
                "vec3_verdict": trim_text(str(str_sum.get("packed_vec3_verdict", "")), 240),
                "res_type": str(str_int.get("model_script_resource_type", "0x0F")),
                "switch_guard": normalize_hex(str(str_int.get("playerSwitchGuard_rva", "0x051ED070"))),
                "focus_va": normalize_hex(str(str_int.get("g_streamingFocus_va", "0x14AB56F20"))),
            },
            "traps": chs_traps,
            "cracked_hashes": cracked_color_blip,
            "cam_hashes": verified_cam_hashes,
            "rdata_strings": rdata_hud_strings,
            "uncracked_hashes": uncracked_hud_hashes,
            "safe_teleport_recipe": [trim_text(str(s), 260) for s in str_raw.get("safe_teleport_sequence", [])],
            "removed_gtav": chs_removed_gtav,
            "camera_natives": camera_natives,
            "hud_map_natives": hud_map_natives,
            "streaming_natives": streaming_natives,
        },
        "vehicle_physics": {
            "summary": {
                "profile_total": int(vp_sum.get("total_vehicle_natives_in_profile", 699)),
                "audited": int(vp_sum.get("audited_entries", 90)),
                "active": int(vp_sum.get("active_audited", 80)),
                "stubbed_total": int(vp_sum.get("total_true_stubbed_noops_across_all_699_vehicle_natives", 5)),
                "classes": vp_vehicle_class_count,
            },
            "traps": vp_traps,
            "natives": vp_live_natives,
            "stubbed_noops": vp_stubbed_noops,
            "removed_gtav": vp_removed_gtav,
            "enums": vp_enums,
            "layouts": vp_layouts,
            "lookups": vp_lookups,
        },
        "inventory_combat": {
            "summary": {
                "inv_total": int(inv_ns_counts.get("INVENTORY", 97)),
                "money_total": int(inv_ns_counts.get("MONEY", 0)),
                "weapon_total": int(inv_ns_counts.get("WEAPON", 169)),
                "currency_hash": normalize_hex(str(inv_money.get("currency_item", {}).get("hash", "0x7C407083"))),
                "currency_name": str(inv_money.get("currency_item", {}).get("name", "CURRENCY_CASH")),
                "anti_tamper": trim_text(str(inv_combat.get("player_cheat_bitfield", {}).get("anti_tamper_warning", "")), 220),
                "cheat_decode": str(inv_combat.get("player_cheat_bitfield", {}).get("decode_formula", "")),
            },
            "traps": inv_traps,
            "carry_limits": carry_fields,
            "slot_hashes": inv_slots,
            "currency_buckets": inv_buckets,
            "cheat_bits": inv_cheat_bits,
            "damage_fields": inv_dmg_fields,
            "removed_gtav": inv_removed,
            "inventory_natives": inv_natives,
            "weapon_natives": inv_weapon_natives,
            "combat_natives": inv_combat_natives,
        },
        "weather_time_water": {
            "summary": {
                "weather_abi": trim_text(str(ww_sum.get("weather_parameter_abi", "")), 180),
                "ms_per_min": int(ck_sum.get("default_ms_per_game_minute", 5000)),
                "day_real_min": int(ck_sum.get("default_day_length_real_minutes", 120)),
                "date_range": str(ck_sum.get("valid_date_range", "1970-01-01 to 2499-12-31")),
                "night_rule": str(ck_sum.get("night_time_threshold", "")),
                "cweather_va": normalize_hex(str(cweather.get("base_va", "0x0"))),
                "cclock_va": normalize_hex(str(cclock.get("datetime_va", "0x0"))),
                "water_offset_rva": normalize_hex(str(cwater.get("OverrideOceanBeaufortScale_rva", "0x0"))),
            },
            "traps": wtw_traps,
            "weather_hashes": wtw_weather_hashes,
            "weather_natives": wtw_weather_natives,
            "clock_natives": wtw_clock_natives,
            "water_natives": wtw_water_natives,
            "removed_gtav": wtw_removed,
        },
        "ped_flags_anims": {
            "summary": {
                "script_flags": int(pf_tables_raw.get("ePedScriptConfigFlags", {}).get("count", 1116)),
                "combat_attrs": int(pf_tables_raw.get("eCombatAttributes", {}).get("count", 163)),
                "ragdoll_bits": int(pf_tables_raw.get("eRagdollBlockingFlags", {}).get("count", 21)),
                "driving_flags": int(pf_tables_raw.get("eDrivingFlags", {}).get("count", 31)),
                "default_wander_mask": str(pf_tables_raw.get("eDrivingFlags", {}).get("default_wander_mask", "0x00104083")),
            },
            "traps": pf_traps,
            "enums": pf_enum_summaries,
            "ecs": pf_ecs_list,
            "ped_natives": pf_natives,
            "anim_natives": at_natives,
            "removed_gtav": pf_removed,
        },
        "paints_cosmetics": {
            "summary": {
                "audited": int(pc_sum.get("cosmetic_natives_audited", len(pc_natives))),
                "removed_count": int(pc_sum.get("classic_gtav_cosmetic_natives_removed", len(pc_removed))),
                "anomalies": int(pc_sum.get("critical_anomalies_found", len(pc_traps))),
                "paint_xrefs": int(pc_sum.get("paint_catalog_xrefs", 23)),
                "mod_traits": int(pc_sum.get("mod_component_traits_discovered", 126)),
                "light_groups": len(pc_light_groups),
                "paint_catalog_rva": "0x0A922F70",
                "plate_set_rva": normalize_hex(str(cplate_raw.get("set_text_rva", "0x038A34C0"))),
                "plate_get_rva": normalize_hex(str(cplate_raw.get("get_text_rva", "0x012941F0"))),
                "plate_max_chars": int(cplate_raw.get("max_chars", 8)),
            },
            "traps": pc_traps,
            "natives": pc_natives,
            "light_groups": pc_light_groups,
            "paint_slots": pc_paint_slots,
            "mod_traits": pc_mod_traits,
            "catalogs": pc_catalogs,
            "structs": pc_structs,
            "enums": pc_enums,
            "removed_gtav": pc_removed,
        },
        "ped_spawning": {
            "summary": {
                "spawn_natives": len(ps_spawn_natives),
                "group_natives": len(ps_group_natives),
                "pop_natives": len(ps_pop_natives),
                "rel_groups": len(ps_rel_groups),
                "pop_globals": len(ps_globals),
                "max_group_members": int(ps_grp_arch.get("ped_group_max_members", 19)),
                "never_leaves_flag": int(ps_grp_arch.get("never_leaves_group_flag", {}).get("id", 222)),
                "heading_units": str(ps_spawn_arch.get("heading_units", "RADIANS (-pi, +pi]")),
                "async_mgr_rva": normalize_hex(str(ps_spawn_arch.get("async_ped_manager_global", "0x0AAD3CD0"))),
                "veh_cap_rva": "0x0A4A7D1C",
            },
            "traps": ps_traps,
            "spawn_natives": ps_spawn_natives,
            "group_natives": ps_group_natives,
            "pop_natives": ps_pop_natives,
            "rel_groups": ps_rel_groups,
            "enums": ps_enums,
            "globals": ps_globals,
            "removed_gtav": ps_removed,
        },
        "zones_pathfind_scripts": {
            "summary": {
                "zones_natives": len(zps_zone_natives),
                "pathfind_natives": len(zps_path_natives),
                "script_vm_natives": len(zps_script_natives),
                "cutscene_audio_natives": len(zps_cat_natives),
                "zone_hashes": len(zps_zone_hashes),
                "vm_struct_fields": zps_struct_field_count,
                "globals_count": len(zps_globals),
                "removed_count": len(zps_removed),
                "vise_hook_rva": str(zps_script_sec.get("summary", {}).get("vise_hook_rva", "0x03DE2550")),
                "g_map_zones_va": str(zps_zones_sec.get("engine_internals", {}).get("g_mapZones_items_ptr_va", "0x14A9EC5A8")),
                "g_pathfind_va": str(zps_path_sec.get("engine_internals", {}).get("g_pathFind_ptr_va", "0x14A9E88C0")),
                "path_ns_total": int(zps_path_sec.get("summary", {}).get("total_natives_in_namespace", 88)),
            },
            "traps": zps_traps,
            "zone_natives": zps_zone_natives,
            "path_natives": zps_path_natives,
            "script_natives": zps_script_natives,
            "cat_natives": zps_cat_natives,
            "zone_hashes": zps_zone_hashes,
            "layouts": zps_layouts,
            "globals": zps_globals,
            "removed_gtav": zps_removed,
        },
    }


RELEASE_TAG_RE = re.compile(r"^v(\d+)\.(\d+)\.(\d+)$")


def collect_release_metadata(releases_dir: Path) -> dict[str, Any]:
    """Discover stable VISE release notes from docs/releases/vX.Y.Z.md."""
    found: list[tuple[tuple[int, int, int], str, Path]] = []
    if releases_dir.is_dir():
        for fp in releases_dir.glob("v*.md"):
            m = RELEASE_TAG_RE.fullmatch(fp.stem)
            if not m:
                continue
            ver_tuple = (int(m.group(1)), int(m.group(2)), int(m.group(3)))
            found.append((ver_tuple, fp.stem, fp))
    found.sort(key=lambda item: item[0])
    if not found:
        raise ValueError(f"No stable release notes (vX.Y.Z.md) found in {releases_dir}")
    latest_ver, latest_path = found[-1][1], found[-1][2]
    return {
        "latest": latest_ver,
        "notes": latest_path.relative_to(REPO_ROOT).as_posix(),
        "versions": [ver for _, ver, _ in found],
    }


def collect_docs_metadata(repo_root: Path) -> dict[str, Any]:
    """Index key v0.3.2 GameUI, VISE::_ADD_TEXT_MESSAGE, and RE documentation paths."""
    cookbook_text = LUAU_COOKBOOK_DOC.read_text(encoding="utf-8")
    add_text_documented = "VISE::_ADD_TEXT_MESSAGE" in cookbook_text
    if not add_text_documented:
        raise ValueError("VISE::_ADD_TEXT_MESSAGE is not documented in docs/luau-cookbook.md")
    re_deep_json_files = sorted(RE_DEEP_DIR.glob("*.json"))
    guides_count = len(list((repo_root / "docs").glob("*.md")))
    return {
        "guides_count": guides_count,
        "re_deep_json_files": len(re_deep_json_files),
        "game_ui": {
            "framework": GAME_UI_FRAMEWORK_DOC.relative_to(repo_root).as_posix(),
            "native_bridge": GAME_UI_BRIDGE_DOC.relative_to(repo_root).as_posix(),
            "demo": GAME_UI_DEMO_DOC.relative_to(repo_root).as_posix(),
        },
        "phone_text_messages": {
            "native": "VISE::_ADD_TEXT_MESSAGE",
            "doc": LUAU_COOKBOOK_DOC.relative_to(repo_root).as_posix(),
            "documented": add_text_documented,
        },
    }


def build_promotion_summary(
    promo_doc: dict[str, Any],
    expected_discovered_total: int,
) -> dict[str, Any]:
    """Validate docs/re-deep/promotion-candidates-v0.3.json and return compact summary."""
    candidates = promo_doc.get("candidates", [])
    if not isinstance(candidates, list) or not candidates:
        raise ValueError("promotion-candidates-v0.3.json contains no candidates")
    seen: set[str] = set()
    for c in candidates:
        h = normalize_hex(str(c.get("hash", "")))
        if h in seen:
            raise ValueError(f"Duplicate hash in promotion-candidates-v0.3.json: {h}")
        seen.add(h)
    if len(candidates) != expected_discovered_total:
        raise ValueError(
            f"promotion-candidates-v0.3.json has {len(candidates)} candidates, "
            f"expected {expected_discovered_total} matching Pass 1-3 discoveries"
        )
    summary = promo_doc.get("summary", {})
    return {
        "schema": str(promo_doc.get("schema", "vise.promotion_candidates.v1")),
        "bundle_version": str(promo_doc.get("bundle_version", "0.3")),
        "total": len(candidates),
        "namespaces": int(summary.get("namespaces_covered", 0)),
        "by_tier": summary.get("by_tier", {}),
        "ragetools_abi_patched_overlap": int(summary.get("ragetools_abi_patched_overlap", 0)),
    }


def build_meta_payload(
    natives_payload: dict[str, Any],
    assets_payload: dict[str, Any],
    ecs_payload: dict[str, Any],
    world_payload: dict[str, Any],
    release_meta: dict[str, Any],
    docs_meta: dict[str, Any],
    promotion_meta: dict[str, Any],
) -> dict[str, Any]:
    return {
        "schema": "vise.docs_site_meta.v1",
        "build": natives_payload.get("build", "1.0.2.1"),
        "binary": natives_payload.get("binary", "game_scarlett_master.exe"),
        "image_base": natives_payload.get("image_base", "0x140000000"),
        "release": release_meta,
        "docs": docs_meta,
        "promotion_candidates": promotion_meta,
        "natives": natives_payload["stats"],
        "assets": assets_payload["stats"],
        "ecs": ecs_payload["summary"],
        "world_systems": world_payload["stats"],
    }


def collect_source_assets() -> dict[str, Path]:
    assets: dict[str, Path] = {}
    for src_dir in ASSET_SOURCE_DIRS:
        if not src_dir.is_dir():
            continue
        for p in sorted(src_dir.iterdir()):
            if p.is_file() and p.suffix.lower() in IMAGE_EXTS:
                assets[p.name] = p
    return assets


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def serialize_compact(payload: dict[str, Any]) -> bytes:
    return (json.dumps(payload, ensure_ascii=False, separators=(",", ":")) + "\n").encode("utf-8")


def run_build(check_only: bool) -> int:
    required_inputs = [
        ("native catalog", NATIVES_PATH),
        ("ABI patches catalog", PATCHES_PATH),
        ("unnamed native discoveries (Pass 1)", DISCOVERIES_PATH),
        ("unnamed native discoveries (Pass 2)", DISCOVERIES_PASS2_PATH),
        ("unnamed native discoveries (Pass 3)", DISCOVERIES_PASS3_PATH),
        ("Scarlett RE assets catalog", ASSETS_RE_PATH),
        ("ECS components catalog", ECS_RE_PATH),
        ("player swap & vehicle mods catalog", PLAYER_MODS_RE_PATH),
        ("explosions, radio & weapon enums catalog", EXPLOSIONS_RADIO_RE_PATH),
        ("interiors, props & timecycles catalog", INTERIORS_PROPS_RE_PATH),
        ("law, wanted & sandbox catalog", LAW_PEDS_RE_PATH),
        ("camera, HUD & streaming catalog", CAM_HUD_STREAMING_RE_PATH),
        ("vehicle physics & controls catalog", VEHICLE_PHYSICS_RE_PATH),
        ("inventory, weapons & combat catalog", INVENTORY_COMBAT_RE_PATH),
        ("weather, clock & water catalog", WEATHER_TIME_WATER_RE_PATH),
        ("ped flags, anims & tasks catalog", PED_FLAGS_ANIMS_RE_PATH),
        ("vehicle paints, plates, lights & cosmetics catalog", VEHICLE_PAINTS_RE_PATH),
        ("ped spawning, groups & population catalog", PED_SPAWNING_RE_PATH),
        ("zones, pathfinding & script VM catalog", ZONES_PATHFIND_SCRIPTS_RE_PATH),
        ("promotion candidates bundle", PROMOTION_CANDIDATES_PATH),
        ("GameUI framework guide", GAME_UI_FRAMEWORK_DOC),
        ("GameUI native bridge guide", GAME_UI_BRIDGE_DOC),
        ("GameUI demo guide", GAME_UI_DEMO_DOC),
        ("Luau cookbook", LUAU_COOKBOOK_DOC),
        ("trainer weapon catalog", TRAINER_CPP_PATH),
        ("Leonida landmarks catalog", LANDMARKS_HPP_PATH),
    ]
    for label, path in required_inputs:
        if not path.is_file():
            print(f"ERROR: Missing {label}: {path}", file=sys.stderr)
            return 1

    natives_doc = json.loads(NATIVES_PATH.read_text(encoding="utf-8"))
    patches_doc = json.loads(PATCHES_PATH.read_text(encoding="utf-8"))
    discoveries_doc = json.loads(DISCOVERIES_PATH.read_text(encoding="utf-8"))
    discoveries_pass2_doc = json.loads(DISCOVERIES_PASS2_PATH.read_text(encoding="utf-8"))
    discoveries_pass3_doc = json.loads(DISCOVERIES_PASS3_PATH.read_text(encoding="utf-8"))
    assets_re_doc = json.loads(ASSETS_RE_PATH.read_text(encoding="utf-8"))
    ecs_re_doc = json.loads(ECS_RE_PATH.read_text(encoding="utf-8"))
    player_mods_doc = json.loads(PLAYER_MODS_RE_PATH.read_text(encoding="utf-8"))
    explosions_radio_doc = json.loads(EXPLOSIONS_RADIO_RE_PATH.read_text(encoding="utf-8"))
    interiors_props_doc = json.loads(INTERIORS_PROPS_RE_PATH.read_text(encoding="utf-8"))
    law_peds_doc = json.loads(LAW_PEDS_RE_PATH.read_text(encoding="utf-8"))
    cam_hud_doc = json.loads(CAM_HUD_STREAMING_RE_PATH.read_text(encoding="utf-8"))
    veh_physics_doc = json.loads(VEHICLE_PHYSICS_RE_PATH.read_text(encoding="utf-8"))
    inv_combat_doc = json.loads(INVENTORY_COMBAT_RE_PATH.read_text(encoding="utf-8"))
    weather_doc = json.loads(WEATHER_TIME_WATER_RE_PATH.read_text(encoding="utf-8"))
    ped_flags_doc = json.loads(PED_FLAGS_ANIMS_RE_PATH.read_text(encoding="utf-8"))
    veh_paints_doc = json.loads(VEHICLE_PAINTS_RE_PATH.read_text(encoding="utf-8"))
    ped_spawning_doc = json.loads(PED_SPAWNING_RE_PATH.read_text(encoding="utf-8"))
    zones_pathfind_doc = json.loads(ZONES_PATHFIND_SCRIPTS_RE_PATH.read_text(encoding="utf-8"))
    promo_candidates_doc = json.loads(PROMOTION_CANDIDATES_PATH.read_text(encoding="utf-8"))
    indexed_re_deep = {p.resolve() for p in INDEXED_RE_DEEP_JSON_PATHS}
    unindexed_re_deep = sorted(
        p.name for p in RE_DEEP_DIR.glob("*.json") if p.resolve() not in indexed_re_deep
    )
    if unindexed_re_deep:
        print(
            f"ERROR: Unindexed docs/re-deep/*.json file(s) not wired into build-docs-site.py: "
            f"{', '.join(unindexed_re_deep)}",
            file=sys.stderr,
        )
        return 1
    trainer_cpp_text = TRAINER_CPP_PATH.read_text(encoding="utf-8")
    landmarks_hpp_text = LANDMARKS_HPP_PATH.read_text(encoding="utf-8")

    deep_re_notes = build_deep_re_notes_map(
        natives_doc,
        law_peds_doc,
        cam_hud_doc,
        veh_physics_doc,
        inv_combat_doc,
        weather_doc,
        ped_flags_doc,
        veh_paints_doc,
        ped_spawning_doc,
        zones_pathfind_doc,
    )
    natives_payload = build_index_payload(
        natives_doc,
        patches_doc,
        discoveries_doc,
        deep_re_notes,
        discoveries_pass2_doc=discoveries_pass2_doc,
        discoveries_pass3_doc=discoveries_pass3_doc,
        ecs_re_doc=ecs_re_doc,
    )
    assets_payload = build_assets_payload(assets_re_doc, trainer_cpp_text, landmarks_hpp_text)
    ecs_payload = build_ecs_payload(ecs_re_doc)
    world_payload = build_world_systems_payload(
        natives_doc,
        player_mods_doc,
        explosions_radio_doc,
        interiors_props_doc,
        law_peds_doc,
        cam_hud_doc,
        veh_physics_doc,
        inv_combat_doc,
        weather_doc,
        ped_flags_doc,
        veh_paints_doc,
        ped_spawning_doc,
        zones_pathfind_doc,
    )
    release_meta = collect_release_metadata(RELEASES_DIR)
    docs_meta = collect_docs_metadata(REPO_ROOT)
    promotion_meta = build_promotion_summary(
        promo_candidates_doc,
        expected_discovered_total=int(natives_payload["stats"]["discovered_total"]),
    )
    meta_payload = build_meta_payload(
        natives_payload,
        assets_payload,
        ecs_payload,
        world_payload,
        release_meta=release_meta,
        docs_meta=docs_meta,
        promotion_meta=promotion_meta,
    )

    natives_bytes = serialize_compact(natives_payload)
    assets_bytes = serialize_compact(assets_payload)
    ecs_bytes = serialize_compact(ecs_payload)
    world_bytes = serialize_compact(world_payload)
    meta_bytes = serialize_compact(meta_payload)

    budgets = [
        (INDEX_OUT_PATH, natives_bytes, MAX_NATIVES_INDEX_BYTES),
        (ASSETS_OUT_PATH, assets_bytes, MAX_ASSETS_INDEX_BYTES),
        (ECS_OUT_PATH, ecs_bytes, MAX_ECS_INDEX_BYTES),
        (WORLD_SYSTEMS_OUT_PATH, world_bytes, MAX_WORLD_SYSTEMS_BYTES),
        (META_OUT_PATH, meta_bytes, MAX_META_BYTES),
    ]
    for out_path, data_bytes, limit in budgets:
        if len(data_bytes) >= limit:
            print(
                f"ERROR: Generated {out_path.relative_to(REPO_ROOT)} size {len(data_bytes):,} bytes "
                f"exceeds budget ({limit:,} bytes).",
                file=sys.stderr,
            )
            return 1

    total_data_bytes = sum(len(b) for _, b, _ in budgets)
    if total_data_bytes >= MAX_TOTAL_DATA_BYTES:
        print(
            f"ERROR: Combined site/data/*.json size {total_data_bytes:,} bytes exceeds "
            f"budget ({MAX_TOTAL_DATA_BYTES:,} bytes).",
            file=sys.stderr,
        )
        return 1

    source_assets = collect_source_assets()
    errors: list[str] = []

    if check_only:
        for out_path, expected_bytes, _limit in budgets:
            if not out_path.is_file():
                errors.append(f"Missing generated index: {out_path.relative_to(REPO_ROOT)}")
            else:
                existing = out_path.read_bytes().replace(b"\r\n", b"\n")
                if existing != expected_bytes:
                    errors.append(
                        f"Stale index: {out_path.relative_to(REPO_ROOT)} "
                        "(re-run `python scripts/build-docs-site.py`)"
                    )

        for name, src in sorted(source_assets.items()):
            dst = ASSETS_OUT_DIR / name
            if not dst.is_file():
                errors.append(f"Missing synced asset: {dst.relative_to(REPO_ROOT)}")
            elif sha256_bytes(dst.read_bytes()) != sha256_bytes(src.read_bytes()):
                errors.append(
                    f"Stale asset: {dst.relative_to(REPO_ROOT)} differs from {src.relative_to(REPO_ROOT)}"
                )

        if ASSETS_OUT_DIR.is_dir():
            for existing_asset in sorted(ASSETS_OUT_DIR.iterdir()):
                if existing_asset.is_file() and existing_asset.name not in source_assets:
                    errors.append(
                        f"Orphaned asset: {existing_asset.relative_to(REPO_ROOT)} "
                        "(re-run `python scripts/build-docs-site.py`)"
                    )

        for required in ("index.html", "styles.css", "app.js"):
            req_path = SITE_DIR / required
            if not req_path.is_file():
                errors.append(f"Missing portal file: {req_path.relative_to(REPO_ROOT)}")

        if errors:
            for err in errors:
                print(f"CHECK FAILED: {err}", file=sys.stderr)
            return 1

        nstats = natives_payload["stats"]
        astats = assets_payload["stats"]
        estats = ecs_payload["summary"]
        wstats = world_payload["stats"]
        print(
            f"OK: site/data/*.json verified ({release_meta['latest']}, "
            f"re_deep_json={docs_meta['re_deep_json_files']}, "
            f"natives={nstats['total']:,}, discovered={nstats['discovered_total']} "
            f"[{nstats['discovered_high']}H/{nstats['discovered_medium']}M], "
            f"vehicles={astats['vehicles']}, weapons={astats['weapons']}, landmarks={astats['landmarks']}, "
            f"ecs={estats['fixed_domain_unique']}+{estats['global_polymorphic_unique']}, "
            f"world=[exp={wstats['explosion_tags']}, radio={wstats['radio_genres']}, "
            f"weap_enums={wstats['weapon_enum_entries']}, mods={wstats['vehicle_mods_total']}, "
            f"tc={wstats['timecycle_hashes']}, postfx={wstats['animpostfx_stack_hashes']}, "
            f"law={wstats['law_sandbox_natives']}, cam_hud_str={wstats['cam_hud_streaming_natives']}, "
            f"veh={wstats['vehicle_physics_natives']}, inv={wstats['inventory_combat_natives']}, "
            f"wtw={wstats['weather_time_water_natives']}, ped_flags={wstats['ped_flags_anims_natives']}, "
            f"paints={wstats['paints_cosmetics_natives']}, ped_spawn={wstats['ped_spawning_natives']}, "
            f"zps={wstats['zones_pathfind_scripts_natives']}, "
            f"deep_natives={wstats['total_world_natives']}]; "
            f"sizes: natives={len(natives_bytes) / 1024:.1f} KiB, "
            f"assets={len(assets_bytes) / 1024:.1f} KiB, "
            f"ecs={len(ecs_bytes) / 1024:.1f} KiB, "
            f"world={len(world_bytes) / 1024:.1f} KiB, "
            f"meta={len(meta_bytes) / 1024:.1f} KiB, "
            f"total={total_data_bytes / 1024:.1f} KiB) + "
            f"{len(source_assets)} assets up-to-date."
        )
        return 0

    DATA_DIR.mkdir(parents=True, exist_ok=True)
    for out_path, data_bytes, _limit in budgets:
        out_path.write_bytes(data_bytes)

    ASSETS_OUT_DIR.mkdir(parents=True, exist_ok=True)
    removed_orphans = 0
    for existing_asset in sorted(ASSETS_OUT_DIR.iterdir()):
        if existing_asset.is_file() and existing_asset.name not in source_assets:
            existing_asset.unlink()
            removed_orphans += 1
    for name, src in sorted(source_assets.items()):
        dst = ASSETS_OUT_DIR / name
        if not dst.is_file() or sha256_bytes(dst.read_bytes()) != sha256_bytes(src.read_bytes()):
            shutil.copyfile(src, dst)

    nstats = natives_payload["stats"]
    astats = assets_payload["stats"]
    estats = ecs_payload["summary"]
    wstats = world_payload["stats"]
    print(
        f"Built {INDEX_OUT_PATH.relative_to(REPO_ROOT)}: "
        f"{nstats['total']:,} natives across {nstats['namespaces']} namespaces "
        f"({nstats['discovered_total']} newly discovered [{nstats['discovered_high']} HIGH / "
        f"{nstats['discovered_medium']} MEDIUM], {nstats['abi_patches']:,} ABI diffs, "
        f"{nstats['crash_hazards']} crash hazards, {nstats['noops']} NOOPs) "
        f"[{len(natives_bytes) / 1024:.1f} KiB]."
    )
    print(
        f"Built {ASSETS_OUT_PATH.relative_to(REPO_ROOT)}: "
        f"{astats['vehicles']} vehicles ({astats['vehicles_binary_verified']} binary-verified across "
        f"{astats['vehicle_categories']} classes), {astats['weapons']} weapons, "
        f"{astats['landmarks']} Leonida landmarks [{len(assets_bytes) / 1024:.1f} KiB]."
    )
    print(
        f"Built {ECS_OUT_PATH.relative_to(REPO_ROOT)}: "
        f"{estats['fixed_domain_unique']} fixed-domain + {estats['global_polymorphic_unique']} global "
        f"polymorphic ECS components ({estats['natives_touching_ecs']:,} touching natives, "
        f"{estats['observed_struct_fields']:,} observed fields) [{len(ecs_bytes) / 1024:.1f} KiB]."
    )
    print(
        f"Built {WORLD_SYSTEMS_OUT_PATH.relative_to(REPO_ROOT)}: "
        f"{wstats['explosion_tags']} explosion tags, {wstats['radio_genres']} radio genres, "
        f"{wstats['weapon_enum_entries']} weapon enums, {wstats['vehicle_mods_total']} vehicle mods, "
        f"{wstats['timecycle_hashes']} timecycles, {wstats['animpostfx_stack_hashes']} AnimPostFX stacks, "
        f"{wstats['max_wanted_stars']}-star law/sandbox ({wstats['law_sandbox_natives']} natives), "
        f"cam/HUD/streaming ({wstats['cam_hud_streaming_natives']} natives), "
        f"vehicles ({wstats['vehicle_physics_natives']}), inv/combat ({wstats['inventory_combat_natives']}), "
        f"weather/clock/water ({wstats['weather_time_water_natives']}), ped-flags/anims ({wstats['ped_flags_anims_natives']}), "
        f"paints/lights ({wstats['paints_cosmetics_natives']}), ped-spawn/pop ({wstats['ped_spawning_natives']}), "
        f"zones/path/vm ({wstats['zones_pathfind_scripts_natives']}), "
        f"{wstats['total_world_natives']} total deep-disassembled natives [{len(world_bytes) / 1024:.1f} KiB]."
    )
    print(
        f"Built {META_OUT_PATH.relative_to(REPO_ROOT)}: "
        f"unified 1.0.2.1 portal metadata [{len(meta_bytes) / 1024:.1f} KiB]."
    )
    orphan_note = f" (removed {removed_orphans} orphaned)" if removed_orphans else ""
    print(
        f"Combined site/data/*.json: {total_data_bytes / 1024:.1f} KiB "
        f"(budget: {MAX_TOTAL_DATA_BYTES / 1024:.0f} KiB). "
        f"Synced {len(source_assets)} showcase assets into {ASSETS_OUT_DIR.relative_to(REPO_ROOT)}/{orphan_note}."
    )
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Build or validate the VISE static portal data indexes and assets."
    )
    parser.add_argument(
        "--check",
        action="store_true",
        help="Validate that site/data/*.json and site/assets/ are up to date without writing.",
    )
    args = parser.parse_args()
    return run_build(check_only=args.check)


if __name__ == "__main__":
    raise SystemExit(main())
