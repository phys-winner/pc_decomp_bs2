"""Append if absent (android/host/bioshock_list_find.c behind its seams of tools/build_android.py) against the lifted 10973720.

    python tests/test_bs2_list_find.py [--generated generated] [--seeds 4] [--rounds 60000] [--no-mistakes]

Needs zig (Windows). generated/ is only read. Two builds: guest registers in globals, and in locals as in the APK. Then the same test with mistakes put into
the native file, one at a time: each must be found."""
import argparse, os, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tests'))
from test_bs2_atlas_packer import MMAN

# what, old text, new text, mode
MISTAKES = [
    ('off by default', "*value - '0' : 1;", "*value - '0' : 0;", 1),
    ('one group too far', 'count - i >= 16u', 'count - i >= 15u', 1),
    ('a lane left out', ' | (list_four)(v[3] == want)', '', 1),
    ('half of the hits', 'if (half[0] | half[1]) break;', 'if (half[0]) break;', 1),
    ('the group instead of the word', 'if (v == item) break;', 'if (v == item || i % 16u == 5u) break;', 1),
    ('one word past the end', 'for (; i < count; ++i)', 'for (; i <= count; ++i)', 1),
    ('mode 2: wrong index expected', 'list_expect.at = at;', 'list_expect.at = at + (at == 7u);', 2),
]


def main(doc, name, roots, stubs, seamed, mistakes, bench, variants=()):
    """One native file behind its seams against the lifted original: seeds, both modes, both register builds, then the mistakes. Also used by test_bs2_object_find.py."""
    p = argparse.ArgumentParser(description=doc, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--generated', type=Path, default=ROOT / 'generated')
    p.add_argument('--out', type=Path, default=ROOT / 'out' / name)
    p.add_argument('--seeds', type=int, default=4)
    p.add_argument('--rounds', type=int, default=60000)
    p.add_argument('--no-mistakes', action='store_true')
    a = p.parse_args()
    (a.out / 'sys').mkdir(parents=True, exist_ok=True)
    (a.out / 'sys/mman.h').write_text(MMAN)
    types = (ROOT / 'android/runtime/recomp_types.h').read_text(encoding='utf8')
    (a.out / 'recomp_types.h').write_text(types.replace(' || !defined(__aarch64__)', ''), encoding='utf8', newline='')
    subprocess.run([sys.executable, str(ROOT / 'tests/bs2_lifted.py'), '--generated', str(a.generated), '--out', str(a.out), '--roots', roots,
                    '--stubs', stubs, '--seamed', seamed], check=True)
    env = dict(os.environ)
    env.setdefault('ZIG_LOCAL_CACHE_DIR', str(a.out / 'zig-local'))
    base = ['zig', 'cc', '-target', 'x86_64-windows-gnu', '-O2', '-UNDEBUG', '-w', '-fno-strict-aliasing', '-fwrapv', '-fno-sanitize=all', '-DRECOMP_X87_WINDOW', '-DRECOMP_CALL_DIAG', '-std=gnu11']
    include = ['-I' + str(d) for d in (a.out, ROOT / 'android/runtime', ROOT / 'android/host', ROOT / 'tests')]
    native = (ROOT / ('android/host/bioshock_%s.c' % name)).read_text(encoding='utf8')

    def compile(target, source, extra, before=()):
        subprocess.run(base + list(before) + include + extra + ['-c', str(source), '-o', str(a.out / (target + '.o'))], check=True, env=env)
        return str(a.out / (target + '.o'))
    lifted = {n: compile(n + '_lifted', ROOT / 'tests/bs2_lifted.c', f) for n, f in (('globals', []), ('locals', ['-DRECOMP_LOCAL_REGS']))}

    def build(program, text, which):
        folder = a.out / program
        folder.mkdir(exist_ok=True)
        (folder / ('bioshock_%s.c' % name)).write_text(text, encoding='utf8', newline='')
        o = compile(program + '_test', ROOT / ('tests/test_bs2_%s.c' % name), [], ['-I' + str(folder)])
        subprocess.run(base + [o, lifted[which], '-o', str(a.out / (program + '.exe'))], check=True, env=env)
        return a.out / (program + '.exe')

    def run(program, seed, mode, *more):
        for _ in range(8):          # Windows sometimes has a DLL where the guest window belongs
            r = subprocess.run([str(program), str(seed), str(more[1] if more else a.rounds), str(mode)] + list(more[:1]),
                               capture_output=True, text=True, errors='replace', timeout=900)
            if 'guest window' not in r.stderr:
                break
        return r.returncode, r.stdout, r.stderr
    programs = {w: build(w, native, w) for w in lifted}
    jobs = [(w, s, m) for w in lifted for s in range(1, a.seeds + 1) for m in (1, 2)]
    failed = 0
    with ThreadPoolExecutor(4) as pool:
        for (w, s, m), (code, out, err) in zip(jobs, pool.map(lambda j: run(programs[j[0]], j[1], j[2]), jobs)):
            print('%s, seed %d: %s %s%s' % (w, s, 'ok' if not code else 'FAILED %s' % code, out.strip(), err))
            failed += code != 0
    for k, (what, old, new) in enumerate(variants):        # other limits in the native file: must stay clean
        assert native.count(old) == 1, what
        program = build('variant%d' % k, native.replace(old, new), 'globals')
        codes = [run(program, s, 1)[0] for s in (1, 2)]
        print('variant "%s": %s' % (what, 'ok' if not any(codes) else 'FAILED'))
        failed += any(codes)
    print('%d of %d runs failed' % (failed, len(jobs) + len(variants)))
    print(run(programs['locals'], 1, 1, 'bench', bench)[1].strip())
    if not a.no_mistakes and not failed:
        def mistake(k):
            what, old, new, mode = mistakes[k]
            assert native.count(old) == 1, 'the text for "%s" is there %d times' % (what, native.count(old))
            code, _, err = run(build('mistake%d' % k, native.replace(old, new), 'globals'), 1, mode)
            return code, (err.strip().splitlines() or ['crash %X' % (code & 0xFFFFFFFF)])[-1]
        found = 0
        with ThreadPoolExecutor(4) as pool:
            for k, (code, text) in enumerate(pool.map(mistake, range(len(mistakes)))):
                print('mistake "%s": %s' % (mistakes[k][0], 'found: ' + text[:140] if code else 'NOT FOUND'))
                found += code != 0
        print('%d of %d mistakes found' % (found, len(mistakes)))
        failed += found != len(mistakes)
    return failed != 0


if __name__ == '__main__':
    sys.exit(main(__doc__, 'list_find', '10973720', '10925BD0', '10973720', MISTAKES, 20000))
