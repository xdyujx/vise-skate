# vise-skate: how the port works

vise-skate runs **SK8V**'s Skate 3 engine (a Rust rewrite, `SkateVRuntime.dll`, C ABI 8) inside GTA VI 1.0.2.1 as a
**VISE** plugin. SK8V was written for GTA V: a ScriptHookV host feeds the runtime the world and the pad, and places
the ped, board and camera from its output. vise-skate replaces that host for GTA VI and keeps the runtime.

Source comments cite "PORT.md section N": that is the project's full development log (not in this repository). This
page is its condensed overview.

## Architecture

```
GTA VI script thread (VISE tick, ~41 Hz)                    SkateVRuntime.dll (SK8V + GTA VI port, runtime/)
vise-skate.asi tick                                         worker thread, fixed 60 Hz
  host world: heightfield / walls / rails / world cache --->  sv_set_host_world(triangles)
  cars, peds, props as dynamic bodies                  --->  sv_set_dynamic_bodies / sv_set_ped_parts
  pad (SDL3 getters or XInput) -> SvPad                --->  sv_step(SvInput)
  hold the player (freeze, collision / gravity off)
  place ped, pose skeleton, board prop, camera         <---  sv_get_output / character pose / board pose
  reactions (ragdoll, car impulses)                    <---  sv_get_dynamic_impulses
  audio (WASAPI / XAudio2, own output)                 <---  runtime audio emitters
  HUD overlay window (trick display, gamepad card)
```

Rules the code follows (VISE conventions): natives only from the tick; no waits or fibers in C++ (work is spread
across ticks as state machines); async natives through the task-token pattern; every engine (RVA) call is checked
against the build (image size + timestamp), its prologue bytes, SEH-wrapped and switched off after a fault. Menu and
overlay callbacks only set atomics; the tick acts on them.

**Layer mode**: with `data_root=` empty the runtime DLL is loaded and checked but the simulation is never created;
everything except skating itself (sampling, pad, hold, menus) still runs.

## Pieces (src/)

| Area | Files | What |
|---|---|---|
| Driver | `plugin_entry.cpp`, `transition.cpp` | ini, runtime load + ABI check, start / stop, hold / place, per-tick driver, VISE Menu pages |
| Pose | `skeleton.cpp`, `pose.cpp`, `cloth.cpp`, `garments.cpp`, `secmo.cpp`, `ainj.cpp`, `bonewatch.cpp` | Skate's skeleton pose written onto the GTA ped (and its garment skeletons) |
| Board | `board.cpp` | the board prop (a rewritten shop-rack model, streamed by vise-vfs) and the board picker (other props as boards) |
| Camera | `camera.cpp` | script camera from the runtime's camera, gameplay-camera sync |
| Controls | `controls.cpp`, `controls_table.hpp` | GTA control suppression while skating (action id table of the exe: hashes + names) |
| Audio | `audio_out.cpp` | Skate 3 sounds through a separate Windows audio output |
| Host world | `world_fine.cpp`, `world_walls.cpp`, `world_edges.cpp` + `edges_core.cpp`, `world_rails.cpp`, `rail_clearance.cpp` | live sampling (ground heightfield, fine lattice for stairs / curbs, wall rays, skatable edges), grind rails, rail clearance volumes |
| Baked world | `world_cache.cpp` + `world_cache_core.hpp`, `world_bake.cpp`, `bake_tool.cpp`, `bake_clean.cpp`, `bake_panel.cpp` | the world cache (exact map collision tiles, built offline from the game's `.zbn`: the world collision source) streamed near the player; cells baked in game |
| Dynamic world | `world_dynamic.cpp`, `entity_bounds.cpp`, `ped_shapes_core.hpp`, `reactions.cpp`, `aim_mark.cpp` | cars, peds and props as moving collision (exact templates when generated), hit reactions |
| Placeables | `ramps.cpp`, `ramps_store.hpp`, `forge.cpp`, `object_rails.cpp` | placeable ramps / ledges / rails, a controller park editor, user-authored rails per object |
| UI | `skate_ui.cpp`, `marker.cpp`, `quickmenu.cpp`, `pad_menu.cpp`, `hud_overlay.cpp`, `trick_hud.cpp`, `log_panel.cpp`, `collision_view.cpp` | game-UI hints, hold-LB card menu, d-pad legend, trick display, collision debug view |
| Perf | `perf.cpp` | FPS / tick cost profile |

## Game-derived data (generated, never committed)

| File | Generator (tools/gen) | Used by |
|---|---|---|
| `generated/mods/stream/vise_skate/mint_skateboards_dsp_01a.zdr` | `gen_skateboard_zdr.py`: the shop rack's drawable rewritten in place into one deck + trucks + wheels | `board.cpp` (installed as a vise-vfs loose file) |
| `generated/data/ramp_models.bin` | `gen_skate_ramp_models.py`: ramp / ledge / rail props with their exact collision triangles | `ramps.cpp`, `forge.cpp` (loaded by `skate_data.cpp`) |
| `generated/data/skate_previews.bin` | `gen_skate_previews.py`: 128 px thumbnails rendered from each model's mesh + texture | `hud_overlay.cpp` card (loaded by `skate_data.cpp`) |
| `generated/data/park_rails.bin` | `gen_skate_park_rails.py` (+ `skate_rail_census`, SK8V's own rail finder): skate park rails, prop rail templates | `world_rails.cpp` (loaded by `skate_data.cpp`) |
| `generated/world/worldcache/` (`setup.ps1 -WorldData`) | `gen_skate_world_cache.py`: the map's static collision (`.zbn`) as compact 64 m tiles: **the world collision source** | `world_cache.cpp` |
| `generated/world/rails_prebake/`, `generated/world/bounds/` (`-WorldData`) | `gen_skate_map_rails.py` (map-wide grind rails), `gen_skate_entity_bounds.py` (vehicle / prop collision templates) | `world_rails.cpp`, `entity_bounds.cpp` |
| `generated/data/props.svpm` (`-WorldData`; else baked by the runtime at game start) | `vise-skate-gen prop-bake`: every props-folder and vehicle model's collision model (`svwc::zbn::decode_prop`), installed to `plugins\skate\cache\`. Without it the runtime runs the same bake itself when the file is missing or stale (format or translation version), with the generator and `names.txt` installed in `plugins\skate\bake\` and the game folder from the ini's `game_dir` (`install.ps1` sets it from `GameDir`) | the runtime's prop store (`prop_store.rs`, `prop_bake_job.rs`) |

The three `.bin` files are **runtime data files** (2026-12-09): installed to `bin\plugins\skate\data\` (ini
`data_dir`) and read at plugin startup, validated (magic, format version, game build 1.0.2.1, size, CRC-32; format in
`tools/gen/skate_datafile.py`); the plugin compiles none of it in. Missing / invalid: logged, and the card shows the
skateboard icon, the Ramps page says "Ramp models not generated: run Setup", the park has no extra rails. The same
generators write reference headers into `generated/include/*_data.hpp` for `tests/skate_data_test.cpp` and offline
tools (`tools/card_render`, `tools/automesh`, `gen_skate_map_rails.py`).

The old ss_24 park prebake cells (`gen_skate_park_prebake.py`, `bake_prebake`) are retired: they overrode the exact
world cache. The loader stays in `world_bake.cpp`, off by default (`bake_prebake=0`).

Model keys are the low 64 bits of MurmurHash3 x64_128 of the lowercase model name; control hashes are joaat of the
`INPUT_*` names. `zbn.py` decodes GTA VI's phBound composites (static map bounds and the bounds embedded in props).

## GTA VI specifics the code relies on

Entity handles and `Vector3` are 16 bytes (2 cells); headings and camera rotations are radians; model keys are
64-bit; the player is held frozen with collision and gravity off while the runtime moves it; `GET_CLOSEST_VEHICLE`
is avoided (it faults near seatless vehicles: nearby lists are used instead). Everything was written for and checked
against build 1.0.2.1 only.
