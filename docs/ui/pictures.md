# Pictures and the asset override

[Back to the UI docs index](README.md)

## Pictures

`picture_load(path, name?)` decodes a PNG/JPEG/BMP/GIF inside the scripts folder, inserts a texture
dictionary into the title's TxdStore and returns a 64-bit key that `notice_show`/`hud_show` accept as
`picture_key`. `picture_release(key)` removes only an entry the bridge inserted.

**Implemented and byte-checked** (still not seen in a game run):

- **Decode:** WIC (`GUID_WICPixelFormat32bppRGBA`) to a tight `width*4` RGBA buffer. PNG, JPEG, BMP
  and GIF (first frame) are accepted; 1 byte..8 MiB, 1..2048 pixels a side, no transparency
  premultiplication. Rows are top-down; format `0x1c` is `DXGI_FORMAT_R8G8B8A8_UNORM`, so the first
  pixel byte is red, then green, blue, alpha.
- **Texture creation:** the title's own path, as the 1x1 defaults (`0x141E70010`) and the 128x1
  gradient caller use it. Descriptor (`0x14501F4A0` layout, filled directly): `u16 width`, `u16 height`,
  `u16 mips=1`, `u8 1`, `u8 format=0x1c`, `u8 0xff`, `u8 0`, `u8 1`. Source descriptor: `{+0 pixels,
  +8 bytes, +0x10/+0x18/+0x20 zero}` (0x28 bytes). Call `0x14034BEB0(key=0, &desc, 0, 2, &source, 8,
  0, &zero30, 0, null)`, which also runs `0x14193DE10` (`tex_create_d3d_resource`) and the tiler
  `0x1416F7100`; it returns the texture object (or null).
- **Dictionary:** allocate 0x40 with `0x144F97130`, `0x141D5A370(dict)` (vtable `0x146623780`, holder
  `+0x18 = 1`), add the texture with `0x145C061F0(dict, joaat(name), texture)`.
- **Register:** key = low 64-bit half of MurmurHash3 x64-128 (seed 0, lowercased; the known title keys
  such as `loading_screen_01` = `0x4139DEC467B6636B` match this half, not the sum). The TxdStore object
  is `0x14AB42E88`, checked for vtable `0x1461CF7C0` before use; its key table is `0x14AB42F08` with
  buckets/count `0x14AB42F18`/`0x14AB42F20`. A key already present (`0x141D5A310`) is rejected before
  creation. `0x141D5A3E0(&store, &slot, key, dict)` adds the slot; `0x3fffff` means refused.
- **Card/banner drawing:** a bridge key is written into the card's own store pair (`+0x58` key 0,
  `+0x60` = dictionary key, `+0x68` = `joaat(name)`), so the card's prepare uses the store lookup and
  no asset override. Title asset keys still go in `+0x58` unchanged.
- **Release:** only when `0x14503F4F0(store, slot) == 1` and the texture's holder word (`+0x46`) is 1.
  Drop the dictionary holder (`lock dec +0x18`, vtable slot 0 at zero), then
  `0x1425EFAF0(&store, slot)`. If either count is still higher the call answers `UNAVAILABLE`; retry
  after a frame or two.
- **Ownership/cache:** at most 16 pictures, cached by canonical path and key. A second load of the same
  path returns the same key without creating again; the same file under a different name, or a key
  already in the TxdStore, is refused. Only entries the bridge inserted can be released.
- **Threading:** the call runs on the game script thread under the scripts' UI lock, under the fault
  guard. The handbook inserted on the title's UI thread and notes the key table is lockless; this is a
  remaining risk for a live run.

Banner (`type 0`) picture slots keep the title asset-key path only: their dictionary/name field layout
is different from the card's and was not verified. An asset-table key collision is not separately
probed (the asset lookup reads a loader-rewritten `gs:` value); the TxdStore key check covers the
dictionary space.

### Asset override and picture gate

A loaded picture's key is also answerable as an **asset id**, which is what phone icons, wallpapers
and radio tiles use.

- Hook `0x144037A10` (entry `41 56 56 57 53 48 83 EC 58 48 89 CF 4C 89 C1`, patch 16). For a key in
  our picture table (or an alias added by `picture_bind`) it calls the store lookup
  `0x141A2FED0(renderer=[context+0x18], use=1, pictureKey, joaat(name), &place)` and wraps the result
  with `0x144036F20(renderer, texture, 0, [data+0x10], 0x3fffff, pictureKey, &place)`. Every other key
  goes to the title.
- Picture gate: the call-site group is checked byte for byte before the hooks go in:
  `0x13B88D7 e8 44 01 00 00`, `0x22CAD03 e8 18 DD 0E FF`, `0x15BE764 e8 F7 01 00 00`,
  `0x173CB25 e8 F6 BE C7 FF`, `0x13B89C7 e8 04 10 5B 00`. The first two and the type 12 slot site all
  call the ready test `0x1413B8A20`; the natural-size site calls `0x1415BE960`. We hook those two
  callees: ready returns 4 ("loaded") for our keys, size writes our width/height. The other two sites
  are checked but not changed.
- Four override symbols (store lookup, wrap, ready test, natural size) are byte-checked 4/4; all five
  gate sites must match or the override is not installed. A fault disables the override until restart.
- `picture_bind(assetKey, pictureKey)` answers an existing title asset id with one of our loaded
  pictures (for a stock phone icon or radio tile); the alias goes away with the picture.
- Status: byte-checked and run in game. A 128×128 tile (radio and phone icon) answers correctly.
  **Pictures larger than 512 px in either dimension are skipped** (stock asset kept): the full-size
  phone wallpapers crash the title's image path (`larp-image+0x6ff06a`) when wrapped. The check is
  size-based, so a wallpaper loaded under any name cannot reach the crashing path. Card pictures use
  the `_txd`/`_txn` pair instead and do not need this override.

Known keys for the 2x2 test picture (`scripts/examples/game_ui_quadrants.png`, red/green top,
blue/white bottom) are reported by the example; the test host checks four known title keys against the
MM3 implementation.

## The UI kit's game atlas

`vise.gameui.game_atlas()` gives the UI kit the game's own font glyphs and button icons without any
file on disk. VISE reads `gfxfontlib_efigs.gfx` (in `scaleform_fontlib.rpf`) and `input_icons.gfx`
(in `scaleform_platform_xbsx.rpf`) through the game's own archive objects, draws them on a worker
thread (`core/src/kit_atlas.cpp`, `core/src/swf_raster.cpp`) and adds the result as the picture
`vise_ui_kit_game_atlas` (2048x1024). It happens once a session, on the first call.

How the two files are reached (GTA VI 1.0.2.1):

- The game opens those archives only for a moment while it starts, so VISE watches the game open
  archives (a hook on the two functions that make an archive object, byte-checked like VISE's other
  hooks) and reads each file while its archive is open. The copy stays in memory until the atlas is
  built.
- The game's own look-up finds no file in these archives by name, so VISE opens their files by
  place (the call the game's open makes once it has found a file) and takes the smallest Scaleform
  uncompressed movie (a file starting `GFX` or `FWS`; packed `CFX` and `CWS` ones are skipped, as
  VISE does not unpack them): the Latin font library in the font archive,
  the button movie in the other. The log lists what each place held:
  `game ui atlas: read gfxfontlib_efigs.gfx by its place in scaleform_fontlib.rpf (0: 5377451 GFX, ...)`.
- If a file could not be read, `game_atlas` answers `nil, reason` and the log has one
  `game ui atlas: not built: ...` line and one `game ui atlas: archives: ...` line with what the
  game had open. When the game refuses the finished picture, a `game ui picture: the game ... for
  'vise_ui_kit_game_atlas' (WxH)` line says which step it refused.

```lua
vise.gameui.game_atlas() -> atlas | nil, reason
```

- `nil, "building"` while it runs; call again on a later tick.
- `atlas = { key, name, hash, width, height, fonts, shapes, icons }`: `fonts` is a list of
  `{ face, size, line, ascent, descent, pad, cap_top, cap, glyphs }` with `glyphs` flat, seven numbers
  a glyph (`code, x, y, w, h, xoff, advance`); `shapes` and `icons` map names to `{ x, y, w, h }`
  arrays (`r[1]` is x, `r[4]` is h; there are no named fields).
  This is the same layout as `lib/ui_kit_font.luau`.
- `nil, reason` when it cannot be built this session; the same answer comes back on every call. A
  missing archive (`"not_found"` from C) is asked for again every so often for a while, since the game
  opens some archives only when it needs them: a call 10 seconds or more after a failed try tries
  again, up to 60 tries (about ten minutes).
- The atlas picture belongs to VISE: `picture_release` refuses it.
- The pixels and tables are the same as `scripts/make-ui-kit-atlas.py --swf --icons` makes from the
  same files; `py -I scripts/test-swf-raster.py --atlas <fontlib> <icons>` checks that.

## The game's own texture sets

`vise.gameui.texture_set(key)` asks the game to load one of its own texture dictionaries (a set of
pictures, named by its 64-bit hash) so a script can draw from it with `_DRAW_SCRIPT_SPRITE_WITH_UV`
(the set's key, `vise.joaat(<texture name>)`, UV 0-1). The UI kit uses it for the game's menu
pictures.

```lua
vise.gameui.texture_set(key) -> true | false | nil, reason
vise.gameui.texture_set_release(key) -> true | false, reason
```

- `key` is a `"0x..."` string (or a number, exact only up to 2^53). `true` once its pictures can be drawn, `false` while the
  game loads it: call again on a later tick (each call is cheap).
- VISE holds a set it asked for until `texture_set_release`, and gives back every hold when it
  unloads. A set the game had loaded already is not held: release then answers `false, "not_found"`.
- At most 32 sets are held at once (`nil, "out_of_memory"` past that).
- A key that is not a non-zero 64-bit key (zero, negative, past 64 bits, text after the number)
  gets `nil` (`texture_set`) or `false` (`texture_set_release`) and the reason
  `"key must be a non-zero 64-bit key (number or 0x string)"`; nothing is asked of the game.
- `texture_set` answers `nil, reason` with these reasons: `"not_found"`: no set by that key.
  `"invalid_arg"`: a picture VISE added (`picture_load`, the kit atlas). `"unavailable"`: called off
  the game thread, or VISE is unloading. `"not_supported"`: this game build's loader did not match
  what VISE checks for. `"internal"`: a call into the game faulted; texture sets stay off until the
  game restarts.
- `texture_set_release` answers `false, reason`: `"not_found"`: this script holds no set by that key
  (a picture VISE added included). `"unavailable"`: called off the game thread. `"internal"`: the
  game call faulted, or was not made (the hold stays and is given back when VISE unloads).
  When two scripts asked for one set, the game's hold goes back when the last of them releases it.
