# Modified by xdyujx for GTA VI (vise-skate), 2026-12-09: the Skate 3 half of SK8V tools/prepare.py (Apache-2.0,
# runtime/LICENSE): stages disc, convert, audio and audio-tuning only, no GTA V. Output layout = the plugin's
# SkateDataDir (assets\ + audio\ side by side, as install.ps1 expects). setup.ps1 -SkateData runs it.
"""Prepares the Skate 3 data vise-skate's runtime reads, from the user's own Skate 3 (Xbox 360) disc.

    python -B tools/skate3/prepare-skate.py --skate <Skate 3 ISO or extracted folder> --out <SkateDataDir>
        --work <scratch folder> --decoder <skate-xma.exe> --xex-tool <xex_image.exe> [--redo STAGE]

Writes <out>/assets (convert-skate-data.py: core, character, hud), <out>/audio (prepare-skate-audio.py) and
<out>/audio/{grain,component}-tuning.bin (prepare-audio-tuning.py). Each stage leaves a receipt in <out>/.stages; a
rerun skips stages whose receipt matches (same scripts, same disc); --redo reruns one stage and all after it.
The donor engine tree (tools/asset_pipeline, run in place) comes from VISE_SKATE_DONOR. Needs numpy and Pillow (the
donor's own pins: numpy 2.2.6, Pillow 11.3.0). Output is the user's own game data: never commit or share it.
"""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path

import xiso

HERE = Path(__file__).resolve().parent


def sha256_file(path):
    with Path(path).open('rb') as f:
        return hashlib.file_digest(f, 'sha256').hexdigest()


def progress(pct, msg):
    """setup.ps1 progress protocol (tools/setup-ui.ps1): only when VISE_SKATE_PROGRESS is set."""
    if os.environ.get('VISE_SKATE_PROGRESS'):
        print('##VS progress pct=%.1f msg="%s"' % (pct, str(msg).replace('"', "'")), flush=True)


def py(script, *args):
    subprocess.run([sys.executable, '-B', str(HERE / script), *map(str, args)], check=True)


class Prepare:
    def __init__(self, a):
        self.a = a
        self.out = a.out.resolve()
        self.work = a.work.resolve()
        self.disc = a.skate.resolve() if a.skate.is_dir() else self.work / 'disc'
        self.assets = self.out / 'assets'
        self.audio = self.out / 'audio'
        self.receipts = self.out / '.stages'

    def stages(self):
        # (name, scripts whose change invalidates it, function)
        return [
            ('disc', ['xiso.py'], self.stage_disc),
            ('convert', ['convert-skate-data.py', '_common.py'], self.stage_convert),
            ('audio', ['prepare-skate-audio.py'], lambda: py(
                'prepare-skate-audio.py', '--skate-data', self.disc, '--out', self.audio, '--decoder', self.a.decoder)),
            ('audio-tuning', ['prepare-audio-tuning.py'], lambda: py(
                'prepare-audio-tuning.py', '--collections', self.assets / 'private/stock/skater-collections.json',
                '--out', self.audio / 'grain-tuning.bin', '--component-out', self.audio / 'component-tuning.bin',
                '--xex', self.disc / 'default.xex', '--xex-tool', self.a.xex_tool)),
        ]

    def stage_disc(self):
        if self.a.skate.is_dir():
            missing = [p for p in xiso.NEEDED if not (self.disc / p).is_file()]
            if missing:
                raise SystemExit(f'{self.disc} is not an extracted Skate 3 disc: missing {", ".join(missing)}')
            return
        xiso.extract_needed(self.a.skate, self.disc)

    def stage_convert(self):
        # convert-skate-data.py replaces its whole --out folder: convert beside, then move assets\ in, so audio\
        # (and anything else the user keeps in SkateDataDir) survives.
        conv = self.work / 'convert'
        py('convert-skate-data.py', '--xex', self.disc / 'default.xex', '--out', conv)
        self.out.mkdir(parents=True, exist_ok=True)
        if self.assets.exists():
            shutil.rmtree(self.assets)
        (conv / 'assets').rename(self.assets)
        for name in ('receipt.json', 'conversion.log'):
            if (conv / name).is_file():
                shutil.copyfile(conv / name, self.out / name)
        shutil.rmtree(conv, ignore_errors=True)

    def key(self, scripts):
        h = hashlib.sha256(json.dumps([str(self.a.skate.resolve())]).encode())
        for s in scripts:
            h.update(sha256_file(HERE / s).encode())
        return h.hexdigest()

    def run(self):
        self.receipts.mkdir(parents=True, exist_ok=True)
        stages = self.stages()
        if self.a.redo and self.a.redo not in [s[0] for s in stages]:
            raise SystemExit(f'--redo: no stage {self.a.redo}')
        force = False
        # rough share of each stage in a first run (the audio decode and the conversion dominate)
        weight = {'disc': 10, 'convert': 45, 'audio': 40, 'audio-tuning': 5}
        total = float(sum(weight.get(s[0], 10) for s in stages))
        at = 0.0
        for k, (name, scripts, fn) in enumerate(stages):
            progress(100 * at / total, 'stage %s (%d / %d)' % (name, k + 1, len(stages)))
            at += weight.get(name, 10)
            receipt, key = self.receipts / f'{name}.json', self.key(scripts)
            force = force or name == self.a.redo
            if not force and receipt.exists() and json.loads(receipt.read_text())['key'] == key:
                print(f'== {name}: done (receipt current)', flush=True)
                continue
            if name != 'disc' and not (self.disc / 'default.xex').is_file():
                self.stage_disc()  # --clean removed the disc extraction
            print(f'== {name}', flush=True)
            receipt.unlink(missing_ok=True)
            t = time.time()
            fn()
            receipt.write_text(json.dumps({'key': key, 'seconds': round(time.time() - t, 1)}))
            print(f'   {name} took {time.time() - t:.0f} s', flush=True)
            force = True

    def verify(self):
        need = [self.assets / 'private/stock/skater-collections.json', self.assets / 'private/skater.glb',
                self.assets / 'private/hud/runtime/trickdisplay.json',
                self.audio / 'grain-tuning.bin', self.audio / 'component-tuning.bin']
        missing = [str(p) for p in need if not p.exists()]
        manifest = self.audio / 'manifest.json'
        if not manifest.is_file():
            missing.append('audio manifest')
        else:
            m = json.loads(manifest.read_text(encoding='utf-8'))
            if m.get('format') != 'skatev-audio-cache' or not m.get('complete'):
                missing.append('audio cache incomplete')
        if missing:
            raise SystemExit('prepared Skate data incomplete:\n  ' + '\n  '.join(missing))
        print(f'Skate 3 data ready: {self.out}', flush=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--skate', type=Path, required=True, help='Skate 3 (Xbox 360) disc image, or its extracted folder')
    ap.add_argument('--out', type=Path, required=True, help='SkateDataDir: gets assets\\ and audio\\')
    ap.add_argument('--work', type=Path, required=True, help='scratch folder (disc extraction, conversion stage)')
    ap.add_argument('--decoder', type=Path, required=True, help='skate-xma.exe')
    ap.add_argument('--xex-tool', type=Path, required=True, help='xex_image.exe (runtime/xex-image)')
    ap.add_argument('--redo', help='rerun this stage and everything after it')
    ap.add_argument('--clean', action='store_true', help='afterwards delete the disc extraction (ISO input only)')
    a = ap.parse_args()
    if not a.skate.exists():
        raise SystemExit(f'Skate 3 disc not found: {a.skate}')
    p = Prepare(a)
    p.run()
    p.verify()
    if a.clean and not a.skate.is_dir():
        shutil.rmtree(p.work / 'disc', ignore_errors=True)


if __name__ == '__main__':
    main()
