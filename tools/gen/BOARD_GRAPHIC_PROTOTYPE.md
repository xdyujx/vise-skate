# Board underside graphic prototype

`gen_board_underside_overlay.py` extracts **only shader 1 / LOD 0** from the
user's own loose `mint_skateboards_dsp_01a.zdr`. It offsets that surface 1.5 mm
outward, preserving the board's curved ends and its model-space origin. It
exports an OBJ with a separate material named `graphic`; it does not touch
grip tape, the original board, or the game archives. The game geometry and
textures must never be committed.

With `VISE_SKATE_GAME` set for the existing generator, run:

```powershell
python tools/gen/gen_board_underside_overlay.py `
  --board "path\to\mint_skateboards_dsp_01a.zdr" `
  --out "path\outside\the\game\board-underside-overlay.obj"
```

Use the default UVs (full image) with the picker. `--offset-u`, `--offset-v`,
and `--scale` are available for standalone OBJ exports.

The OBJ can be turned into a separate prop with VISE SDK's
`scripts/stream-prop/stream_prop.py` (`--textured graphic@0`). Its diffuse slot
can point to a `.dgtex` generated from a PNG using
`scripts/stream-texture/stream_texture.py`. This path currently requires
`vise-textures.asi`. The test install includes the matching first-party plugin.
The texture plugin reads `.dgtex` at startup. Versions supporting blank
placeholders can also fill preallocated slots once during the session.

Name the local add-on `vise_skate_graphic_overlay` and install its `.zdr`
and `.ztyp` under `mods/stream/addon`. The loader checks these exact texture
keys before showing the overlay. Generate both as **add** records in
`mods/textures` and point the overlay's shader 0 slots at them:

| Slot | File | Key | Pool under `data/ttdb/props` |
| --- | --- | --- | --- |
| `DiffuseTex` | `vise_skate_graphic_test.dgtex` | `0xFFFF113743D6F8C7` | `ttdb_props_3_3.ttpf` |
| `0x2C8D7182` | `vise_skate_white_tint.dgtex` | `0xFFFFCBA09074E954` | `ttdb_props_0_3.ttpf` |

Use a 1024×1024 opaque image for the initial graphic and solid white for
the tint. Generate the live variants only after the base overlay is installed.

## Optional wheel upgrade

With `VISE_SKATE_GAME` set, run `python -I tools/gen/gen_board_wheels.py
--board <original-generated-board.zdr> --sdk <VISE-checkout> --out <staged-board.zdr>`.
Use the generated five-deck conversion as input, not the original shop prop
or an already upgraded model. The tool builds rounded wheels at four detail
levels using the local board's atlas. The tread and shoulders sample warm
off-white urethane, while the bearing recess stays dark. The near wheels have 36
segments, tread grooves, bearing rings and axle nuts. The tread width uses
the proportions of `prop_am_excon_oversizedtire_01a`; the mesh is new.

With the game closed, back up and replace only
`mods/stream/vise_skate/mint_skateboards_dsp_01a.zdr` with the staged file.
The same underside overlay and live image slots work on both versions.

## Skate menu

Install `deck_image.py` and `deck_background.py` in `plugins/skate/graphics/` alongside Pillow (tested
with 11.3.0), the VISE SDK's `stream-texture/{dgtex,ttpf}.py` and
`stream-prop/rhash.py`. Set `board_graphic_python` in `[skate]` to the
absolute path of `pythonw.exe` with Tk installed. `board_graphic_test=1`
starts with the graphic shown. **Show deck graphic** toggles the loaded
image for the session on the **Skateboard** model. The overlay is frozen,
non-colliding and placed every tick with the same transform as the deck.

**Load custom image...** opens a Windows PNG/JPEG dialog, then a preview
with rotation (−180° through +180° in 1° steps) and a background color chooser.
**Single image** fits one copy at 100%, preserving its proportions. Resize it
from 5–300%, drag it on the deck, or use the horizontal and vertical sliders
and alignment buttons. **Fit & center** restores the initial size and position
at the current rotation. **Tiles** includes Repeat, Mirror, Brick, Half-drop,
Checkerboard, Alternate 180° and Scales. Spacing separates copies; overlap
reduces the pitch on rows, columns or both by up to 75% of the tile size.
Scales starts with staggered rows at 50% overlap and rounded lower edges.

**Background** offers Solid, Linear, Radial, Angle, Reflected and Diamond.
Click the gradient bar to insert a stop, drag it to reposition, then double-click
to change its color or enter a hex value. Add, remove, reverse or evenly space
stops. Angle, scale and center are independent of the artwork. For a gradient
without artwork, choose **Background only** after opening any image.
Save always updates the payload of
`mods/textures/vise_skate_graphic_test.dgtex` (add key `0xFFFF113743D6F8C7`).
The preview and opaque BC1 texture use the selected background color for
uncovered areas and transparent PNG pixels (default `#17171b`).
Cancel before saving leaves the current texture in place.

## Optional live changes

Use VISE core v1.2.6 with `enable_plugin_watch=false`. Apply
`skate-loader.patch` at the root of VISE v1.2.6 before building `vise-textures`.
This runner uses ABI 1.10 headers with the early-start export backported.
An older core can miss the initial texture table reads even when it reports
that all files were added. Check for `started before the game` in `vise.log`.
Run `gen_live_graphics.py --sdk <VISE-checkout> --game <game> --runner <runner>
--out <staging>` once and copy the generated `plugins` and `mods` subtrees
into the runner. The script uses only the local overlay and installed texture
as templates. Keep the generated files local.

At startup the loader copies the eight `.blank` templates to its disposable
`mods/textures/vise_skate_live` directory before scanning. Its
`vise_skate_texture_mask` export reports the persistent image (bit 0) and
tint (bit 1) after residency. Skate waits for both before spawning the overlay
or offering live saves. Each live save
uses one blank slot. The picker waits for `filled placeholder` for that key
and a base-mip-loaded line for its pool in `vise.log`. Only then does Skate
swap the overlay to the matching model. If the slots run out or the loader
does not acknowledge a fill, the persistent graphic applies on restart.
Starting again restores all eight slots. To disable live updates remove the
`plugins/skate/graphics/slots` and `mods/textures/vise_skate_live` directories
and the `vise_skate_graphic_live_*` add-on files with the game closed.

When the runner is inside the game directory, the early loader detects its
parent directly. Skate sets `VISE_GAME_DIR` as a fallback for legacy loaders.
In `vise.log`, check `[vise-textures] game folder`, base mip loading and
`deck graphic: visible` with position and orientation errors near zero.
Check the underside in hand, riding, dropping and putting away the board.

To start hidden, set `board_graphic_test=0` and restart the game. To
remove it entirely, close the game, remove `vise-textures.asi`, the two
`vise_skate_graphic_overlay` files and the two test `.dgtex` files, then
remove the helper directory and restore `vise-skate.asi` and `vise-skate.ini`
from the pre-install backup.
