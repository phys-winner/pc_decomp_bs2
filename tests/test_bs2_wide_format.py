"""The native _vsnwprintf (android/host/bioshock_wide_format.c) against the lifted one of msvcr80, 10048C25.

    python tests/test_bs2_wide_format.py [--generated generated] [--seeds 4] [--rounds 60000] [--no-mistakes]

Needs zig (Windows). generated/ is only read. Two builds: guest registers in globals, and in locals as in the APK. The formats are random ones and all wide
strings with a % of Bioshock2.exe. Then the same test with mistakes put into the native file, one at a time: each must be found."""
import argparse, os, re, struct, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tests'))
from test_bs2_atlas_packer import MMAN

# what, old text, new text, mode
MISTAKES = [
    ('the end of the text not written', 'if (o.n < count) MEM16(out + o.n * 2u) = 0;', 'if (o.n < count) ;', 1),
    ('errno not set', 'else MEM32(guest_errno()) = GUEST_ERANGE;', 'else ;', 1),
    ('cut off counts as fitting', 'g_eax = o.full ? UINT32_MAX : o.n;', 'g_eax = o.n;', 1),
    ('exactly full counts as cut off', 'g_eax = o.full ? UINT32_MAX : o.n;', 'g_eax = o.n >= count ? UINT32_MAX : o.n;', 1),
    ('precision of a text ignored', 's.precision < 0 ? 0x7FFFFFFFu : (uint32_t)s.precision', '0x7FFFFFFFu', 1),
    ('8 bytes read at any address', 'if (!(p & 7u) && most - n >= 4u)', 'if (most - n >= 4u)', 1),
    ('8 bytes read past the precision', '&& most - n >= 4u)', ')', 1),
    ('zeros kept with a precision', 's.zero = 0; least', 'least', 1),
    ('precision 0 of a zero', 'int least = 1;', 'int least = 1; if (!v) s.precision = -1;', 1),
    ('minus after the zeros', "if (minus) sink_fill(o, '-', 1);\n        if (!s.left && s.zero) sink_fill(o, '0', pad);", "if (!s.left && s.zero) sink_fill(o, '0', pad);\n        if (minus) sink_fill(o, '-', 1);", 1),
    ('minus not counted in the width', '- (int)n - minus', '- (int)n', 1),
    ('zeros on the right', "if (!s.left && s.zero)", "if (s.zero)", 1),
    ('unsigned with a sign', "s.kind == 'd' || s.kind == 'i') && (int32_t)v < 0", "s.kind != 'x') && (int32_t)v < 0", 1),
    ('X in small letters', "s.kind == 'X' ? \"0123456789ABCDEF\"", "s.kind == 'x' ? \"0123456789ABCDEF\"", 1),
    ('a text inside the buffer not seen', 'value, n * 2ull + 2u)) o->leave = 1;', 'value, n * 2ull + 2u)) ;', 1),
    ('FFFF in a text not seen', "if (c == 0xFFFFu) *strange = 1;", '', 1),
    ('FFFF in a text not seen in blocks of 4', " && !ANY_ZERO(~v)", '', 1),
    ('FFFF as %c not seen', "if (s.kind == 'c' && (uint16_t)value == 0xFFFFu) return 0;", '', 1),
    ('a null text not left', '(!value || (value & 1)', '((value & 1)', 1),
    ('format inside the buffer not seen', 'return apart(out, count * 2ull, format, (uint64_t)at + 2 - format) &&', 'return', 1),
    ('arguments inside the buffer not seen', '&& apart(out, count * 2ull, args, (uint64_t)arg - args)', '', 1),
    ('%% takes an argument', "if (s.kind == '%') { sink_fill(o, '%', 1); continue; }", "if (s.kind == '%') { sink_fill(o, '%', 1); arg += 4; continue; }", 1),
    ('stack not cleaned up', 'g_esp = stack + 4u;\n        return 1;', 'g_esp = stack + 8u;\n        return 1;', 1),
    ('mode 2: one character wrong', 'if (o.n < count) memset(copy', 'if (o.n > 1) copy[2] ^= 1; if (o.n < count) memset(copy', 2),
    ('mode 2: result wrong', 'want = o.full ? UINT32_MAX : o.n;', 'want = o.n;', 2),
]


def image_at_10000000(dll, out):
    d = dll.read_bytes()
    pe = struct.unpack_from('<I', d, 0x3C)[0]
    sections, optional = struct.unpack_from('<H', d, pe + 6)[0], struct.unpack_from('<H', d, pe + 20)[0]
    base, size, headers = struct.unpack_from('<I', d, pe + 24 + 28)[0], struct.unpack_from('<I', d, pe + 24 + 56)[0], struct.unpack_from('<I', d, pe + 24 + 60)[0]
    m = bytearray(size)
    m[:headers] = d[:headers]
    for i in range(sections):
        _, va, raw, at = struct.unpack_from('<IIII', d, pe + 24 + optional + i * 40 + 8)
        m[va:va + raw] = d[at:at + raw]
    m = m[:size]
    at, left = struct.unpack_from('<II', d, pe + 24 + 96 + 5 * 8)
    end = at + left
    while at < end:
        page, n = struct.unpack_from('<II', m, at)
        for (e,) in struct.iter_unpack('<H', bytes(m[at + 8:at + n])):
            if e >> 12 == 3:
                where = page + (e & 0xFFF)
                struct.pack_into('<I', m, where, (struct.unpack_from('<I', m, where)[0] + 0x10000000 - base) & 0xFFFFFFFF)
        at += n
    out.write_bytes(m)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--generated', type=Path, default=ROOT / 'generated')
    p.add_argument('--out', type=Path, default=ROOT / 'out/wide_format')
    p.add_argument('--seeds', type=int, default=4)
    p.add_argument('--rounds', type=int, default=60000)
    p.add_argument('--no-mistakes', action='store_true')
    a = p.parse_args()
    (a.out / 'sys').mkdir(parents=True, exist_ok=True)
    (a.out / 'sys/mman.h').write_text(MMAN)
    types = (ROOT / 'android/runtime/recomp_types.h').read_text(encoding='utf8')
    (a.out / 'recomp_types.h').write_text(types.replace(' || !defined(__aarch64__)', ''), encoding='utf8', newline='')
    image_at_10000000(a.generated / 'input/msvcr80.dll', a.out / 'msvcr80.bin')
    exe = (a.generated / 'input/Bioshock2.exe').read_bytes()
    texts = {m[0][:-2] for m in re.finditer(rb'(?:[\x09\x0a\x0d\x20-\x7e]\x00){2,}\x00\x00', exe) if b'%\x00' in m[0]}
    (a.out / 'formats.bin').write_bytes(b''.join(t + b'\0\0' for t in sorted(texts)))
    print('%d formats of the game' % len(texts))
    subprocess.run([sys.executable, str(ROOT / 'tests/bs2_lifted.py'), '--generated', str(a.generated), '--out', str(a.out), '--roots', '10048C25,1000434C',
                    '--stubs', '10002DB2,10002E29,10008A70'], check=True)
    env = dict(os.environ)
    env.setdefault('ZIG_LOCAL_CACHE_DIR', str(a.out / 'zig-local'))
    base = ['zig', 'cc', '-target', 'x86_64-windows-gnu', '-O2', '-UNDEBUG', '-w', '-fno-strict-aliasing', '-fwrapv', '-fno-sanitize=all', '-DRECOMP_X87_WINDOW', '-DRECOMP_CALL_DIAG', '-std=gnu11']
    include = ['-I' + str(d) for d in (a.out, ROOT / 'android/runtime', ROOT / 'android/host', ROOT / 'tests')]
    native = (ROOT / 'android/host/bioshock_wide_format.c').read_text(encoding='utf8')

    def compile(name, source, extra, before=()):
        subprocess.run(base + list(before) + include + extra + ['-c', str(source), '-o', str(a.out / (name + '.o'))], check=True, env=env)
        return str(a.out / (name + '.o'))
    lifted = {n: compile(n + '_lifted', ROOT / 'tests/bs2_lifted.c', f) for n, f in (('globals', []), ('locals', ['-DRECOMP_LOCAL_REGS']))}

    def build(name, text, which):
        folder = a.out / name
        folder.mkdir(exist_ok=True)
        (folder / 'bioshock_wide_format.c').write_text(text, encoding='utf8', newline='')
        o = compile(name + '_test', ROOT / 'tests/test_bs2_wide_format.c', [], ['-I' + str(folder)])
        subprocess.run(base + [o, lifted[which], '-o', str(a.out / (name + '.exe'))], check=True, env=env)
        return a.out / (name + '.exe')

    def run(program, seed, mode, *more):
        for _ in range(8):          # Windows sometimes has a DLL where the guest window belongs
            r = subprocess.run([str(program), str(a.out / 'msvcr80.bin'), str(a.out / 'formats.bin'), str(seed), str(more[1] if more else a.rounds), str(mode)] + list(more[:1]),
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
    print('%d of %d runs failed' % (failed, len(jobs)))
    print(run(programs['locals'], 1, 1, 'bench', 20000)[1].strip())
    if not a.no_mistakes and not failed:
        def mistake(k):
            what, old, new, mode = MISTAKES[k]
            assert native.count(old) == 1, 'the text for "%s" is there %d times' % (what, native.count(old))
            code, _, err = run(build('mistake%d' % k, native.replace(old, new), 'globals'), 1, mode)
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
