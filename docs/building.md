# vise-skate: building from source

For developers. Requirements, the setup wizard and `setup.ps1` (which builds everything in one run):
[setup.md](setup.md). How the plugin works: [port-overview.md](port-overview.md).

vise-skate is a [VISE](https://github.com/letilav0/VISE) plugin (`vise-skate.asi`) that runs
[SK8V](https://github.com/becaring/SK8V)'s Skate 3 engine runtime (`SkateVRuntime.dll`, vendored with our GTA VI
changes in [`runtime/`](../runtime/) and built by `setup.ps1`) inside the game, with the game's own collision (the
world cache), cars and pedestrians as obstacles.

## The Skate runtime (`runtime/`)

No SK8V checkout is needed: `runtime/` holds SK8V 1.1.10's Rust runtime (`skatev-runtime`, `skate-aems`, `skate-hud`,
`svwc`), the Skate engine it builds from (the mashup's `skate/` crates with SK8V's patches already applied, plus the
six donor HUD modules) and the C header `runtime/include/skatev_runtime.h`, with the GTA VI changes: the runtime
exports `sv_set_host_world` (host-world triangles; ABI stays 8) and `sv_add_velocity`, and engine patches
`0050`-`0053` (velocity boost, bail reset on foot, GTA-style vertical look, Hulk host contacts). `setup.ps1` builds it
with cargo (`runtime/target/release/SkateVRuntime.dll`; same release profile as SK8V). `runtime/` is Apache-2.0
([runtime/LICENSE](../runtime/LICENSE), [runtime/NOTICE](../runtime/NOTICE) lists every source and change).

## vise-skate-gen (the world-data generator in Rust)

`tools/vise-skate-gen` is one CLI, `vise-skate-gen.exe`, that
reads the game's archives in memory (it links [vicerpf-core](https://github.com/0x000NULL/vicerpf), MIT, pinned by
commit) and writes the same files as the Python generators, byte for byte, in a fraction of the time. Today it does the
prop placement index (`placement-index`), the world collision cache (`world-cache`), the map grind rails
(`map-rails`), the vehicle / prop templates (`entity-bounds`) and the prop / vehicle collision models the runtime
reads (`prop-bake`, `props.svpm`: Rust only, written with the runtime's own decode `runtime/svwc`), and (setup steps a, b) the board model (`board-zdr`)
and the board catalogue (`board-models`), and (steps c-e) the plugin's data files `ramp-models`, `previews` and
`park-rails` (these still run `vicerpf.exe convert` for the meshes and park-rails `skate_rail_census.exe`, as the Python
did; their Python also writes the reference headers in `generated\include` that only `skate_data_test` reads). In a source checkout setup.ps1 builds it (step `gen-tool`:
`cargo build --release --locked` in `tools\vise-skate-gen`), a release carries it in `bin\`. `-PythonWorldData` runs
the world-data Python references (`tools/gen/gen_skate_object_rails.py index`, `gen_skate_world_cache.py`,
`gen_skate_map_rails.py`, `gen_skate_entity_bounds.py`) instead, `-PythonGen` every one (also `gen_skateboard_zdr.py`,
`gen_skate_board_models.py`, `gen_skate_ramp_models.py`, `gen_skate_previews.py`, `gen_skate_park_rails.py`); a missing exe falls back the same way. They stay until two releases have passed. By hand:

```powershell
cd tools\vise-skate-gen; cargo build --release --locked; cd ..\..
$env:VISE_SKATE_GAME = 'D:\gta6-dump'   # or --game
tools\vise-skate-gen\target\release\vise-skate-gen.exe placement-index   # generated\work\extracted\_analysis\objrails
tools\vise-skate-gen\target\release\vise-skate-gen.exe world-cache --out generated\world\worldcache
tools\vise-skate-gen\target\release\vise-skate-gen.exe map-rails --out generated\world\rails_prebake
tools\vise-skate-gen\target\release\vise-skate-gen.exe entity-bounds --vehicles --out generated\world\bounds   # --force rebuilds
tools\vise-skate-gen\target\release\vise-skate-gen.exe prop-bake      # generated\data\props.svpm (every props-folder and vehicle model; no Python reference)
tools\vise-skate-gen\target\release\vise-skate-gen.exe board-zdr      # generated\mods\stream\vise_skate\*.zdr
tools\vise-skate-gen\target\release\vise-skate-gen.exe board-models   # generated\data\board_models.json
tools\vise-skate-gen\target\release\vise-skate-gen.exe ramp-models    # generated\data\ramp_models.bin + .json
tools\vise-skate-gen\target\release\vise-skate-gen.exe previews       # generated\data\skate_previews.bin
tools\vise-skate-gen\target\release\vise-skate-gen.exe park-rails     # generated\data\park_rails.bin + park_assets.json
tools\vise-skate-gen\target\release\vise-skate-gen.exe compare-tiles <folder a> <folder b>   # headers + payloads
```

Options: `--help` (`--jobs`, `--only`, `--region`, `--compress lzms|xpress|none`, `--no-simplify`, `--zcut`, `--no-props`,
and the verification switches `--compare-parts` / `--compare-props` / `--python-parts`). It needs vicerpf's names list
(`VICERPF_NAMES`; setup's `names` step builds `generated\work\names.txt` and sets it for every tool) and the prop
placement index for the prop footprints.

The setup steps that call it (a-e, `-WorldData`): [setup.md](setup.md#setup-manual).

## Building by hand

No generated files are needed to build; run the generators before installing.

```powershell
cd runtime; cargo build --release; cd ..   # from runtime\, so rust-toolchain.toml (1.98.1) applies
cmake -S . -B build -G "Visual Studio 18 2026" -A x64 -DVISE_SDK_DIR=<VISE>\sdk\include
cmake --build build --config Release
```

## Tests

`-DVISE_SKATE_TESTS=ON` adds the standalone tests (`object_rails_test`, `world_cache_test`, `ped_shapes_test`,
`skate_data_test`; no game needed). `ctest --test-dir build -C Release` runs `skate_data_test`: the loader on
synthetic files and, when `generated/data` exists at configure time, on the real `.bin` files compared entry by entry
with the generators' reference headers.

In-game tests: with `test_bridge=1` in the installed ini, `tools\test\vise-test-bridge.ps1` drives the
running game (virtual pad, natives, state reads) and runs pass/fail scenarios: [testing.md](testing.md).

## Release builds

`tools\package-release.ps1` makes the player zip in `build\release\`. The plugin carries
no game-derived data (since 2026-12-09 it reads the card thumbnails, ramp models and park rails at run time from the
files the player's own setup generates, see [setup.md](setup.md#setup-manual)); the script checks that positively (no source includes a generated
header; the built `.asi` holds no PNG and none of the ramp / rail archetype names) and puts nothing from `generated\`
into the zip. It ships `bin\skate_rail_census.exe` (our tool, no game data) so the player setup can build the park
rails without Rust, and the bundled downloads, if any (none since 0.11.0; fetch them first: the wizard's Downloads page in Player mode, or
`setup.ps1 -Mode Player -Fetch`; packaging fails when one is missing or its hash differs).

## Repository layout

| Path | What |
|---|---|
| `src/` | the plugin |
| `runtime/` | the Skate runtime `SkateVRuntime.dll` (Rust workspace; Apache-2.0): SK8V's crates, the patched Skate engine (`skate/`), donor HUD modules (`upstream/`), `include/skatev_runtime.h`, SK8V's engine patches for reference (`patches/skate/`, already applied) |
| `tools/skate3/` | Skate 3 data conversion (`-SkateData`; SK8V's scripts, Apache-2.0) |
| `tests/` | standalone tests of the pure parts; `tests/scenarios/` live game scenarios ([testing.md](testing.md), [tests/scenarios/README.md](../tests/scenarios/README.md)) |
| `tools/test/` | `vise-test-bridge.ps1`: drives the running game through the test bridge (ini `test_bridge=1`, developers only) |
| `tools/vise-skate-gen/` | the generators in Rust (`vise-skate-gen.exe`, the default) |
| `tools/gen/` | generators (Python reference) + `skate_rail_census` (Rust); `skate_paths.py` resolves the configured paths |
| `Setup - Player.cmd`, `Setup - Developer.cmd`, `setup-gui.ps1` | the setup wizard |
| `downloads.json`, `downloads/` | pinned external files (`downloads/` not committed; the release pre-fills it) |
| `tools/automesh`, `tools/card_render`, `tools/clearance`, `tools/mapapproach` | offline harnesses (not part of the build) |
| `tools/debug-view/` | stutter debug view: open `index.html` in Chrome / Edge, follow the VISE folder live (numbers from `plugins\skate\skate-stats.jsonl`, one record a second written by the plugin) or open the logs (`?selftest`; header of `app.js` explains the time axis) |
| `setup.ps1`, `install.ps1`, `setup.config.example.ps1`, `tools/skate-config.ps1` | setup, install, configuration |
| `docs/` | technical docs (this folder); `CONTROLS.md` at the root is the players' full guide |
| `generated/` | **not committed**: everything built from your game files |
