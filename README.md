# vise-skate

Skate 3 skateboarding in **GTA VI** (story mode, offline): a [VISE](https://github.com/letilav0/VISE) plugin
(`vise-skate.asi`) that runs [SK8V](https://github.com/becaring/SK8V)'s Skate 3 engine runtime (`SkateVRuntime.dll`,
vendored with our GTA VI changes in [`runtime/`](runtime/) and built by `setup.ps1`) inside the game. You
ride Skate 3's physics, tricks, grinds, bails and sounds on GTA VI's streets, with the game's own collision (the world cache), cars and
pedestrians as obstacles.

## Quick start (players)

You need GTA VI (Xbox Series 1.0.2.1) on a PC runtime (larp, vodka, ...) with [VISE](https://github.com/letilav0/VISE)
installed, and Skate 3 for Xbox 360 as an ISO (`Skate3.iso`, a dump of your own disc).

1. Download the zip from the **[latest release](https://github.com/xdyujx/vise-skate/releases/latest)** and unzip it.
2. Double-click **Setup.cmd** and follow the wizard (15-25 minutes the first time). It installs into your **VISE
   folder**: the folder holding `vise_core.dll` and `plugins\`, where your runtime loads VISE. The wizard finds it while
   the game runs (or for larp, in its usual place); otherwise press Browse and pick that folder. Close the game before
   installing.
3. Start the game and hold **LB** for the skate card.

### Controls

Hold **LB** + **D-pad left** to start or stop skating, press **Y** to step on the board, then ride with Skate 3's
controls (push with A, flick-it tricks on the right stick, grab with the triggers). Hold **LB** for the skate card and
add **D-pad right** to flip through its pages (Marker, Boards, Teleport, Ramps, Debug).

**Full guide: [CONTROLS.md](CONTROLS.md)**: a first ride, every button, the park editor, the world label editor, the
VISE Menu pages, the settings worth changing and fixes for common traps.

Everything below is for developers building from source.

---

Version 0.12.1. Built for and tested only on GTA VI **Xbox Series build 1.0.2.1** run on PC
through a runtime that loads VISE (larp, vodka, ...).

- **Offline, single-player use only.** Nothing here touches online play.
- **No game files in this repository**: no binaries, assets, dumps or data extracted from GTA VI or Skate 3. You must
  own the games. Everything built from game data (the board model, collision, rail and ramp tables, thumbnails) is
  generated **locally by `setup.ps1` from your own copy** into the ignored `generated/` folder, and stays there.
- Unofficial fan project, unaffiliated with Rockstar Games, Take-Two Interactive or Electronic Arts.

How it works: [docs/port-overview.md](docs/port-overview.md).

## Requirements

| What | Version / where | Used for |
|---|---|---|
| GTA VI game dump | Xbox Series **1.0.2.1** (`game_scarlett_master.exe`, image size 0x0B06D000, timestamp 1794606036) + its `.rpf` archives, your own copy | read (never written) by the generators |
| a runtime + VISE | VISE installed into your runtime (larp, vodka, ...); its folder holding `vise_core.dll` is the install target (tested with upstream 0f79f01, v0.3.2+) | loads the plugin; `vise-vfs` streams the board model |
| VISE checkout | [letilav0/VISE](https://github.com/letilav0/VISE) | SDK headers `sdk/include` (`vise.h`, `vise_game.hpp`) |
| Skate 3 | Skate 3 for Xbox 360 as an ISO (e.g. `Skate3.iso`, a dump of your own disc) or its extracted folder, converted by `setup.ps1 -SkateData` into `SkateDataDir` (`assets\`, `audio\`; a folder converted earlier by SK8V's own setup works too) | the simulation, sounds, trick fonts (without it: layer mode) |
| for `-SkateData` | the pinned donor engine tools and the skate-xma decoder source in `downloads\` (see "What gets downloaded"), a Python with numpy + Pillow (`SkatePython`) | converting Skate 3 |
| vicerpf | RPF9 archive tool (`vicerpf.exe`, built with cargo) | reading the game archives |
| Python | 3.12+ (stdlib only) | only `-PythonGen` / `-PythonWorldData` (the generators run in Rust, `tools/vise-skate-gen`, by default) |
| CMake + MSVC | CMake 3.24+, Visual Studio 2026 Build Tools (x64, C++20) | building the plugin |
| Rust | rustup + cargo; `runtime/rust-toolchain.toml` pins Rust 1.98.1 for the runtime (rustup installs it on first build) | `SkateVRuntime.dll`, the rail census tool |

### The Skate runtime (`runtime/`)

No SK8V checkout is needed: `runtime/` holds SK8V 1.1.10's Rust runtime (`skatev-runtime`, `skate-aems`, `skate-hud`,
`svwc`), the Skate engine it builds from (the mashup's `skate/` crates with SK8V's patches already applied, plus the
six donor HUD modules) and the C header `runtime/include/skatev_runtime.h`, with the GTA VI changes: the runtime
exports `sv_set_host_world` (host-world triangles; ABI stays 8) and `sv_add_velocity`, and engine patches
`0050`-`0053` (velocity boost, bail reset on foot, GTA-style vertical look, Hulk host contacts). `setup.ps1` builds it
with cargo (`runtime/target/release/SkateVRuntime.dll`; same release profile as SK8V). `runtime/` is Apache-2.0
([runtime/LICENSE](runtime/LICENSE), [runtime/NOTICE](runtime/NOTICE) lists every source and change).

## Easy setup: double-click `Setup - Player.cmd` (or `Setup - Developer.cmd`)

`Setup - Player.cmd` (players) and `Setup - Developer.cmd` (building from source) open the setup wizard (`setup-gui.ps1`, a window for Windows PowerShell 5.1 or PowerShell 7; nothing to
install).

- **Player setup** (the default): for the release zip, whose `bin\` holds the prebuilt plugin (`vise-skate.asi`,
  `SkateVRuntime.dll`, `xex_image.exe`, `skate-xma.exe`). Pick the GTA VI folder and your Skate 3 ISO (both
  usually found for you; the VISE folder is found while the game runs, or for a runtime with a known folder), check the Downloads page,
  press **Install**. No compilers (the generators are `bin\vise-skate-gen.exe`). Python is only for converting Skate 3: if no Python 3.12+ with numpy + Pillow is found, the official embeddable Python
  (~31 MB, downloaded on the Downloads page) is unpacked into `python\` (`tools/get-python.ps1`). **Advanced** holds the Skate data folder, world data (on), regenerate,
  and stance (Regular/Goofy). In a source checkout without `bin\` the wizard says the binaries
  must be built and offers the developer setup.
- **Developer setup** (`Setup - Developer.cmd`, or the button on the first page): every path of `setup.config.ps1` with a
  live check, the options below (build, generators, Skate data, world data, install), then the same run.
- **Downloads page** (both modes, just before the run): one card per external file your options need, with what it
  is, why, its licence, links to the project and the exact pinned version. **Download** fetches it into `downloads\`
  (progress shown), **Open link** opens it in your browser so you can download it yourself (your antivirus scans it),
  **I have it...** copies the file you picked into `downloads\`. Every file is checked before use (SHA-256, or for a
  GitHub source zip the commit id that `git archive` writes as the zip comment); Start stays blocked until all are
  verified. `setup.ps1` itself never downloads: a missing file fails its step with where to get it, unless you run
  `setup.ps1 -Fetch` (downloads the missing ones it needs, as the Download button does).

### What gets downloaded

Listed in [`downloads.json`](downloads.json) (the wizard reads it). Bundled = the release zip carries it pre-filled in
`downloads\`, verified, with its licence files and source in `licenses\<id>\`.

| Item | Why | Licence | Mode | Bundled |
|---|---|---|---|---|
| [skate-3-rust-engine](https://github.com/SK8-ENGINE/skate-3-rust-engine) @ [`cb79689`](https://github.com/SK8-ENGINE/skate-3-rust-engine/tree/cb7968930f14dad38457e98720d1a274e469eec2) (source zip) | its `tools/asset_pipeline` converts your Skate 3 disc (Skate 3 data) | asset_pipeline + HUD modules Apache-2.0 by grant; the rest none (run in place only) | Player, Dev | no: most of it has no licence |
| [SK8V](https://github.com/becaring/SK8V) @ [`6a1a6e2`](https://github.com/becaring/SK8V/tree/6a1a6e2e369d1bc11382636400ed2b9d99a58142) (source zip, `rust/skate-xma` used) | builds the `skate-xma` audio decoder (releases ship it prebuilt) | LGPL-2.1-or-later | Dev | no (source; the built `skate-xma.exe` is) |
| [Python 3.13.15 embeddable](https://www.python.org/downloads/release/python-31315/) | runs the generators and the conversion when no Python 3.12+ with numpy + Pillow is found | PSF-2.0 | Player | no |
| [numpy 2.2.6](https://pypi.org/project/numpy/2.2.6/) wheel | the conversion tools (with the portable Python) | BSD-3-Clause + bundled-library notices | Player | no |
| [Pillow 11.3.0](https://pypi.org/project/pillow/11.3.0/) wheel | the conversion tools (with the portable Python) | MIT-CMU (HPND) | Player | no |
| [ViceViewerVI](https://github.com/rpfexplorer/ViceViewerVI) name list @ [`17fe800`](https://github.com/rpfexplorer/ViceViewerVI/tree/17fe80068866f52c231811d343f04b64ed1c5d6b) (`names.txt.gz`) | the archive file names setup's `names` step builds vicerpf's list from (once, into `generated\work\names.txt`) | MIT | Player, Dev | no |
| [vicerpf-core](https://github.com/0x000NULL/vicerpf) @ `582b5ab`, crates.io crates, Rust 1.98.1 (rustup) | the developer build; fetched by cargo / rustup, not staged (shown for information) | MIT / per crate / MIT + Apache-2.0 | Dev | n/a |

The wizard writes `setup.config.ps1` (and reads it next time), runs `setup.ps1` in the background with a progress
bar per step, an overall bar with the time left, the live log (also saved under `build\setup-logs\`), Cancel (stops
the whole process tree) and Retry (reruns from the failed step). `"Setup - Developer.cmd" -Demo` (from a terminal) shows a simulated run that touches
nothing.

The same progress shows in a console: `.\setup.ps1` draws a step list and bars. `-Protocol` prints machine-readable
`##VS` lines instead (what the wizard reads), e.g. `##VS step=gen-zdr state=start title="Board model (.zdr)"`,
`##VS progress step=gen-zdr pct=42 msg="..."`, `##VS step=gen-zdr state=done secs=12`. New switches:
`-Mode Player|Dev` (default: Player when `bin\` holds the prebuilt plugin), `-Stance Regular|Goofy`.

Release builds (developers): `tools\package-release.ps1` makes the player zip in `build\release\`. The plugin carries
no game-derived data (since 2026-12-09 it reads the card thumbnails, ramp models and park rails at run time from the
files the player's own setup generates, see below); the script checks that positively (no source includes a generated
header; the built `.asi` holds no PNG and none of the ramp / rail archetype names) and puts nothing from `generated\`
into the zip. It ships `bin\skate_rail_census.exe` (our tool, no game data) so the player setup can build the park
rails without Rust, and the bundled downloads, if any (none since 0.11.0; fetch them first: the wizard's Downloads page in Player mode, or
`setup.ps1 -Mode Player -Fetch`; packaging fails when one is missing or its hash differs).

In-game tests (developers): with `test_bridge=1` in the installed ini, `tools\test\vise-test-bridge.ps1` drives the
running game (virtual pad, natives, state reads) and runs pass/fail scenarios: [docs/testing.md](docs/testing.md).

## Setup (manual)

1. Copy `setup.config.example.ps1` to `setup.config.ps1` and set your paths (game dump, vicerpf, Python, CMake, VISE,
   Skate 3 disc and data folder, `VisePath`: your VISE folder, the one holding `vise_core.dll`). Every value can also be given as an environment variable
   `VISE_SKATE_<Name>` (e.g. `VISE_SKATE_GameDir`).
2. Run `.\setup.ps1` in PowerShell from the repository folder. It:
   1. checks every dependency (paths, versions, the game build) and names each missing one;
   2. builds the runtime (`cargo build --release` in `runtime/`) and the offline rail census tool
      (`tools/gen/skate_rail_census`, against `runtime/skatev-runtime`);
   3. runs the generators against your game files, in order, into `generated/`:

      | Step | Generator | Output |
      |---|---|---|
      | a | `gen_skateboard_zdr.py` | `mods/stream/vise_skate/mint_skateboards_dsp_01a.zdr`: the board model |
      | b | `gen_skate_board_models.py` | `data/board_models.json`: the board picker's models |
      | c | `gen_skate_ramp_models.py` | `data/ramp_models.bin`: placeable ramps with their collision |
      | d | `gen_skate_previews.py` | `data/skate_previews.bin`: card thumbnails |
      | e | `gen_skate_park_rails.py` | `data/park_rails.bin`: skate park rails |

      Existing outputs are kept (`-Force` regenerates). The first run takes a few minutes. The `.bin` files are the
      plugin's **runtime data files**: the plugin reads them at startup from `<VISE folder>\plugins\skate\data\` (ini
      `data_dir`); nothing game-derived is compiled into `vise-skate.asi`, so a clean checkout builds without them.
      Missing or invalid files are logged (`[skate] data: ...`) and the plugin degrades: no thumbnails = the
      skateboard icon, no ramp models = the Ramps page says "Ramp models not generated: run Setup", no park rails =
      the park has no extra rails. The generators also write reference headers into `generated/include/` (used by
      the tests and offline tools only). Format: `tools/gen/skate_datafile.py`.
   4. configures and builds the plugin with CMake: `build\Release\vise-skate.asi`.
3. Install with the game closed: `.\install.ps1` (or `.\setup.ps1 -Install`). It copies into your VISE folder
   (`VisePath`; `-VisePath <dir>` for one run, `-WhatIf` to list source -> target only):
   `plugins\vise-skate.asi`, `plugins\skate\SkateVRuntime.dll`, `plugins\skate\data\*.bin` (the runtime data files),
   `mods\stream\vise_skate\*.zdr` and, after `-WorldData`, the world data. Your installed `plugins\vise-skate.ini` is
   kept: only `data_root` / `audio_cache` (from `SkateDataDir`) and the stance bit are set in it (a first install
   copies the repo's). So new keys and changed defaults don't reach it: `.\install.ps1 -All` (or deleting
   `plugins\vise-skate.ini`) takes the repo's ini again, with those three set; the old one goes to the backup and the
   changed keys are listed. The script never closes or starts the game: while it runs, only a lone changed
   `vise-skate.asi` is copied (VISE hot-reloads it); anything else is refused until you close the game. Replaced files
   are backed up first.

**World collision: `.\setup.ps1 -WorldData` (recommended).** The world cache (`worldcache` tiles: the map's own
static collision, decoded offline from the game's `.zbn` bounds into 64 m tiles) is the world collision source: the
plugin streams the tiles near the player as exact triangles. `-WorldData` builds it, plus map-wide grind rails and
vehicle / prop collision templates, into `generated/world/` (about 5-10 minutes with the Rust generators, about 2 GB); `install.ps1` then installs
them. Without it the plugin falls back to live sampling (heightfield, wall rays) around the player. (The older
skate-park prebake cells are retired: they overrode the world cache; `bake_prebake=0` in the ini.)

**Skate 3 data: `.\setup.ps1 -SkateData`.** Converts Skate 3 for Xbox 360, dumped from your own disc (`SkateDisc`: the ISO, e.g. `Skate3.iso`, or its
extracted folder) into `SkateDataDir` (`assets\`: physics, skater, HUD; `audio\`: sample cache and tuning), with
`tools/skate3/prepare-skate.py` (the Skate half of SK8V's `prepare.py`, no GTA V needed): disc, convert, audio,
audio-tuning, each resumable. It unpacks the donor engine's conversion tools
([SK8-ENGINE/skate-3-rust-engine](https://github.com/SK8-ENGINE/skate-3-rust-engine) at the pinned `cb79689`; run in
place, not copied) and builds the `skate-xma` audio decoder from SK8V's source (LGPL-2.1+, not vendored) into
`generated\work`, from the verified source zips in `downloads\` (see "What gets downloaded"), unless `SkateDonorDir` /
`SkateXma` point at copies you have. Needs a Python with numpy and Pillow (`SkatePython`); git is not needed. A few minutes and about 1.5 GB. If you already converted Skate 3 with SK8V, just set
`SkateDataDir` to that folder.

**vise-skate-gen (the world-data generator in Rust).** `tools/vise-skate-gen` is one CLI, `vise-skate-gen.exe`, that
reads the game's archives in memory (it links [vicerpf-core](https://github.com/0x000NULL/vicerpf), MIT, pinned by
commit) and writes the same files as the Python generators, byte for byte, in a fraction of the time. Today it does the
prop placement index (`placement-index`), the world collision cache (`world-cache`), the map grind rails
(`map-rails`) and the vehicle / prop templates (`entity-bounds`), and (setup steps a, b) the board model (`board-zdr`)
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

Other switches: `-CheckOnly` (dependency check only), `-SkipGenerate`, `-SkipBuild`, `-Config <file>`.

Building by hand (no generated files needed to build; run the generators before installing):

```powershell
cd runtime; cargo build --release; cd ..   # from runtime\, so rust-toolchain.toml (1.98.1) applies
cmake -S . -B build -G "Visual Studio 18 2026" -A x64 -DVISE_SDK_DIR=<VISE>\sdk\include
cmake --build build --config Release
```

`-DVISE_SKATE_TESTS=ON` adds the standalone tests (`object_rails_test`, `world_cache_test`, `ped_shapes_test`,
`skate_data_test`; no game needed). `ctest --test-dir build -C Release` runs `skate_data_test`: the loader on
synthetic files and, when `generated/data` exists at configure time, on the real `.bin` files compared entry by entry
with the generators' reference headers.

## Use

In game: hold LB for the skate card, LB + Back for the skate menu (VISE Menu > Skate is a small fallback). Settings are in `vise-skate.ini` (every key is documented
there; plugins are read at game start). Collision: `body_coll_skating=cars` (default) lets the skater's body hit
only cars while riding (fixes catching in bowls and floor clipping at speed) and `body_coll_walking=1` the map on foot
and in bails; the card's Debug page has one row each for Skater body, GTA ped and Board deck: A draws its collision
shapes, X switches its skating collision (body: Off / Cars / On), B its walking collision. Logs: `<VISE folder>\vise.log` (lines `[skate]`) and `<VISE folder>\plugins\skate\skatev-runtime.log`.

## Repository layout

| Path | What |
|---|---|
| `src/` | the plugin |
| `runtime/` | the Skate runtime `SkateVRuntime.dll` (Rust workspace; Apache-2.0): SK8V's crates, the patched Skate engine (`skate/`), donor HUD modules (`upstream/`), `include/skatev_runtime.h`, SK8V's engine patches for reference (`patches/skate/`, already applied) |
| `tools/skate3/` | Skate 3 data conversion (`-SkateData`; SK8V's scripts, Apache-2.0) |
| `tests/` | standalone tests of the pure parts; `tests/scenarios/` live game scenarios ([docs/testing.md](docs/testing.md), [tests/scenarios/README.md](tests/scenarios/README.md)) |
| `tools/test/` | `vise-test-bridge.ps1`: drives the running game through the test bridge (ini `test_bridge=1`, developers only) |
| `tools/vise-skate-gen/` | the generators in Rust (`vise-skate-gen.exe`, the default) |
| `tools/gen/` | generators (Python reference) + `skate_rail_census` (Rust); `skate_paths.py` resolves the configured paths |
| `Setup - Player.cmd`, `Setup - Developer.cmd`, `setup-gui.ps1` | the setup wizard |
| `downloads.json`, `downloads/` | pinned external files (`downloads/` not committed; the release pre-fills it) |
| `tools/automesh`, `tools/card_render`, `tools/clearance`, `tools/mapapproach` | offline harnesses (not part of the build) |
| `tools/debug-view/` | stutter debug view: open `index.html` in Chrome / Edge, follow the VISE folder live (numbers from `plugins\skate\skate-stats.jsonl`, one record a second written by the plugin) or open the logs (`?selftest`; header of `app.js` explains the time axis) |
| `setup.ps1`, `install.ps1`, `setup.config.example.ps1`, `tools/skate-config.ps1` | setup, install, configuration |
| `generated/` | **not committed**: everything built from your game files |

## Licence

MIT, see [LICENSE](LICENSE), **except `runtime/` and `tools/skate3/`**: Apache License 2.0
([runtime/LICENSE](runtime/LICENSE), [runtime/NOTICE](runtime/NOTICE)).

Credits: the Skate runtime is [becaring/SK8V](https://github.com/becaring/SK8V)'s (Apache-2.0); the Skate engine is
chasmlol's, from the [2010 Rust Rewrite Mashup](https://github.com/chasmlol/2010-rust-rewrite-mashup) (a fork of
vladtrc's IW4L, Apache-2.0); the HUD modules and the Skate 3 asset pipeline are chasmlol's
[SK8-ENGINE/skate-3-rust-engine](https://github.com/SK8-ENGINE/skate-3-rust-engine) at `cb79689`, used under his
Apache-2.0 grant; VISE (MIT) by letilav0. Details: [NOTICE](NOTICE).
