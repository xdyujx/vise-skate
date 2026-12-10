# vise-skate

Skate 3 skateboarding in **GTA VI** (story mode, offline): a [VISE](https://github.com/letilav0/VISE) plugin
(`vise-skate.asi`) that runs [SK8V](https://github.com/becaring/SK8V)'s Skate 3 engine runtime inside the game. You
ride Skate 3's physics, tricks, grinds, bails and sounds on GTA VI's streets, with the game's own collision (the world cache), cars and
pedestrians as obstacles.

**Experimental** (version 0.10.0-exp). Built for and tested only on GTA VI **Xbox Series build 1.0.2.1** run on PC
through the larp launcher, with VISE installed.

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
| larp launcher + VISE | VISE installed into larp's `bin` folder (tested with upstream 0f79f01, v0.3.2+) | loads the plugin; `vise-vfs` streams the board model |
| VISE checkout | [letilav0/VISE](https://github.com/letilav0/VISE) | SDK headers `sdk/include` (`vise.h`, `vise_game.hpp`) |
| SK8V checkout | SK8V 1.1.10 + the GTA VI port: the fork xdyujx/SK8V (see below) | `host/include/skatev_runtime.h`, the runtime `SkateVRuntime.dll`, the rail census tool |
| Skate 3 data | converted by SK8V's own setup from your copy of Skate 3 (`skate-data\assets`, `skate-data\audio`) | the simulation, sounds, trick fonts (without it: layer mode) |
| vicerpf | RPF9 archive tool (`vicerpf.exe`, built with cargo) | reading the game archives |
| Python | 3.12+ (stdlib only) | the generators in `tools/gen` |
| CMake + MSVC | CMake 3.24+, Visual Studio 2026 Build Tools (x64, C++20) | building the plugin |
| Rust | cargo (stable; SK8V pins its own toolchain for the runtime) | the rail census tool, the SK8V runtime |

### SK8V: the GTA VI port fork

vise-skate needs SK8V's runtime with the GTA VI port changes. They are one commit (`ad6924b`) on top of SK8V 1.1.10 in
the fork [xdyujx/SK8V](https://github.com/xdyujx/SK8V) (branch `main`):

```powershell
git clone https://github.com/xdyujx/SK8V.git
```

The commit adds the runtime export `sv_set_host_world` (host-world triangles; ABI stays 8), `sv_add_velocity` and the
overlay patches `patches/skate/0050`-`0053` (velocity boost, bail reset on foot, GTA-style vertical look, Hulk host
contacts). These changes are not in SK8V's upstream. Then follow SK8V's own README in that checkout: convert your
Skate 3 copy with its setup and build the runtime with `tools/build-rust.ps1` (it produces
`build/runtime/SkateVRuntime.dll`). Point `Sk8vDir` in `setup.config.ps1` at that checkout.

## Setup

1. Copy `setup.config.example.ps1` to `setup.config.ps1` and set your paths (game dump, vicerpf, Python, CMake, VISE,
   SK8V, Skate 3 data, larp's bin folder). Every value can also be given as an environment variable
   `VISE_SKATE_<Name>` (e.g. `VISE_SKATE_GameDir`).
2. Run `.\setup.ps1` in PowerShell from the repository folder. It:
   1. checks every dependency (paths, versions, the game build) and names each missing one;
   2. builds the offline rail census tool (`tools/gen/skate_rail_census`, against SK8V's runtime crate);
   3. runs the generators against your game files, in order, into `generated/`:

      | Step | Generator | Output |
      |---|---|---|
      | a | `gen_skateboard_zdr.py` | `mods/stream/vise_skate/mint_skateboards_dsp_01a.zdr`: the board model |
      | b | `gen_skate_board_models.py` | `data/board_models.json`: the board picker's models |
      | c | `gen_skate_ramp_models.py` | `include/ramp_models_data.hpp`: placeable ramps with their collision |
      | d | `gen_skate_previews.py` | `include/skate_previews_data.hpp`: card thumbnails |
      | e | `gen_skate_park_rails.py` | `include/park_rails_data.hpp`: skate park rails |

      Existing outputs are kept (`-Force` regenerates). The first run takes a few minutes.
   4. configures and builds the plugin with CMake: `build\Release\vise-skate.asi`.
3. Install with the game closed: `.\install.ps1` (or `.\setup.ps1 -Install`). It copies into larp's `bin` folder:
   `plugins\vise-skate.asi` + `vise-skate.ini` (with `data_root` / `audio_cache` set from `SkateDataDir`),
   `plugins\skate\SkateVRuntime.dll`, `mods\stream\vise_skate\*.zdr` and, after `-WorldData`, the world data. If the
   game is running, a dialog asks whether to close it, install and restart it; `-ForceClose [-Restart]` does that
   without asking. Replaced files are backed up first.

**World collision: `.\setup.ps1 -WorldData` (recommended).** The world cache (`worldcache` tiles: the map's own
static collision, decoded offline from the game's `.zbn` bounds into 64 m tiles) is the world collision source: the
plugin streams the tiles near the player as exact triangles. `-WorldData` builds it, plus map-wide grind rails and
vehicle / prop collision templates, into `generated/world/` (tens of minutes, about 2 GB); `install.ps1` then installs
them. Without it the plugin falls back to live sampling (heightfield, wall rays) around the player. (The older
skate-park prebake cells are retired: they overrode the world cache; `bake_prebake=0` in the ini.)

Other switches: `-CheckOnly` (dependency check only), `-SkipGenerate`, `-SkipBuild`, `-Config <file>`.

Building by hand once `generated/` is filled:

```powershell
cmake -S . -B build -G "Visual Studio 18 2026" -A x64 -DVISE_SDK_DIR=<VISE>\sdk\include -DSK8V_DIR=<SK8V>
cmake --build build --config Release
```

CMake stops with a message naming `setup.ps1` when a generated header is missing. `-DVISE_SKATE_TESTS=ON` adds the
standalone tests (`object_rails_test`, `world_cache_test`, `ped_shapes_test`; no game needed).

## Use

In game: VISE Menu > Skate, or hold LB for the skate card. Settings are in `vise-skate.ini` (every key is documented
there; plugins are read at game start). Logs: `bin\vise.log` (lines `[skate]`) and `bin\plugins\skate\skatev-runtime.log`.

## Repository layout

| Path | What |
|---|---|
| `src/` | the plugin |
| `tests/` | standalone tests of the pure parts |
| `tools/gen/` | generators (Python) + `skate_rail_census` (Rust); `skate_paths.py` resolves the configured paths |
| `tools/automesh`, `tools/card_render`, `tools/clearance`, `tools/mapapproach` | offline harnesses (not part of the build) |
| `setup.ps1`, `install.ps1`, `setup.config.example.ps1`, `tools/skate-config.ps1` | setup, install, configuration |
| `generated/` | **not committed**: everything built from your game files |

## Origin

Imported from the author's private development repository, main branch at commit `088f7a4` ("Debug: Use auto
collision switch ..."; `src/` and `tests/` identical), with the game-derived files moved out to `generated/`, the
ini keys of `909f6ff` / `088f7a4` (`bake_prebake=0`, `auto_collision=1`) and local paths blanked in `vise-skate.ini`. Later changes there can be
ported here as patches of `src/`, `tests/`, `tools/`, `vise-skate.ini` and `CMakeLists.txt`.

## Licence

MIT, see [LICENSE](LICENSE). Third-party work (SK8V, Apache-2.0; VISE, MIT) and what is used from it:
[NOTICE](NOTICE).
