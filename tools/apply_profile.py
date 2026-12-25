#!/usr/bin/env python3
"""Apply the evidence-backed BS2 profile without normalizing UE INI files."""
import argparse
import codecs
import hashlib
import json
from pathlib import Path
import re
import sys
import tempfile

PROFILE = Path(__file__).resolve().parents[1] / 'profile'
SECTION = re.compile(r'^\s*\[([^\]]+)\]\s*(?:[;#].*)?$')
ASSIGN = re.compile(r'^(\s*([^=]+?)\s*=)([^\r\n]*)(\r\n|\n|\r)?$')


def decode(data):
    # Latin-1 is a reversible byte mapping, also preserving arbitrary legacy
    # ANSI bytes. All profile edits are ASCII. Never guess a system code page.
    for bom, encoding in [(codecs.BOM_UTF16_LE, 'utf-16le'),
                          (codecs.BOM_UTF16_BE, 'utf-16be'),
                          (codecs.BOM_UTF8, 'utf-8')]:
        if data.startswith(bom):
            return data[len(bom):].decode(encoding), encoding, bom
    return data.decode('latin1'), 'latin1', b''


def matches(lines, fix):
    section = None
    result = []
    for index, line in enumerate(lines):
        heading = SECTION.match(line.rstrip('\r\n'))
        if heading:
            section = heading[1].casefold()
        elif section == fix['section'].casefold():
            assignment = ASSIGN.match(line)
            if assignment and assignment[2].strip().casefold() == fix['key'].casefold():
                result.append((index, assignment))
    return result


def patch_ini(data, fix, check_original=False):
    text, encoding, bom = decode(data)
    lines = text.splitlines(keepends=True)
    found = matches(lines, fix)
    occurrence = fix.get('occurrence', 0)
    if occurrence >= len(found):
        raise ValueError(f"{fix['id']}: missing section/key or occurrence: "
                         f"[{fix['section']}] {fix['key']}")
    index, assignment = found[occurrence]
    old = assignment[3].strip()
    if check_original and old != fix['original_value']:
        raise ValueError(f"{fix['id']}: original mismatch: {old!r} != {fix['original_value']!r}")
    if old == fix['value']:
        return data
    # Change only this value span. Duplicate keys, section headers, comments,
    # whitespace and all other bytes survive. Profiles may select occurrence.
    raw = assignment[3]
    leading = raw[:len(raw) - len(raw.lstrip())]
    trailing = raw[len(raw.rstrip()):] if raw.rstrip() != raw else ''
    lines[index] = assignment[1] + leading + fix['value'] + trailing + (assignment[4] or '')
    return bom + ''.join(lines).encode(encoding)


def inside(root, relative):
    path = (root / relative).resolve()
    if not path.is_relative_to(root.resolve()) or path == root.resolve():
        raise ValueError(f'path escapes target root: {relative}')
    return path


def destinations(fix, root, user_dir):
    target = fix['target']
    if target.startswith('user:'):
        if user_dir is not None:
            return [inside(user_dir, target[5:])]
        return [inside(root, name) for name in fix['seed_files']]
    return [inside(root, target)]


def applicable(fixes, only_enabled):
    return [f for f in fixes if f.get('status') != 'not_applicable'
            and (f['enabled'] or not only_enabled)]


def apply(fixes, root, user_dir=None, only_enabled=False, dry_run=False, quiet=False):
    # Plan everything in memory first: a missing user profile or bad override
    # cannot cause a partially applied profile. No generated INI is fabricated.
    planned = {}
    arguments = []
    for fix in applicable(fixes, only_enabled):
        kind = fix['kind']
        if kind == 'argument':
            arguments.append(fix['value'])
            continue
        for path in destinations(fix, root, user_dir):
            before = planned[path] if path in planned else (path.read_bytes() if path.exists() else None)
            if kind == 'ini':
                if before is None:
                    raise ValueError(f'{path}: missing INI; run first boot before --user-dir')
                after = patch_ini(before, fix)
            elif kind == 'file_override':
                source = inside(PROFILE, fix['value'])
                after = source.read_bytes()
                if hashlib.sha256(after).hexdigest() != fix['sha256']:
                    raise ValueError(f'{source}: override SHA-256 mismatch')
            else:
                raise ValueError(f'unknown kind: {kind}')
            planned[path] = after
    if arguments:
        planned[inside(root, 'profile-arguments.txt')] = ('\r\n'.join(dict.fromkeys(arguments)) + '\r\n').encode('ascii')
    changed = 0
    for path, after in planned.items():
        if path.exists() and path.read_bytes() == after:
            continue
        changed += 1
        if not quiet:
            print(('WOULD WRITE ' if dry_run else 'WRITE ') + str(path))
        if not dry_run:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(after)
    return changed


def parser_checks():
    fix = dict(id='parser-check', section='Test', key='Key', value='new', original_value='old')
    sample = '; caf\u00e9\r\n[Test]\r\n Key = old  \r\nKey=other\r\n[Else]\r\nKey=untouched\r\n'
    expected = sample.replace('= old  ', '= new  ')
    for encoding, bom in [('latin1', b''), ('utf-8', codecs.BOM_UTF8),
                          ('utf-16le', codecs.BOM_UTF16_LE), ('utf-16be', codecs.BOM_UTF16_BE)]:
        before = bom + sample.encode(encoding)
        after = patch_ini(before, fix, check_original=True)
        if after != bom + expected.encode(encoding) or patch_ini(after, fix) != after:
            raise ValueError('INI encoding/duplicate/byte-preservation check failed')
    other = dict(fix, occurrence=1, original_value='other')
    if patch_ini(sample.encode('latin1'), other, True) != sample.replace('Key=other', 'Key=new').encode('latin1'):
        raise ValueError('duplicate occurrence check failed')


def verify(fixes, root):
    parser_checks()
    checked = 0
    selected = applicable(fixes, False)
    with tempfile.TemporaryDirectory(prefix='.verify-', dir=PROFILE) as scratch:
        tree = Path(scratch) / 'game'
        tree.mkdir()
        for fix in selected:
            if fix['kind'] == 'ini':
                for path in destinations(fix, root, None):
                    data = path.read_bytes()
                    patch_ini(data, fix, check_original=True)
                    dest = inside(tree, path.relative_to(root.resolve()))
                    dest.parent.mkdir(parents=True, exist_ok=True)
                    dest.write_bytes(data)
                    checked += 1
            elif fix['kind'] == 'file_override':
                archive = inside(PROFILE.parent, fix['archive'])
                if hashlib.sha256(archive.read_bytes()).hexdigest() != fix['archive_sha256']:
                    raise ValueError('audio archive SHA-256 mismatch')
                import zipfile
                with zipfile.ZipFile(archive) as source:
                    extracted = source.read(fix['archive_member'])
                if extracted != inside(PROFILE, fix['value']).read_bytes():
                    raise ValueError('audio override differs from archived member')
            elif fix['kind'] == 'argument':
                exe = inside(root, 'SP/Builds/Binaries/Bioshock2.exe').read_bytes()
                expected = fix['exe_string'].encode('utf-16le')
                offset = fix['exe_offset']
                if exe[offset:offset + len(expected)] != expected:
                    raise ValueError(f"{fix['id']}: executable string evidence mismatch")
        # Verify both the safe enabled path and opt-in entries, using the same
        # public application function as the CLI. The original tree is read-only.
        before_dry_run = {p: p.read_bytes() for p in tree.rglob('*') if p.is_file()}
        if apply(fixes, tree, dry_run=True, quiet=True) == 0:
            raise ValueError('dry-run unexpectedly found no pending changes')
        if before_dry_run != {p: p.read_bytes() for p in tree.rglob('*') if p.is_file()}:
            raise ValueError('dry-run modified the tree')
        for only_enabled in (True, False):
            apply(fixes, tree, only_enabled=only_enabled, quiet=True)
            if apply(fixes, tree, only_enabled=only_enabled, quiet=True) != 0:
                raise ValueError('second application changed files')
        users = Path(scratch) / 'user'
        users.mkdir()
        for name, seed in [('Bioshock2SP.ini', 'Default.ini'), ('User.ini', 'DefUser.ini')]:
            seed_text, _, _ = decode((root / 'SP/Builds/Binaries' / seed).read_bytes())
            (users / name).write_bytes(codecs.BOM_UTF16_LE + seed_text.encode('utf-16le'))
        apply(fixes, tree, users, quiet=True)
        if apply(fixes, tree, users, quiet=True) != 0:
            raise ValueError('user profile second application changed files')
        if any(not p.read_bytes().startswith(codecs.BOM_UTF16_LE) for p in users.iterdir()):
            raise ValueError('user profile UTF-16LE BOM lost')
        if apply(fixes, tree, users, dry_run=True, quiet=True) != 0:
            raise ValueError('dry-run on applied tree would change files')
    print(f"VERIFY OK: {sum(f['enabled'] for f in fixes)} enabled; "
          f"{len(selected) - sum(f['enabled'] for f in fixes)} optional; "
          f"{len(fixes) - len(selected)} N/A; {checked} seed values checked; "
          'seed/user idempotence, encodings, repeated keys, archive and arguments passed')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument('--game-root', type=Path)
    group.add_argument('--verify', type=Path, metavar='GAME_ROOT')
    parser.add_argument('--user-dir', type=Path)
    parser.add_argument('--only-enabled', action='store_true', help='exclude opt-in entries (recommended)')
    parser.add_argument('--dry-run', action='store_true')
    args = parser.parse_args()
    try:
        fixes = json.loads((PROFILE / 'fixes.json').read_text(encoding='utf-8'))
        if args.verify:
            verify(fixes, args.verify.resolve())
        else:
            count = apply(fixes, args.game_root.resolve(),
                          args.user_dir.resolve() if args.user_dir else None,
                          args.only_enabled, args.dry_run)
            print(f"{'Would change' if args.dry_run else 'Changed'} {count} files")
        return 0
    except (OSError, ValueError, KeyError) as error:
        print(f'ERROR: {error}', file=sys.stderr)
        return 1


if __name__ == '__main__':
    sys.exit(main())
