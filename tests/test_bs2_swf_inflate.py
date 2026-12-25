"""The native picture unpacker of Flash movies against the lifted 10D73C90 (seam of tools/build_android.py applied).

    python tests/test_bs2_swf_inflate.py [--generated generated] [--gamedata gamedata] [--zlib DIR] [--seeds 4] [--rounds 1500] [--no-mistakes]

Needs zig (Windows) and the sources of zlib 1.2.11 or later (--zlib; the phone has Android's own). generated/ and gamedata/ are only read.
Two builds: guest registers in globals, and in locals as in the APK (RECOMP_LOCAL_REGS). Then the same test with mistakes put into the native
file, one at a time: each must be found."""
import argparse, os, shutil, struct, subprocess, sys, zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tests'))
from test_bs2_atlas_packer import MMAN

# what, old text, new text; 'compare' = only mode 2 has to see it
MISTAKES = [
    ('packed: one byte too many before the end', 'n = sure < 9u ? 4u :', 'n = sure < 9u ? 5u :'),
    ('packed: the sure part 13 bytes too long', 'sure - 5u > CHUNK ? CHUNK : sure - 5u', 'sure + 8u > CHUNK ? CHUNK : sure + 8u'),
    ('packed: chunks of 1024 bytes', '#define CHUNK 256u\n#define ROOM 0x120u ', '#define CHUNK 1024u\n#define ROOM 0x420u '),
    ('packed: the checksum not looked at', 'return adler32(adler32(0, NULL, 0), p->bytes, (uInt)z->total_out) == want;', 'return 1 | want;'),
    ('packed: the header not looked at', 'if ((head[0] * 256u + head[1]) % 31u ||', 'if ('),
    ('packed: a dictionary not looked at', ' || (head[1] & 0x20)) return 0;', ') return 0;'),
    ('packed: the window size not looked at', ' || head[0] >> 4 > 7', ''),
    ('packed: the method not looked at', '(head[0] & 15) != Z_DEFLATED || ', ''),
    ('packed: the last 4 bytes in one read', 'while (have < 4) if (!picture_byte(p, &check[have++])) return 0;',
     'if (!picture_read(p, g_esp, 4 - have)) return 0; memcpy(check + have, GPTR(g_esp), 4 - have); p->last = check[3];'),
    ('plain: the position one short', 'MEM32(r + R_POS) = pos + used;', 'MEM32(r + R_POS) = pos + used - (result == Z_STREAM_END);'),
    ('plain: the end of the file not looked at', 'if ((int32_t)end > (int32_t)MEM32(r + R_SIZE)) end = MEM32(r + R_SIZE);', 'end += 0x10u * (end - pos == 1u);'),
    ('plain: a small picture buffer taken as a good end', 'if (!used || (result != Z_OK && result != Z_STREAM_END)) return 0;', 'if (!used) return 1; if (result != Z_OK && result != Z_STREAM_END) return 0;'),
    ('the last byte not kept', 'MEM8(p->esp + 0xB) = MEM8(p->esp + 0xF) = p->last;', 'MEM8(p->esp + 0xB) = p->last;'),
    ('scratch bytes published', 'memcpy(GPTR(p.out), p.bytes, p.produced);', 'memcpy(GPTR(p.out), p.bytes, p.size);'),
    ('the file not put back', 'if (void_call_guest(MEM32(0x11446100u), 4, args, 1) == UINT32_MAX)', 'if (!args[0])'),
    ('the objects not put back', '    regions_write(p, p->kept);\n', ''),
    ('the window not put back', 'for (int i = 0; i < p->regions; from += p->region[i++].size) memcpy(GPTR(p->region[i].at)', 'for (int i = 0; i < p->regions; from += p->region[i++].size) if (p->region[i].size != 0x8000u) memcpy(GPTR(p->region[i].at)'),
    ('a failed read not seen', '== n && !MEM32(p->reader + R_ERROR);', '== n;'),
    ('the return address left', '        g_esp += 4;\n', ''),
    ('mode 2 blind', '    if (!what) return;\n    ++sum.different;', '    return;\n    ++sum.different;'),
]


def movies(gamedata, out):
    """LIST for the C test: every movie with lossless pictures, as it is, and the packed ones once more unpacked."""
    lines, count = [], 0
    folder = out / 'movies'
    folder.mkdir(exist_ok=True)
    for path in sorted(gamedata.rglob('*.swf')):
        data = path.read_bytes()
        packed = data[:3] == b'CWS'
        body = zlib.decompress(data[8:]) if packed else data[8:]
        at, found = (5 + 4 * (body[0] >> 3) + 7) // 8 + 4, []
        while at + 2 <= len(body):
            head, = struct.unpack_from('<H', body, at)
            at += 2
            code, size = head >> 6, head & 63
            if size == 63:
                size, = struct.unpack_from('<I', body, at)
                at += 4
            start = None
            if code in (20, 36):
                start = at + 7 + (body[at + 2] == 3)
            elif code == 35:
                start = at + 6 + struct.unpack_from('<I', body, at + 2)[0]
            if start:
                found.append((start, len(zlib.decompressobj().decompress(body[start:at + size]))))
            at += size
            if not code:
                break
        if not found:
            continue
        count += len(found)
        ways = [(path, packed, 0 if packed else 8)]
        if packed:
            plain = folder / (path.stem + '.plain')
            plain.write_bytes(body)
            ways.append((plain, False, 0))
        for file, is_packed, shift in ways:
            lines.append('%s\t%d %d' % (file.as_posix(), is_packed, len(found)))
            lines += ['%d %d' % (a + shift, n) for a, n in found]
    (out / 'movies.txt').write_text('\n'.join(lines) + '\n')
    print("%d pictures in the game's movies" % count)
    return out / 'movies.txt'


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--generated', type=Path, default=ROOT / 'generated')
    p.add_argument('--gamedata', type=Path, default=ROOT / 'gamedata')
    p.add_argument('--zlib', type=Path, required=True)
    p.add_argument('--out', type=Path, default=ROOT / 'out/swf_inflate')
    p.add_argument('--seeds', type=int, default=4)
    p.add_argument('--rounds', type=int, default=1500)
    p.add_argument('--no-mistakes', action='store_true')
    a = p.parse_args()
    (a.out / 'sys').mkdir(parents=True, exist_ok=True)
    (a.out / 'sys/mman.h').write_text(MMAN)
    types = (ROOT / 'android/runtime/recomp_types.h').read_text(encoding='utf8')
    (a.out / 'recomp_types.h').write_text(types.replace(' || !defined(__aarch64__)', ''), encoding='utf8', newline='')
    subprocess.run([sys.executable, str(ROOT / 'tests/bs2_lifted.py'), '--generated', str(a.generated), '--out', str(a.out), '--check-seams', '--roots',
                    '10D73C90,10AF8A80,10AF87F0,10AF8820,10AF8850,10AF8860,10930740,109304D0,10930500,10930680,10930A30,10D94BB0,10D9C580,10D9C5B0,'
                    '10D9C620,10D9C3A0,10D9C3B0,10D9C6D0,10D9C660,10C73790,10C737B0', '--stubs', '10D95140,10CECC50,10D0D130,10925BD0,10930910', '--seamed', '10D73C90'], check=True)
    env = dict(os.environ)
    env.setdefault('ZIG_LOCAL_CACHE_DIR', str(a.out / 'zig-local'))
    base = ['zig', 'cc', '-target', 'x86_64-windows-gnu', '-O2', '-UNDEBUG', '-w', '-fno-strict-aliasing', '-fwrapv', '-fno-sanitize=all', '-DRECOMP_X87_WINDOW', '-DRECOMP_CALL_DIAG']
    include = ['-I' + str(d) for d in (a.out, ROOT / 'android/runtime', ROOT / 'android/host', ROOT / 'tests', a.zlib)]
    native = (ROOT / 'android/host/bioshock_swf_inflate.c').read_text(encoding='utf8')

    def compile(name, source, extra, before=()):
        subprocess.run(base + list(before) + include + extra + ['-c', str(source), '-o', str(a.out / (name + '.o'))], check=True, env=env)
        return str(a.out / (name + '.o'))
    common = [compile('z_' + n, a.zlib / (n + '.c'), ['-std=gnu11']) for n in ('adler32', 'crc32', 'deflate', 'inffast', 'inflate', 'inftrees', 'trees', 'zutil')]
    lifted = {name: compile(name + '_lifted', ROOT / 'tests/bs2_lifted.c', ['-std=gnu11'] + flags) for name, flags in (('globals', []), ('locals', ['-DRECOMP_LOCAL_REGS']))}

    def build(name, text, which):
        folder = a.out / name
        folder.mkdir(exist_ok=True)
        (folder / 'bioshock_swf_inflate.c').write_text(text, encoding='utf8', newline='')
        o = compile(name + '_test', ROOT / 'tests/test_bs2_swf_inflate.c', ['-std=gnu11'], ['-I' + str(folder)])
        exe = a.out / (name + '.exe')
        subprocess.run(base + [o, lifted[which]] + common + ['-o', str(exe)], check=True, env=env)
        return exe
    exe_of = {which: build(which, native, which) for which in lifted}
    image = str(a.generated / 'input/Bioshock2.exe')
    jobs = [(which, str(seed)) for which in lifted for seed in range(1, a.seeds + 1)]
    if a.gamedata.exists():
        jobs += [(which, 'real') for which in lifted]
        list_file = str(movies(a.gamedata, a.out))

    def run(exe, seed, rounds):
        args = [str(exe), image, '1', '1', list_file] if seed == 'real' else [str(exe), image, seed, str(rounds)]
        for _ in range(8):          # Windows sometimes has a DLL where the guest window belongs
            try:
                r = subprocess.run(args, capture_output=True, text=True, timeout=900)
            except subprocess.TimeoutExpired:
                return 'timeout', '', 'timeout'
            if 'guest window' not in r.stderr:
                break
        return r.returncode, r.stdout, r.stderr
    failed = 0
    with ThreadPoolExecutor(4) as pool:
        for (which, seed), (code, out, err) in zip(jobs, pool.map(lambda j: run(exe_of[j[0]], j[1], a.rounds), jobs)):
            print('--- %s, %s: %s' % (which, seed, 'ok' if not code else 'FAILED %s' % code))
            print(out if seed in ('1', 'real') or code else out.splitlines()[-1])
            print(err, end='')
            failed += code != 0
    print('%d of %d runs failed' % (failed, len(jobs)))
    if not a.no_mistakes and not failed:
        def mistake(k):
            what, old, new = MISTAKES[k]
            assert native.count(old) == 1, 'the text for "%s" is there %d times' % (what, native.count(old))
            exe = build('mistake%d' % k, native.replace(old, new), 'globals')
            for seed in ('1', '2'):
                code, out, err = run(exe, seed, a.rounds)
                if code:
                    break
            return code, (err.strip().splitlines() or [''])[0]
        found = 0
        with ThreadPoolExecutor(4) as pool:
            for k, (code, text) in enumerate(pool.map(mistake, range(len(MISTAKES)))):
                print('mistake "%s": %s' % (MISTAKES[k][0], 'found: ' + text[:200] if code else 'NOT FOUND'))
                found += code != 0
        print('%d of %d mistakes found' % (found, len(MISTAKES)))
        failed += found != len(MISTAKES)
    shutil.rmtree(a.out / 'movies', ignore_errors=True)
    return failed != 0


if __name__ == '__main__':
    sys.exit(main())
