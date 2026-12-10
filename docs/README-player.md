# vise-skate: player install

Skate 3 skateboarding in GTA VI (story mode, offline), as a VISE plugin. Unofficial fan project; unaffiliated with
Rockstar Games, Take-Two Interactive or Electronic Arts. This folder holds **no game files**: everything game-derived is
converted on your PC from your own copies of the games and stays on your PC.

## You need

- GTA VI, Xbox Series build **1.0.2.1** dump, running on PC through **larp** with **VISE** installed
- your **Skate 3** (Xbox 360) disc image (`.iso`) or extracted disc folder
- a controller
- about 5 GB free disk space; 45-75 minutes the first time (about 15 without the world data)

## Install

1. Unzip this folder anywhere (not inside the game folder).
2. Double-click **Setup - Player.cmd**.
3. Check the GTA VI folder and the Skate 3 disc (usually found for you), then press **Install**.
4. Wait for "All set". If the game was running, you are asked before it is closed.

Nothing else to install: if no suitable Python is found, the official embeddable Python with numpy and Pillow (about
31 MB) is downloaded into `python\` here. The Skate 3 conversion also downloads the pinned open-source conversion
tools it needs (listed in `tools\skate3\upstreams.lock.json`).

## Play

1. Start the game from larp.
2. Open VISE Menu > Skate, or hold LB for the skate card.

The ramps, the card's model pictures and the skate park's rails are built from your own GTA VI files by the setup
and installed to larp's `bin\plugins\skate\data\` (nothing from the game ships in this zip). If the Ramps page says
"Ramp models not generated: run Setup", run Setup - Player.cmd again.

Settings: `vise-skate.ini` in larp's `bin\plugins\` folder (every key is documented there; read at game start). Logs:
larp's `bin\vise.log` (lines `[skate]`) and `bin\plugins\skate\skatev-runtime.log`. The setup log is in
`build\setup-logs\`.

## Options (Advanced, on the setup page)

| Option | Default | What |
|---|---|---|
| Convert Skate 3 data | on | physics, skater, HUD and sounds from your disc; off = layer mode |
| World data | on | the city's exact collision and grind rails (30-60 min, ~2 GB); off = the ground is sampled live |
| Regenerate everything | off | rebuild files that already exist |
| Goofy stance | off | right foot forward |
| Close and restart the game without asking | off | otherwise a dialog asks first |

Reinstall or change an option: run Setup - Player.cmd again; finished steps are kept, so it is quick.

## Licences

vise-skate: see `LICENSE` and `NOTICE`. The Skate runtime (`bin\SkateVRuntime.dll`, `bin\xex_image.exe`): Apache-2.0,
`runtime\LICENSE` and `runtime\NOTICE`. `bin\skate-xma.exe`: LGPL-2.1-or-later, licence text and source location in
`licenses\skate-xma\`. `bin\vicerpf.exe` (when present): MIT, `licenses\vicerpf\LICENSE`. The portable Python is
downloaded from python.org and PyPI under their own licences.
