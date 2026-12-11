# vise-skate

Skate 3 skateboarding in GTA VI (story mode, offline). Unofficial fan project, unaffiliated with Rockstar Games,
Take-Two Interactive or Electronic Arts. No game files are included: setup builds everything from your own copies of
the games, on your PC.

## You need

- GTA VI, Xbox Series build **1.0.2.1**, running on PC through **larp** with **VISE** installed
- **Skate 3 for Xbox 360 as an ISO** (e.g. `Skate3.iso`, a dump of your own disc)
- a controller, about 5 GB free disk space

## Install

1. Double-click **Setup.cmd**.
2. Check the GTA VI folder and the Skate 3 ISO (usually found for you), press **Next**.
3. On the **Downloads** page, get what is listed (**Download**, or **Open link** + **I have it...**), press **Install**.
4. Wait for "All set" (15-25 minutes the first time).

## Play

Start the game from larp, then hold **LB** for the skate card (or VISE Menu > Skate).
Controls and known issues: <https://github.com/xdyujx/vise-skate#readme>.

To change an option or reinstall, run Setup.cmd again (finished steps are kept). Settings: `vise-skate.ini` in larp's
`bin\plugins\`. Logs: larp's `bin\vise.log`; the setup log is in `files\build\setup-logs\`.

## Licences

vise-skate: MIT, `files\LICENSE` and `files\NOTICE`. The Skate runtime (`files\bin\SkateVRuntime.dll`,
`xex_image.exe`): Apache-2.0, `files\runtime\`. Everything else that ships (skate-xma, vicerpf, the generators'
crates) has its licence and source in `files\licenses\`. The Downloads page shows
each external file with its licence and pinned version.
