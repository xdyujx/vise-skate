# Optional Skate 3 board

The regular setup builds a single board from a GTA display prop. You can also use
the deck, trucks and wheels from the default skater in your own Skate 3 conversion.
This changes the visible model. Stance, collisions, controls and simulation stay the same.

## Requirements

- Finish the normal setup first. Keep both `SkateDataDir/assets/private/skater.glb` and
  `GeneratedDir/mods/stream/vise_skate/mint_skateboards_dsp_01a.zdr`.
- Use the Python environment that converted the skater (NumPy and Pillow).
- Use [VISE v0.9.8](https://github.com/letilav0/VISE/tree/v0.9.8) with both
  `plugins/vise-vfs.asi` and `plugins/vise-textures.asi` installed. Disable
  `texswap.asi` before using the texture plugin. You also need the
  [texture tools](https://github.com/letilav0/VISE/tree/v0.9.8/scripts/stream-texture)
  from a trusted checkout of that tag. The converter imports Python code from this folder.
- VISE looks for `data/ttdb` beside the runner executable, then under a sibling
  `game` directory. The first directory found must contain the readable
  `props/ttdb_props_{1,2,3}_3.ttpf` files from the same game used for conversion.
  Separate installations can expose the original props directory at
  `<runner>/../game/data/ttdb/props` with a directory junction. The installer
  does not create links or write into the game's texture pools.

## Build and install

Run these commands from the checkout or the release's `files` directory in PowerShell.
Adjust the example paths to match your configuration. If you have the bundled Python,
use `.\python\python.exe` in place of `python`. Omit `--generated` for the default folder.

```powershell
python tools/skate3/retail_board.py `
  --game 'D:\Games\game' `
  --skate-data 'D:\Games\skate-data' `
  --texture-tools 'D:\src\VISE\scripts\stream-texture' `
  --generated '.\generated'
.\install.ps1 -RetailBoard -WhatIf
```

Check the proposed paths, close the game and run `.\install.ps1 -RetailBoard`.
This runs the usual install with the retail bundle selected. A normal reinstall
preserves the selection when it finds any of the three retail maps.
Run `-RetailBoard` again to repair an incomplete set. To restore the original
generated model and move only the three retail maps to backup, run
`.\install.ps1 -StockBoard` with the game closed.

## Verify

On foot, press **LB + D-pad left**, then **Y** and **A**. Look for one curved deck,
black grip, a worn blue underside, two trucks and four wheels. Check the board
in hand, while riding and during a flip. In `vise.log`, look for the board override
binding and texture reads from all three props pools. Five bare decks indicate the
VFS override was missed. Missing materials warrant checking the texture plugin's
game folder and pool messages.

The converter uses one atlas per map on shader 1, retains the original mesh at
each of four LODs, aligns the wheel contact with the generated model, and
approximates specular response from the material and mask. All four outputs
and their manifest stay under `GeneratedDir/retail-board`. No source art is distributed.

## Tests

```powershell
python tests/retail_board_test.py -v
powershell -NoProfile -File tests/retail_board_install_test.ps1
```
