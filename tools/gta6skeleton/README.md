# gta6skeleton — pull the retail humanoid rig out of `packs.rpf`

Reads a GTA VI (RAGE9, Xbox 1.0.2.1) archive **without the TOC**: the RPF9 table of contents is
encrypted and RSA-signed, so nothing here touches it. Resources are located by content instead, which
is why the tool starts with a scan instead of a path lookup.

## Run

```
python -I gta6_rig.py <packs.rpf> --list                    # scan once (~1 min), cache the result
python -I gta6_rig.py <packs.rpf> --resource ambient_malebody.#ft --out out/jason_malebody
python -I gta6_rig.py <packs.rpf> --name-offset 0x454E8CA0 --out out/jason_malebody
python export_rig_view.py out/jason_malebody.json           # + .obj and preview PNGs
```

Use a real Python for `export_rig_view.py` (numpy): on this machine that is the bundled
`…\dsh-runtimes\…\python\python.exe` (3.12). `gta6_rig.py` itself is 3.8-compatible and stdlib-only.

## What the format turned out to be

| piece | finding |
| --- | --- |
| name block | A zlib page holding one NUL-separated run of names ending in `skel\0`. Hashing them with joaat32 gives the hash→name dictionary (`SKEL_ROOT` = `0x6686685C`), so the block is self-checking. |
| instance table | Follows in the graphics pages, 0x50 bytes per bone, topologically sorted: `rotation@0x00` · `translation@0x10` · `joaat32@0x1C` · `scale@0x20` · `name@0x30` · `parent@0x46` · `own index@0x4C`. |
| locating it | The graphics page is **zlib-compressed** (the 131,072-byte page for `ambient_femalebody_upper_nohead` is 57,250 bytes on disk), so the table has to be found inside the inflated page. Signature: `u16 @ rec+0x4C == own index` plus every `+0x1C` hash resolving to a name. |
| matrices | Only local TRS is stored. Default pose == bind pose, so the composed world matrix *is* the bind matrix and the inverse-bind matrices exported to glTF are exact rather than invented. 560/560 determinants came out as exactly 1.0. |

Verified offsets in `GTA6.Xbox.v1.0.2.1-CYBERLEEK\packs.rpf` (4,798,213,264 bytes):
`ambient_malebody.#ft` name page at `0x454E8CA0`, instance table at page `+0x110`, 560 bones, all named.

## Bones worth knowing

`SKEL_ROOT` → `SKEL_Pelvis`, then `SKEL_Spine_Root` → `SKEL_Spine0..6` → `SKEL_Neck0..2` → `SKEL_Head`,
limbs off `SKEL_L/R_Clavicle` … `SKEL_L/R_Hand` → `SKEL_L/R_Finger00..43`, digits are
`Finger<digit><joint>`: 0 thumb, 1 index, 2 middle, 3 ring, 4 pinky.

The rig is *hybrid*: 78 `SKEL_` deform bones plus `BM_` (131 body-morph), `MH_` (129 muscle/HELPER),
`PH_` (51 prop/ground handles), `OH_` (40 orientation/aim helpers), `FB_` (46 face), `HH_` (23 hair),
`EarRig_` (10), `SEC_`, `Watch_`, `RB_`. Only `SKEL_*` drives normal animation; everything else is
driven by the game's facial/anatomy layer and is safe to leave untouched in a custom model as long as
the names survive.

Bind space is hip-centric: origin at `z ≈ 0.056`, ground (soles/spine-side helpers) at `z = -1.044`,
head joint at `z ≈ 0.649`, crown helpers up to `z = 1.85`, so the character stands ≈1.70 m tall.
16 nodes are roots — the 15 floating `OH_*`/`PH_*` handle ladders (`OH_EyelineDirection_01` at 1.85 m,
`PH_GroundReference` at 0, `OH_*` targets out to y = 3.0) are not part of the body hierarchy; only
`SKEL_ROOT` and the `OH_*`/`PH_*` marker sets are unparented by design.

## Outputs

`<stem>.glb` — one armature (glTF nodes, TRS as stored, root carries the -90°X Z-up→Y-up rotation so
Blender's importer lands the rig upright), a 560-joint skin with exact inverse-bind matrices, and a
zero-weight probe triangle that exists only because Blender builds an Armature from a glTF skin when a
mesh references it. `<stem>.json` (per bone: hash, parent, TRS, world xyz), `<stem>.csv` (index, parent,
name, world position), `<stem>.obj` (bone edges), `<stem>_{front,side,persp}.png`.
