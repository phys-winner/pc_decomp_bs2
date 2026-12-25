"""The kept observation of the touch layer (BIOSHOCK_TOUCH_OBSERVE, android/host/bioshock_touch_bs2.h) against the reading at every call.

    python tests/test_bs2_touch_observe.py [--seeds 8] [--rounds 300000] [--old HEADER] [--no-mistakes] [--bench]

Needs zig (Windows). Every seed is one random sequence of guest changes and calls (test_bs2_touch_observe.c); modes 1 and 2 have to write the same
file as mode 0: results, published flags, log lines, FOV words in the guest. --old: a bioshock_touch_bs2.h from before the change, compared as well.
Then the same with mistakes put into the header, one at a time: each must be found in mode 1; the ones marked 2 must be reported by mode 2, too."""
import argparse, filecmp, os, shutil, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / 'android/host/bioshock_touch_bs2.h'
SHORT = [('#define TOUCH_SEEN 768', '#define TOUCH_SEEN 64'), ('#define TOUCH_SEEN_PAGES 128', '#define TOUCH_SEEN_PAGES 20')]
MISTAKES = [        # what, seen by mode 2, (old text, new text)...
    ('a page that went away is read', 0, ('        if (!void_vm_readable(m->page[i] << 12, 4096)) return 0;', '        ;')),
    ('the second page of a word not kept', 0, ('page <= (address + 3) >> 12; ++page', 'page <= address >> 12; ++page')),
    ('the last word not compared', 1, ('for (unsigned i = 0; i < m->count; ++i)', 'for (unsigned i = 0; i + 1 < m->count; ++i)')),
    ('names not kept', 1, ("if (touch_recording && i > 1 && ((i & 1) || !c || c > 127)) touch_note(entry + offset - 2);", '')),
    ('the odd end of a name not kept', 1, ('((i & 1) || !c || c > 127)', '((i & 1) || c > 127)')),
    ('a name that ends at a foreign letter not kept', 1, ('((i & 1) || !c || c > 127)', '((i & 1) || !c)')),
    ('an unreadable word taken as sure', 1, ('{ touch_unsure(); return 0; }\n    if (touch_recording)', '{ return 0; }\n    if (touch_recording)')),
    ('an unreadable name taken as sure', 1, ('{ touch_unsure(); return NULL; }', '{ return NULL; }')),
    ('a broken reading kept', 1, ('m->valid = touch_recording == m && !m->broken;', 'm->valid = touch_recording == m;')),
    ('a full list kept', 1, *SHORT, ('if (m->count == TOUCH_SEEN) { m->broken = 1; return; }', 'if (m->count == TOUCH_SEEN) return;')),
    ('a full page list kept', 0, ('#define TOUCH_SEEN_PAGES 128', '#define TOUCH_SEEN_PAGES 9'), ('if (m->pages == TOUCH_SEEN_PAGES) { m->broken = 1; return; }', 'if (m->pages == TOUCH_SEEN_PAGES) return;')),
    ('a failed snapshot kept', 1, ('    memo.valid &= result;\n', '')),
    ('the pause mark forgotten', 0, ('        if (touch_pause_context) {\n            extern', '        if (0) {\n            extern')),
    ('the first FOV write not seen', 1, ('        if (previous != wanted) {\n            touch_unsure(); ', '        if (previous != wanted) {\n            ')),
    ('a read-only FOV word taken as sure', 1, ('    if (void_vm_writable(address, 4)) return 1;\n    touch_unsure();', '    if (void_vm_writable(address, 4)) return 1;')),
    ('another FOV setting not seen', 1, ('last.wanted[0] == wanted[0] && ', '')),
    ('another weapon FOV setting not seen', 1, ('last.wanted[1] == wanted[1] && ', '')),
    ('another player not seen by the FOV', 1, ('last.player == player && ', '')),
    ('the end of a scene not seen by the FOV', 1, ('int kept = !resumed && ', 'int kept = ')),
    ('the diary signal kept', 1, ('        if (out[1] & (1u << 16 | 1u << 18)) memo.valid = 0;', '        ')),
    ('the playing diary not kept', 1, ('    if (touch_recording) touch_note(object + offset);', '    if (touch_recording && offset != 0x24C) touch_note(object + offset);')),
    ('another snapshot not seen by the details', 1, ('int kept = !memcmp(&last, &s, sizeof s) && ', 'int kept = ')),
    ('the loadout only with a new reading', 0, ('    touch_loadout_update(s.player && s.pawn ? s.pawn : 0); /* has', '    if (!touch_unchanged(&memo)) touch_loadout_update(s.player && s.pawn ? s.pawn : 0); /* has')),
    ('the old result kept', 1, ('last = s; result[0] = out[0]; result[1] = out[1];', 'last = s; if (!result[0]) result[0] = out[0]; result[1] = out[1];')),
]


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--seeds', type=int, default=8)
    p.add_argument('--rounds', type=int, default=300000)
    p.add_argument('--old', type=Path)
    p.add_argument('--out', type=Path, default=ROOT / 'out/touch_observe')
    p.add_argument('--no-mistakes', action='store_true')
    p.add_argument('--bench', action='store_true')
    a = p.parse_args()
    a.out.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ)
    env.setdefault('ZIG_LOCAL_CACHE_DIR', str(a.out / 'zig-local'))
    text = HEADER.read_bytes().decode().replace('\r\n', '\n')

    def build(name, header):
        folder = a.out / name
        folder.mkdir(exist_ok=True)
        (folder / 'bioshock_touch_bs2.h').write_text(header, newline='')
        for other in ('bioshock_cheats_bs2.h', 'bioshock_obj_cost_bs2.h'):
            (folder / other).write_text('')
        exe = a.out / (name + '.exe')
        subprocess.run(['zig', 'cc', '-target', 'x86_64-windows-gnu', '-O2', '-UNDEBUG', '-w', '-fno-strict-aliasing', '-fwrapv', '-fno-sanitize=all', '-std=gnu11', '-I' + str(folder),
                        '-I' + str(ROOT / 'android/host'), str(ROOT / 'tests/test_bs2_touch_observe.c'), '-o', str(exe), '-lwinpthread'], check=True, env=env)
        return exe

    def run(exe, mode, seed):
        file = a.out / ('%s-%s-%s.txt' % (exe.stem, mode, seed))
        r = subprocess.run([str(exe), mode, str(seed), str(a.rounds), str(file)], capture_output=True, text=True, timeout=900)
        return r.returncode, r.stdout.strip(), file

    exe, exe_short = build('new', text), build('short', replaced(text, SHORT))
    reference = build('old', a.old.read_bytes().decode().replace('\r\n', '\n')) if a.old else exe
    failed = 0
    if a.bench:
        for mode in ('0', '1'):
            print(subprocess.run([str(exe), mode, 'bench', '0', str(a.out / 'bench.txt')], capture_output=True, text=True).stdout, end='')

    def check(seed):
        code, out, want = run(reference, '0', seed)
        lines = ['seed %d: reference %s' % (seed, 'exit %d' % code if code else 'ok')]
        bad = code != 0
        for name, e, mode in (('mode 0', exe, '0'), ('mode 1', exe, '1'), ('mode 2', exe, '2'), ('mode 1, short lists', exe_short, '1')):
            code, out, file = run(e, mode, seed)
            same = not code and filecmp.cmp(want, file, shallow=False)
            lines.append('  %s: %s; %s' % (name, 'the same' if same else 'DIFFERENT, exit %d' % code, out))
            bad |= not same
            if same and file != want:     # without --old the reference is mode 0 itself
                file.unlink()
        if not bad and seed > 3:
            want.unlink()
        return bad, '\n'.join(lines)
    with ThreadPoolExecutor(4) as pool:
        for bad, lines in pool.map(check, range(1, a.seeds + 1)):
            print(lines)
            failed += bad
    print('%d of %d seeds failed' % (failed, a.seeds))
    if not a.no_mistakes and not failed:
        def mistake(k):
            what, by2, *pairs = MISTAKES[k]
            e = build('mistake%d' % k, replaced(text, pairs))
            found, seen = '', ''
            for seed in range(1, min(a.seeds, 3) + 1):
                want = a.out / ('%s-0-%d.txt' % (reference.stem, seed))
                code, out, file = run(e, '1', seed)
                if not found and (code or not filecmp.cmp(want, file, shallow=False)):
                    found = 'seed %d, %s' % (seed, 'exit %X' % (code & 0xFFFFFFFF) if code else first_difference(want, file))
                file.unlink()
                code, out, file = run(e, '2', seed)
                if not seen and code == 2:
                    seen = out.splitlines()[-1]
                file.unlink(missing_ok=True)
                if found and (seen or not by2):
                    break
            e.unlink()
            return found, seen
        good = 0
        with ThreadPoolExecutor(4) as pool:
            for (what, by2, *_), (found, seen) in zip(MISTAKES, pool.map(mistake, range(len(MISTAKES)))):
                ok = bool(found) and (bool(seen) or not by2)
                good += ok
                print('mistake "%s": %s%s' % (what, 'found: ' + found if found else 'NOT FOUND', ('; mode 2: ' + seen if seen else '; mode 2 SILENT') if by2 else ''))
        print('%d of %d mistakes found' % (good, len(MISTAKES)))
        failed += good != len(MISTAKES)
    for file in a.out.glob('*.txt'):
        file.unlink()
    shutil.rmtree(a.out / 'zig-local', ignore_errors=True)
    return failed != 0


def replaced(text, pairs):
    for old, new in pairs:
        assert text.count(old) == 1, 'the text "%s" is there %d times' % (old, text.count(old))
        text = text.replace(old, new)
    return text


def first_difference(want, file):
    with open(want, encoding='latin-1') as x, open(file, encoding='latin-1') as y:
        for n, (p, q) in enumerate(zip(x, y)):
            if p != q:
                k = next((i for i, (c, d) in enumerate(zip(p, q)) if c != d), 0)
                return 'line %d: "%s" instead of "%s"' % (n, q[max(0, k - 20):k + 30].strip(), p[max(0, k - 20):k + 30].strip())
    return 'one file is shorter'


if __name__ == '__main__':
    sys.exit(main())
