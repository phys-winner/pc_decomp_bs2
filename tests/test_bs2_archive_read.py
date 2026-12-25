"""Small reads from the game's files (android/host/bioshock_archive_read.c behind its seams of tools/build_android.py) against the lifted 10901F80 and 10930740.

    python tests/test_bs2_archive_read.py [--generated generated] [--seeds 4] [--rounds 60000] [--no-mistakes]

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
    ('mode 2 forgets a read into the reader itself', 'else if (word - 0x484u < 0x38u)', 'else if (word - 0x484u < 0x10u)', 2),
    ('one byte past the end of the buffer', 'size - 1u >= count - at', 'size - 1u > count - at', 1),
    ('size 0 and below not left', 'size - 1u >= count - at', '(int32_t)size > (int32_t)(count - at)', 1),
    ('position before the buffer not seen', 'if (at >= count || size - 1u >= count - at) return 0;', 'if (size - 1u >= count - at) return 0;', 1),
    ('position not moved on', 'MEM32(moves) += size;', ';', 1),
    ('packed file taken for a plain one', 'if (!MEM32(reader + R_PACKED))', 'if (1)', 1),
    ('always the first block', 'R_BLOCKS + slot * 4u', 'R_BLOCKS', 1),
    ('the block read from its head', '#define B_BYTES  0x0Cu', '#define B_BYTES  0x08u', 1),
    ('the position in the file moved for a block', '*moves = reader + R_OFFSET;', '*moves = reader + R_POS;', 1),
    ('the other class not seen', 'if (function != FILE_SERIALIZE) return 0;', '', 1),
    ('2 bytes read as 1', 'case 2: MEM16(to) = MEM16(from);', 'case 2: MEM8(to) = MEM8(from);', 1),
    ('4 bytes written as 8', 'case 4: MEM32(to) = MEM32(from);', 'case 4: MEM64(to) = MEM64(from);', 1),
    ('nothing done, but said to be', 'if (!from) return 0;\n    switch', 'if (!from) return size == 3u;\n    switch', 1),
    ('mode 2: wrong byte expected', 'memcpy(archive_expect.bytes, GPTR(from), size);', 'memcpy(archive_expect.bytes, GPTR(from + 1u), size);', 2),
    ('mode 2: wrong word expected', 'archive_words(reader, archive_expect.object);', 'archive_words(reader, archive_expect.object); archive_expect.object[5] ^= 1;', 2),
    ('mode 2: a read across the end expected', 'size - 1u >= count - at', 'size - 1u > count - at', 2),
]


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--generated', type=Path, default=ROOT / 'generated')
    p.add_argument('--out', type=Path, default=ROOT / 'out/archive_read')
    p.add_argument('--seeds', type=int, default=4)
    # seeds 1, 4 and 11 make the lifted block loader itself crash after a failed ReadFile (also with mode 0)
    p.add_argument('--first', type=int, default=5)
    p.add_argument('--rounds', type=int, default=60000)
    p.add_argument('--no-mistakes', action='store_true')
    a = p.parse_args()
    (a.out / 'sys').mkdir(parents=True, exist_ok=True)
    (a.out / 'sys/mman.h').write_text(MMAN)
    types = (ROOT / 'android/runtime/recomp_types.h').read_text(encoding='utf8')
    (a.out / 'recomp_types.h').write_text(types.replace(' || !defined(__aarch64__)', ''), encoding='utf8', newline='')
    subprocess.run([sys.executable, str(ROOT / 'tests/bs2_lifted.py'), '--generated', str(a.generated), '--out', str(a.out), '--roots', '10901F80,10930740,10CF9420,10930A30,10930680,109304D0,10930500,10930910',
                    '--stubs', '10CECC50,10CECD60,10D0D130,10C6D500,11118F50,10925BD0', '--seamed', '10901F80,10930740'], check=True)
    env = dict(os.environ)
    env.setdefault('ZIG_LOCAL_CACHE_DIR', str(a.out / 'zig-local'))
    base = ['zig', 'cc', '-target', 'x86_64-windows-gnu', '-O2', '-UNDEBUG', '-w', '-fno-strict-aliasing', '-fwrapv', '-fno-sanitize=all', '-DRECOMP_X87_WINDOW', '-DRECOMP_CALL_DIAG', '-std=gnu11']
    include = ['-I' + str(d) for d in (a.out, ROOT / 'android/runtime', ROOT / 'android/host', ROOT / 'tests')]
    native = (ROOT / 'android/host/bioshock_archive_read.c').read_text(encoding='utf8')

    def compile(name, source, extra, before=()):
        subprocess.run(base + list(before) + include + extra + ['-c', str(source), '-o', str(a.out / (name + '.o'))], check=True, env=env)
        return str(a.out / (name + '.o'))
    lifted = {n: compile(n + '_lifted', ROOT / 'tests/bs2_lifted.c', f) for n, f in (('globals', []), ('locals', ['-DRECOMP_LOCAL_REGS']))}

    def build(name, text, which):
        folder = a.out / name
        folder.mkdir(exist_ok=True)
        (folder / 'bioshock_archive_read.c').write_text(text, encoding='utf8', newline='')
        o = compile(name + '_test', ROOT / 'tests/test_bs2_archive_read.c', [], ['-I' + str(folder)])
        subprocess.run(base + [o, lifted[which], '-o', str(a.out / (name + '.exe'))], check=True, env=env)
        return a.out / (name + '.exe')

    def run(program, seed, mode, *more):
        for _ in range(8):          # Windows sometimes has a DLL where the guest window belongs
            r = subprocess.run([str(program), str(seed), str(more[1] if more else a.rounds), str(mode)] + list(more[:1]),
                               capture_output=True, text=True, errors='replace', timeout=900)
            if 'guest window' not in r.stderr:
                break
        return r.returncode, r.stdout, r.stderr
    programs = {w: build(w, native, w) for w in lifted}
    jobs = [(w, s, m) for w in lifted for s in range(a.first, a.first + a.seeds) for m in (1, 2)]
    failed = 0
    with ThreadPoolExecutor(4) as pool:
        for (w, s, m), (code, out, err) in zip(jobs, pool.map(lambda j: run(programs[j[0]], j[1], j[2]), jobs)):
            print('%s, seed %d: %s %s%s' % (w, s, 'ok' if not code else 'FAILED %s' % code, out.strip(), err))
            failed += code != 0
    print('%d of %d runs failed' % (failed, len(jobs)))
    print(run(programs['locals'], 1, 1, 'bench', 50000000)[1].strip())
    if not a.no_mistakes and not failed:
        def mistake(k):
            what, old, new, mode = MISTAKES[k]
            assert native.count(old) == 1, 'the text for "%s" is there %d times' % (what, native.count(old))
            code, _, err = run(build('mistake%d' % k, native.replace(old, new), 'globals'), a.first, mode)
            return code, (err.strip().splitlines() or ['crash %X' % (code & 0xFFFFFFFF)])[-1]
        found = 0
        with ThreadPoolExecutor(4) as pool:
            for k, (code, text) in enumerate(pool.map(mistake, range(len(MISTAKES)))):
                print('mistake "%s": %s' % (MISTAKES[k][0], 'found: ' + text[:140] if code else 'NOT FOUND'))
                found += code != 0
        print('%d of %d mistakes found' % (found, len(MISTAKES)))
        failed += found != len(MISTAKES)
    return failed != 0


if __name__ == '__main__':
    sys.exit(main())
