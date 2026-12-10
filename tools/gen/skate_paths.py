"""Paths shared by vise-skate's generators (tools/gen/*.py).

The generators read the user's own GTA VI game dump and write game-derived files into the repo's ignored
`generated/` folder. setup.ps1 sets the environment from setup.config.ps1; the generators can also be run by hand
with the same variables set:

  VISE_SKATE_GAME       game dump folder: game_scarlett_master.exe (1.0.2.1) + the .rpf archives (required)
  VISE_SKATE_VICERPF    vicerpf.exe (RPF9 tool; default: vicerpf.exe on PATH)
  VISE_SKATE_GENERATED  output folder (default: <repo>/generated)
  VISE_SKATE_CENSUS     skate_rail_census.exe (default: built by setup.ps1 under generated/work/skate_rail_census)
  VISE_SKATE_BIN        larp's bin folder, for the optional install-only data (default:
                        %LOCALAPPDATA%/CNF-Larp-Community/bin)
  VISE_SKATE_PROGRESS   set (by setup.ps1): progress() prints '##VS progress pct=.. msg=".."' lines (the setup
                        progress protocol, tools/setup-ui.ps1)

Layout under generated/ (nothing here is committed):
  include/                 reference C++ headers (ramp_models_data.hpp, skate_previews_data.hpp, park_rails_data.hpp):
                           tests and offline tools only; the plugin does not include them (2026-12-09 runtime-data)
  mods/stream/vise_skate/  the edited board model (vise-vfs loose file)
  prebake/                 (retired 2026-12-09) old park prebake cells: no longer generated or installed
  world/                   setup.ps1 -WorldData: worldcache/ (world collision tiles), rails_prebake/, bounds/
  data/                    the plugin's runtime data files (skate_previews.bin, ramp_models.bin, park_rails.bin:
                           installed to bin/plugins/skate/data/; format in skate_datafile.py) + intermediate
                           catalogues (board_models.json, ramp_models.json, park_assets.json, previews/)
  work/                    extraction / conversion caches (work/extracted/... mirrors the archive paths)
"""
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.normpath(os.path.join(HERE, '..', '..'))


def _env(name, default=None):
    v = os.environ.get(name, '').strip()
    return os.path.normpath(v) if v else default


GEN = _env('VISE_SKATE_GENERATED', os.path.join(REPO, 'generated'))
WORKROOT = os.path.join(GEN, 'work')            # stands in for the old workspace root (extracted/... below it)
DATA = os.path.join(GEN, 'data')                # catalogues (was code/data/skate in the modding workspace)
INCLUDE = os.path.join(GEN, 'include')
PREBAKE = os.path.join(GEN, 'prebake')
# The edited rack drawable ships under mint_counter_deli_04a, an archetype no map section places, so it is never
# resident before vise-vfs binds (2026-12-10 board-archetype; the rack's own name raced the shop racks).
ZDR = os.path.join(GEN, 'mods', 'stream', 'vise_skate', 'mint_counter_deli_04a.zdr')
VICERPF = _env('VISE_SKATE_VICERPF', 'vicerpf.exe')
CENSUS = _env('VISE_SKATE_CENSUS', os.path.join(WORKROOT, 'skate_rail_census', 'target', 'release',
                                                  'skate_rail_census.exe'))
BIN = _env('VISE_SKATE_BIN', os.path.join(os.environ.get('LOCALAPPDATA', ''), 'CNF-Larp-Community', 'bin'))

_game = _env('VISE_SKATE_GAME')
if not _game or not os.path.isfile(os.path.join(_game, 'game_scarlett_master.exe')):
    sys.exit('VISE_SKATE_GAME must point at your GTA VI 1.0.2.1 game dump (the folder holding '
             'game_scarlett_master.exe and the .rpf archives); got: %r. Run setup.ps1 or set it.' % _game)
# Forward slashes: archive paths below it are joined with '/' (vicerpf reads nested archives that way).
GAME = _game.replace('\\', '/')
GAME_EXE = os.path.join(_game, 'game_scarlett_master.exe')

for _d in (GEN, WORKROOT, DATA, INCLUDE):
    os.makedirs(_d, exist_ok=True)


def game(rel):
    """Absolute path of an archive path relative to the game dump (e.g. 'levels.rpf/levels/...')."""
    return GAME + '/' + rel


_PROGRESS = bool(os.environ.get('VISE_SKATE_PROGRESS'))
_last = [0.0, -100.0]


def progress(done, total, msg='', lo=0.0, hi=100.0):
    """Report progress to setup.ps1 (only when VISE_SKATE_PROGRESS is set): done/total of a loop, mapped into
    [lo, hi] percent of the whole generator run. Throttled to a few lines a second."""
    if not _PROGRESS or total <= 0:
        return
    pct = lo + (hi - lo) * min(1.0, done / float(total))
    now = time.time()
    if done < total and now - _last[0] < 0.25 and pct - _last[1] < 1.0:
        return
    _last[0], _last[1] = now, pct
    msg = str(msg).replace('"', "'").replace('\n', ' ')
    print('##VS progress pct=%.1f msg="%s"' % (pct, msg), flush=True)
