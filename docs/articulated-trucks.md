# Articulated skateboard trucks

The deck and base plates follow the existing skateboard prop. Each hanger and its wheels follow the matching Skate truck bone. The plugin switches to the three visible parts together once they have all loaded. While carrying the board or waiting for the parts it keeps the complete board.

## Prepare the models

The optional conversion uses the retail board tools in [PR #11](https://github.com/xdyujx/vise-skate/pull/11). If that PR is still pending, use its `tools/skate3/retail_board.py`, retail board installation script and instructions alongside this change. Follow `docs/retail-board.md` first. Use your own converted Skate data and game dump. Keep the original display prop in the generated directory.

The splitter currently checks the input retail model against SHA-256 `5c508bc38108818d624b24aa3eee5c5339149b036d982a414327e7014f41d3e2`. A different donor or layout is untested. Use the same Python environment as for the retail conversion, without disabling assertions.

From the source checkout, adjust the paths and use a fresh working directory.

```powershell
$generated = '.\generated'
$private = 'D:\Games\skate-data\assets\private'
$game = 'D:\Games\game'
$vicerpf = '.\bin\vicerpf.exe'
$work = '.\build\truck-parts'
$model = 'mint_skateboards_dsp_01a.zdr'
$addon = "$generated\mods\stream\addon"
New-Item -ItemType Directory -Force -Path "$work\original", $addon | Out-Null
Copy-Item -LiteralPath "$generated\mods\stream\vise_skate\$model" -Destination "$work\original"
python tools/skate3/split_board.py $private "$generated\retail-board\$model" $work $game $vicerpf
if ($LASTEXITCODE) { throw 'Truck conversion failed' }
foreach ($name in 'vsc_deck01', 'vsc_hangerf01', 'vsc_hangerb01') {
    foreach ($ext in 'zdr', 'ztyp') {
        Copy-Item -LiteralPath "$work\contact\addon\$name.$ext" -Destination $addon
    }
}
```

The conversion also writes `src/truck_bind.inl` with the three model hashes, inverse orientations and pivot offsets. Check the diff before building the plugin. Build the ASI from source and close the game before installing. Use the same generated directory in your setup configuration and run `.\install.ps1 -RetailBoard` from the checkout with the retail installer. Verify that all six files reached the runner's `mods/stream/addon` directory.

## Check the result

Ride and carve in both directions. Look for one deck and for the front and rear truck angles in the `truck rig` log messages. Dismount, carry the board and resume riding to check the transition.

Set `board_articulated=0` under `[skate]` in `vise-skate.ini` to keep the one-piece board. The default is 1. When reverting to the stock prop, disable articulation as well. The stock installer leaves the six generated files in place. To uninstall the add-on completely, move only those six files out of both add-on directories with the game closed.
