#!/usr/bin/env python3
"""Stage reversible Russian/community overlays; never modify original game data."""
import argparse
import hashlib
import json
from pathlib import Path
import shlex
import shutil
import subprocess
import sys

import apply_profile

ROOT = Path(__file__).resolve().parents[1]
OUTPUT = ROOT / 'build/overlays'
DEVICE = '/sdcard/BioShock2/game/overlays'
RUSSIAN = ROOT / 'pub/ru_localization/overlay/SP'
# The APK packages only the fixes tree. The other two are staged when a local Russian pack is present.
TREES = ('rus', 'fixes', 'combined') if RUSSIAN.is_dir() else ('fixes',)
# GOG Default.ini has no [ShockGame.ShockUserSettings]. The engine writes that
# section into a new Bioshock2SP.ini from class defaults (DialogSubtitles=False).
# NativeProfile copies this seed only when the user INI is absent, so an existing
# profile keeps its saved value. DefUser_int.ini seeds bindings (User.ini), not this.
DIALOG_REL = 'SP/Builds/Binaries/Default.ini'
DIALOG_SECTION = 'ShockGame.ShockUserSettings'
DIALOG_KEY = 'DialogSubtitles'
DIALOG_VALUE = 'True'


def inventory(root):
    result = {}
    for path in sorted(root.rglob('*')):
        if path.is_symlink():
            raise ValueError(f'symlink in overlay: {path}')
        if path.is_file() and path != root / 'manifest.json':
            digest = hashlib.sha256()
            with path.open('rb') as stream:
                for block in iter(lambda: stream.read(1024 * 1024), b''):
                    digest.update(block)
            result[path.relative_to(root).as_posix()] = {
                'size': path.stat().st_size, 'sha256': digest.hexdigest()}
    return result


def copy_tree(source, target):
    for path in sorted(source.rglob('*')):
        if path.is_file() and path.name != 'manifest.json':
            dest = target / path.relative_to(source)
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(path, dest)


def patch_dialog_subtitles(data):
    """Append or set DialogSubtitles=True. Other keys and bytes stay as they are."""
    text, encoding, bom = apply_profile.decode(data)
    newline = '\r\n' if '\r\n' in text else '\n'
    lines = text.splitlines(keepends=True)
    section = None
    section_line = None
    key_at = None
    next_section = None
    for index, line in enumerate(lines):
        heading = apply_profile.SECTION.match(line.rstrip('\r\n'))
        if heading:
            if section == DIALOG_SECTION.casefold() and key_at is None and next_section is None:
                next_section = index
            section = heading.group(1).casefold()
            if section == DIALOG_SECTION.casefold():
                section_line = index
            continue
        if section != DIALOG_SECTION.casefold():
            continue
        assignment = apply_profile.ASSIGN.match(line)
        if assignment and assignment.group(2).strip().casefold() == DIALOG_KEY.casefold() and key_at is None:
            key_at = index
    if key_at is not None:
        assignment = apply_profile.ASSIGN.match(lines[key_at])
        raw = assignment.group(3)
        if raw.strip() == DIALOG_VALUE:
            return data
        leading = raw[:len(raw) - len(raw.lstrip())]
        trailing = raw[len(raw.rstrip()):] if raw.rstrip() != raw else ''
        lines[key_at] = (assignment.group(1) + leading + DIALOG_VALUE + trailing
                         + (assignment.group(4) or ''))
    else:
        addition = f'{DIALOG_KEY}={DIALOG_VALUE}{newline}'
        if section_line is None:
            if lines and not lines[-1].endswith(('\n', '\r')):
                lines[-1] += newline
            lines.append(f'[{DIALOG_SECTION}]{newline}')
            lines.append(addition)
        else:
            at = next_section if next_section is not None else len(lines)
            if at > 0 and not lines[at - 1].endswith(('\n', '\r')):
                lines[at - 1] += newline
            lines.insert(at, addition)
    return bom + ''.join(lines).encode(encoding)


def ensure_dialog_seed():
    """Patch the Default.ini seed in fixes and combined. Returns names that changed."""
    changed = []
    for name in ('fixes', 'combined'):
        path = OUTPUT / name / DIALOG_REL
        if not path.is_file():
            raise ValueError(f'missing subtitle seed: {path}')
        before = path.read_bytes()
        after = patch_dialog_subtitles(before)
        if after == before:
            digest = hashlib.sha256(after).hexdigest()
            print(f'DialogSubtitles already set: {name}/{DIALOG_REL} sha256={digest} bytes={len(after)}')
            continue
        path.write_bytes(after)
        changed.append(name)
        digest = hashlib.sha256(after).hexdigest()
        print(f'DialogSubtitles seed: {name}/{DIALOG_REL} sha256={digest} bytes={len(after)}')
    return changed


def refresh_dialog_manifests(names):
    for name in names:
        path = OUTPUT / name / DIALOG_REL
        data = path.read_bytes()
        manifest_path = OUTPUT / name / 'manifest.json'
        manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
        entry = manifest['files'][DIALOG_REL]
        entry['size'] = len(data)
        entry['sha256'] = hashlib.sha256(data).hexdigest()
        manifest_path.write_bytes(
            (json.dumps(manifest, ensure_ascii=False, indent=2) + '\n').encode('utf-8'))
        print(f'{name}/manifest.json updated {DIALOG_REL} sha256={entry["sha256"]}')


def stage():
    # Refuse stale output rather than deleting files that may belong to a user.
    if any((OUTPUT / name).exists() for name in TREES):
        changed = ensure_dialog_seed()
        if changed:
            refresh_dialog_manifests(changed)
        verify()
        print('Existing staging verified; dialog subtitle seed applied.')
        return
    fixes = json.loads((ROOT / 'profile/fixes.json').read_text(encoding='utf-8'))
    for name in TREES:
        (OUTPUT / name).mkdir(parents=True, exist_ok=True)
    if RUSSIAN.is_dir():
        copy_tree(RUSSIAN, OUTPUT / 'rus/SP')
    seeds = {'SP/Builds/Binaries/Default.ini'}
    seeds.update(p.relative_to(ROOT / 'gamedata/gog').as_posix()
                 for p in (ROOT / 'gamedata/gog/SP/Builds/Binaries').glob('DefUser*.ini'))
    for fix in apply_profile.applicable(fixes, True):
        if fix['kind'] == 'ini':
            seeds.update(fix.get('seed_files', [fix['target']]))
    for seed in sorted(seeds):
        dest = OUTPUT / 'fixes' / seed
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(ROOT / 'gamedata/gog' / seed, dest)
    apply_profile.apply(fixes, OUTPUT / 'fixes', only_enabled=True)
    if 'combined' in TREES:
        copy_tree(OUTPUT / 'rus', OUTPUT / 'combined')
        copy_tree(OUTPUT / 'fixes', OUTPUT / 'combined')
    ensure_dialog_seed()
    for name in TREES:
        target = OUTPUT / name
        manifest = {'schema': 1, 'device_root': f'{DEVICE}/{name}',
                    'precedence': 'fixes > rus > original', 'files': inventory(target)}
        (target / 'manifest.json').write_bytes(
            (json.dumps(manifest, ensure_ascii=False, indent=2) + '\n').encode('utf-8'))


def verify():
    inventories = {}
    for name in TREES:
        target = OUTPUT / name
        manifest = json.loads((target / 'manifest.json').read_text(encoding='utf-8'))
        actual = inventory(target)
        if manifest.get('schema') != 1 or manifest.get('device_root') != f'{DEVICE}/{name}':
            raise ValueError(f'{name}: invalid manifest header')
        if not actual or manifest['files'] != actual:
            raise ValueError(f'{name}: manifest does not match files (missing/extra/changed)')
        inventories[name] = actual
        print(f'VERIFY OK: {name}: {len(actual)} files, {sum(x["size"] for x in actual.values())} bytes')
    if 'combined' in TREES:
        if inventories['combined'] != {**inventories['rus'], **inventories['fixes']}:
            raise ValueError('combined overlay violates fixes > rus precedence')
        source = inventory(RUSSIAN)
        if inventories['rus'] != {'SP/' + k: v for k, v in source.items()}:
            raise ValueError('Russian staging differs from source')
    fixes = json.loads((ROOT / 'profile/fixes.json').read_text(encoding='utf-8'))
    expected = {}
    arguments = []
    for fix in apply_profile.applicable(fixes, True):
        if fix['kind'] == 'argument':
            arguments.append(fix['value'])
        elif fix['kind'] == 'ini':
            for path in apply_profile.destinations(fix, ROOT / 'gamedata/gog', None):
                key = path.relative_to((ROOT / 'gamedata/gog').resolve()).as_posix()
                expected[key] = apply_profile.patch_ini(expected.get(key, path.read_bytes()), fix)
        elif fix['kind'] == 'file_override':
            data = (ROOT / 'profile' / fix['value']).read_bytes()
            if hashlib.sha256(data).hexdigest() != fix['sha256']:
                raise ValueError('profile override source hash mismatch')
            expected[fix['target']] = data
    expected['profile-arguments.txt'] = ('\r\n'.join(dict.fromkeys(arguments)) + '\r\n').encode('ascii')
    if DIALOG_REL not in expected:
        expected[DIALOG_REL] = (ROOT / 'gamedata/gog' / DIALOG_REL).read_bytes()
    expected[DIALOG_REL] = patch_dialog_subtitles(expected[DIALOG_REL])
    for key, data in expected.items():
        if (OUTPUT / 'fixes' / key).read_bytes() != data:
            raise ValueError(f'fixes: differs from enabled profile: {key}')
    if 'combined' in TREES:
        language = (OUTPUT / 'combined/SP/Content/System/Language.ini').read_bytes()
        if b'Language=int' not in language:
            raise ValueError('Russian pack must keep Language=int')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--verify', action='store_true', help='check existing manifests, do not stage')
    parser.add_argument('--push', metavar='SERIAL', help='push verified files to this adb device')
    parser.add_argument('--dry-run', action='store_true', help='print staging/push operations without writing')
    args = parser.parse_args()
    try:
        if args.verify or args.push:
            verify()
        elif args.dry_run:
            print(f'WOULD STAGE rus, fixes, combined into {OUTPUT}; originals unchanged')
        else:
            stage()
            verify()
        if args.push or args.dry_run:
            serial = args.push or '<serial>'
            for name in TREES:
                if name == 'rus':
                    continue
                commands = [
                    ['adb', '-s', serial, 'shell', 'mkdir', '-p', f'{DEVICE}/{name}'],
                    ['adb', '-s', serial, 'push', str(OUTPUT / name) + '/.', f'{DEVICE}/{name}/'],
                ]
                for command in commands:
                    print(shlex.join(command))
                    if not args.dry_run:
                        subprocess.run(command, check=True)
        return 0
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError) as error:
        print(f'ERROR: {error}', file=sys.stderr)
        return 1


if __name__ == '__main__':
    sys.exit(main())
