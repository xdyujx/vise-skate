"""Apply a camera edit to a locally converted Skate 3 collection."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import struct
import tempfile


def number(fields, key, value, kind='EA::Reflection::Float'):
    field = fields[key]
    if field['type'] != kind or len(bytes.fromhex(field['data'])) != 4:
        raise ValueError(f'Unexpected type for {key}')
    fmt = '>f' if kind == 'EA::Reflection::Float' else '>I'
    field['data'] = struct.pack(fmt, value).hex().upper()


def shots(db):
    result = {}
    for entry in db['collections']:
        if entry['class'] == 'camera_shots':
            name = entry['key']
            if name in result:
                raise ValueError(f'Duplicate camera shot {name}')
            result[name] = entry
    return result


def render(data, edit):
    db = json.loads(data)
    if db.get('version') != 1:
        raise ValueError('Expected converted collections version 1')
    edit(db)
    return json.dumps(db).encode()


def update(path, name, edit, *, check=False, restore=False):
    """Key each backup by the *result*, so undo cannot discard later edits."""
    current = path.read_bytes()
    target = current if restore else render(current, edit)
    if not restore and (target == current or json.loads(target) == json.loads(current)):
        return 'Already applied'
    digest = hashlib.sha256(target).hexdigest()
    backup = path.with_name(f'{path.name}.{name}.{digest}.bak')
    if restore:
        if not backup.is_file():
            raise ValueError('No matching backup. Undo later edits first.')
        target = backup.read_bytes()
        if render(target, edit) != current:
            raise ValueError('Backup does not match the current profile')
    elif check:
        return 'Compatible. No files written.'
    elif backup.exists():
        if backup.read_bytes() != current:
            raise ValueError('A different backup exists for this result')
    else:
        with backup.open('xb') as f:
            f.write(current)

    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as f:
        temp = Path(f.name)
    try:
        temp.write_bytes(target)
        if path.read_bytes() != current:
            raise ValueError('Collections changed during edit')
        os.replace(temp, path)
    finally:
        temp.unlink(missing_ok=True)
    return 'Restored' if restore else f'Applied. Backup saved at {backup}'


def main(name, edit):
    parser = argparse.ArgumentParser(description=f'Apply the {name} profile with the game closed.')
    parser.add_argument('--skate-data', required=True, type=Path, help='Converted SkateDataDir')
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--check', action='store_true', help='Validate without writing files')
    mode.add_argument('--restore', action='store_true', help='Undo this edit if it is the most recent')
    args = parser.parse_args()
    path = args.skate_data / 'assets/private/stock/skater-collections.json'
    try:
        print(update(path, name, edit, check=args.check, restore=args.restore))
    except (OSError, ValueError, KeyError, TypeError, struct.error) as error:
        parser.exit(1, f'{path}: {error}\n')
