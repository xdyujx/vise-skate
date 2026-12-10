# vise-skate: player install

Skate 3 skateboarding in GTA VI (story mode, offline), as a VISE plugin. Unofficial fan project; unaffiliated with
Rockstar Games, Take-Two Interactive or Electronic Arts. This folder holds **no game files**: everything game-derived is
converted on your PC from your own copies of the games and stays on your PC.

## You need

- GTA VI, Xbox Series build **1.0.2.1** dump, running on PC through **larp** with **VISE** installed
- **Skate 3 for Xbox 360 as an ISO** (e.g. `Skate3.iso`, a dump of your own disc), or its extracted folder
- a controller
- about 5 GB free disk space; 15-25 minutes the first time (5-10 without the world data)

## Install

1. Unzip this folder anywhere (not inside the game folder).
2. Double-click **Setup - Player.cmd**.
3. Check the GTA VI folder and the Skate 3 ISO (usually found for you), then press **Next**.
4. On the **Downloads** page, get what is listed: **Download**, or **Open link** to download it in your own browser
   and then **I have it...** to pick the file. Then press **Install**.
5. Wait for "All set". If the game was running, you are asked before it is closed.

Nothing else to install, and nothing is downloaded behind your back: the Downloads page lists every file setup needs
from the internet, each pinned and checked (SHA-256 or commit id) before use, kept in `downloads\` here.

## What gets downloaded

| Item | Why | Licence | Bundled |
|---|---|---|---|
| [skate-3-rust-engine](https://github.com/SK8-ENGINE/skate-3-rust-engine) @ `cb79689` (source zip) | converts your Skate 3 ISO ("Convert Skate 3 data") | its asset tools Apache-2.0 by grant; most of the rest has no licence, so it cannot be bundled | no: the Downloads page |
| [Python 3.13.15 embeddable](https://www.python.org/downloads/release/python-31315/) | only for "Convert Skate 3 data", and only if no Python 3.12+ with numpy + Pillow is found | PSF-2.0 | yes, `downloads\` |
| [numpy 2.2.6](https://pypi.org/project/numpy/2.2.6/) wheel | with the portable Python | BSD-3-Clause + bundled-library notices | yes, `downloads\` |
| [Pillow 11.3.0](https://pypi.org/project/pillow/11.3.0/) wheel | with the portable Python | MIT-CMU (HPND) | yes, `downloads\` |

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
| Convert Skate 3 data | on | physics, skater, HUD and sounds from your Skate 3 ISO; off = layer mode |
| World data | on | the city's exact collision and grind rails (5-10 min, ~2 GB); off = the ground is sampled live |
| Regenerate everything | off | rebuild files that already exist |
| Goofy stance | off | right foot forward |
| Close and restart the game without asking | off | otherwise a dialog asks first |

Reinstall or change an option: run Setup - Player.cmd again; finished steps are kept, so it is quick.

## Licences

vise-skate: see `LICENSE` and `NOTICE`. The Skate runtime (`bin\SkateVRuntime.dll`, `bin\xex_image.exe`): Apache-2.0,
`runtime\LICENSE` and `runtime\NOTICE`. `bin\skate-xma.exe`: LGPL-2.1-or-later, licence text and source location in
`licenses\skate-xma\`. `bin\vicerpf.exe` (when present): MIT, `licenses\vicerpf\LICENSE`. `bin\vise-skate-gen.exe` and
`bin\skate_rail_census.exe`: ours (MIT); third-party crates in `licenses\vise-skate-gen\`. The bundled Python, numpy
and Pillow files in `downloads\` (unmodified, from python.org and PyPI): their licence files and source (URL, version,
SHA-256) in `licenses\python\`, `licenses\numpy\` and `licenses\pillow\`.
