"""Compile production FMOD ports and untouched lifted bodies on the host.

Run under the shared build lock; --wsl-root names this checkout in WSL.
Only the runtime header's ARM-only admission check is removed for scalar
host execution. The actual x87, flags, stack and call macros are retained.
"""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
VAS = (0x10FA6F7C, 0x10FE896D, 0x10FE8EAA)


def compile_checked(command):
    # Capture both streams: WSL's inherited Windows file handles can otherwise
    # overwrite earlier stdout when the suite is redirected to one log file.
    result = subprocess.run(command, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    print(result.stdout, end='', flush=True)
    result.check_returncode()


def constructor_fixtures(out):
    """Use original x86 instructions, including all byte residues modulo 16."""
    import pefile
    from unicorn import Uc, UC_ARCH_X86, UC_MODE_32
    from unicorn.x86_const import UC_X86_REG_EBX, UC_X86_REG_ESP
    path = ROOT / 'generated/input/Bioshock2.exe'
    assert hashlib.sha256(path.read_bytes()).hexdigest() == 'bd74ff9bbffc59f9e73e0035aca96f21acbce85c73a69c17f338228f49211c29'
    pe = pefile.PE(str(path))
    base = pe.OPTIONAL_HEADER.ImageBase
    vm = Uc(UC_ARCH_X86, UC_MODE_32)
    vm.mem_map(base, (pe.OPTIONAL_HEADER.SizeOfImage + 4095) & ~4095)
    vm.mem_write(base, pe.get_memory_mapped_image())
    vm.mem_map(0x100000, 0x10000)
    rows = []
    for alignment in range(16):
        state = 0x100000 + alignment
        vm.mem_write(0x100000, bytes(0x600))
        vm.reg_write(UC_X86_REG_EBX, state)
        vm.reg_write(UC_X86_REG_ESP, 0x10f000)
        vm.emu_start(0x10FE9CFB, 0x10FE9D25, count=30)
        history = int.from_bytes(vm.mem_read(state + 0x1f4, 4), 'little')
        butterfly = int.from_bytes(vm.mem_read(state + 0x1f8, 4), 'little')
        assert history == (state + 0x1a3) & ~15
        assert butterfly == (state + 0x103) & ~15
        assert state <= history and history + 32 <= state + 0x5ac
        assert state <= butterfly and butterfly + 96 <= state + 0x5ac
        rows.append(dict(state=state, history=history, butterfly=butterfly))
    (out / 'constructor-proof.json').write_bytes((json.dumps(rows, indent=2) + '\n').encode())
    data = 'static const uint32_t constructor_layouts[16][3] = {\n'
    data += ''.join('    {0x%xu,0x%xu,0x%xu},\n' % (r['state'], r['history'], r['butterfly']) for r in rows)
    (out / 'constructor.inc').write_bytes((data + '};\n').encode())
    print('PASS original x86 constructor: all 16 byte residues, four supported word alignments', flush=True)


# Raw host-only oracle policy: release uses rewritten x87 locals. Preserve the
# pre-w72 raw fp_sp/depth/physical-tag/bias checks at both verifier call sites,
# while comparing logical live slots and recording stale empty payloads. This
# modifies only the generated host copy, never android/host or the --x87 build.
RAW_X87_ORACLE = r'''
static unsigned test_raw_empty_observed;
static int test_raw_x87_same(const dsp_diag *d, unsigned *empty_changed) {
    if (g_fp_sp < 0 || g_fp_sp > RECOMP_X87_SLOTS-8 || g_fp_top != d->depth || lift32_top() != d->top)
        return 0;
    for (unsigned i=0;i<8;++i) {
        unsigned tag=(g_fpu_tw>>(2u*((lift32_top()+i)&7u)))&3u;
        unsigned want_tag=(d->tags>>(2u*((d->top+i)&7u)))&3u;
        uint64_t got,want; memcpy(&got,&g_st[i],8); memcpy(&want,&d->st[i],8);
        if (tag!=want_tag) return 0;
        if (tag==3) {
            if (got!=want || g_st_i64[i]!=d->shadow[i]) *empty_changed=1;
            continue;
        }
        int both_nan=(got&UINT64_C(0x7fffffffffffffff))>UINT64_C(0x7ff0000000000000) &&
                     (want&UINT64_C(0x7fffffffffffffff))>UINT64_C(0x7ff0000000000000);
        if ((got!=want && !both_nan) || g_st_i64[i]!=d->shadow[i]) return 0;
    }
    return 1;
}
'''

MP3_CORRUPT = ('if (test_corrupt && fmod_inner) { uint32_t _a = test_corrupt_address; '
               'if (test_corrupt == 1) MEM32(_a) ^= 1u; '
               'else for (uint32_t _i = 0; _i < 0x900u; _i += 4u) '
               'if ((MEM32(_a + _i) & 0x7fffffffu) > 0x7f800000u) { MEM32(_a + _i) ^= 0x00200001u; break; } } ')


def mp3_suite(options, out, rel, prefix, runner, compiler, flags, plan):
    """10FED2C8 (FMOD Layer III Huffman/dequantize): native vs untouched lift
    on the original PE image; the runtime tables are rebuilt in the test as
    10FEC0C8 builds them."""
    import build_android
    import pefile
    wanted = ('sub_10FED2C8', 'sub_10FEA914')
    found = {name: [] for name in wanted}
    for path in (ROOT / 'generated/bioshock2').glob('functions_*.c'):
        text = path.read_text()
        for name in wanted:
            begin = text.find(f'void {name}(void) {{')
            if begin >= 0:
                found[name].append(text[begin:text.index('\n}\n', begin) + 3])
    pins, bodies = {}, {}
    for name in wanted:
        assert len(found[name]) == 1, name
        pins[name] = hashlib.sha256(found[name][0].encode()).hexdigest()
        body = found[name][0]
        if plan is not None:
            import x87_locals
            body = x87_locals.apply_x87(body.encode(), plan).decode()
        bodies[name] = body
    original = bodies['sub_10FED2C8']
    seam = next(s for s in build_android.SEAMS if s[0] == 0x10FED2C8)
    assert original.count(seam[1]) == 1
    production = original.replace(seam[1], seam[2])
    tail = 'RECOMP_FLAGS_OUT(); esp += 24;'
    assert production.count(tail) == 1
    production = production.replace(tail, MP3_CORRUPT + tail)
    (out / 'mp3_lifted.inc').write_bytes('\n'.join((
        'void sub_10FEA914(void);', original.replace('void sub_10FED2C8(', 'void lifted_10FED2C8('),
        production, bodies['sub_10FEA914'])).encode())
    path = ROOT / 'generated/input/Bioshock2.exe'
    assert hashlib.sha256(path.read_bytes()).hexdigest() == 'bd74ff9bbffc59f9e73e0035aca96f21acbce85c73a69c17f338228f49211c29'
    pe = pefile.PE(str(path))
    assert pe.OPTIONAL_HEADER.ImageBase == 0x10900000 and pe.OPTIONAL_HEADER.SizeOfImage == 0x145F000
    image = pe.get_memory_mapped_image()[:0x145F000]
    (out / 'image.bin').write_bytes(image + bytes(0x145F000 - len(image)))
    compile_checked(prefix + [*compiler, '-std=gnu11', *flags, '-fno-strict-aliasing', '-ffp-contract=off',
                              '-fwrapv', '-w', '-I' + rel, 'tests/test_bs2_fmod_mp3.c', '-lm', '-o', rel + '/test_mp3'])
    results = []
    for mode in (() if options.probes_only else ('0', '1', '2')):
        result = subprocess.run(prefix + runner + ['./' + rel + '/test_mp3', mode, str(options.trials), rel + '/image.bin'],
                                cwd=ROOT, capture_output=True, text=True, timeout=1800)
        print(result.stdout, end='', flush=True)
        (out / f'mp3-mode{mode}.log').write_bytes((result.stdout + result.stderr).encode())
        if result.returncode:
            print(result.stderr[-4000:], file=sys.stderr)
            result.check_returncode()
        results.append(result.stdout)
    failures = []
    for probe in ('diagnostics', 'integer', 'nan'):
        result = subprocess.run(prefix + runner + ['./' + rel + '/test_mp3', '2', '1', rel + '/image.bin', probe],
                                cwd=ROOT, capture_output=True, text=True, timeout=120)
        (out / ('mp3-probe-' + probe + '.log')).write_bytes((result.stdout + result.stderr).encode())
        print('mp3', probe, 'PASS' if not result.returncode else 'FAIL', result.stdout, result.stderr[-2000:], flush=True)
        if result.returncode: failures.append(probe)
    if failures: raise AssertionError('Failed mp3 probes: ' + ', '.join(failures))
    return pins, results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--wsl-root')
    parser.add_argument('--trials', type=int, default=1200)
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--probes-only', action='store_true')
    parser.add_argument('--arm', action='store_true', help='Cross-compile and run NEON with qemu-aarch64')
    parser.add_argument('--x87', action='store_true', help='Also exercise the bounded x87 rewrite used by the APK')
    options = parser.parse_args()
    suffix = ('-arm' if options.arm else '') + ('-x87' if options.x87 else '') + ('-asan' if options.sanitize else '')
    out = ROOT / ('work/fmod-dsp-tests' + suffix)
    out.mkdir(parents=True, exist_ok=True)
    constructor_fixtures(out)
    sys.path.insert(0, str(ROOT / 'tools'))
    import build_android
    if options.x87:
        import x87_locals
        assert x87_locals.bounded_tables_enabled()
        plan = x87_locals.Plan(x87_locals.X87_JSON)
    header = (ROOT / 'android/runtime/recomp_types.h').read_text()
    admission = '#error "This header is the ARM64 runtime model; x86 builds use native/recomp_types.h"'
    assert header.count(admission) == 1
    header = header.replace(admission, '/* Scalar host oracle: architecture admission only. */')
    (out / 'recomp_types.h').write_bytes(header.encode())
    for name in ('bs2_config.h', 'instruction_math.h'):
        shutil.copyfile(ROOT / 'android/runtime' / name, out / name)
    (out / 'host.h').write_bytes(b'''#include "recomp_types.h"
#include <stdarg.h>
typedef void (*void_fn)(void);
#define ARG(i) MEM32(g_esp + 4u + (i) * 4u)
void void_log(const char *, ...);
int void_vm_readable(uint32_t, uint32_t);
int void_vm_writable(uint32_t, uint32_t);
''')
    source = (ROOT / 'android/host/bioshock_fmod_dsp.c').read_text()
    if not options.x87:
        marker = 'static void dsp_diag_context(unsigned id, const dsp_diag *d)'
        assert source.count(marker) == 1 and source.count('!dsp_x87_same(&diag)') == 2
        source = source.replace(marker, RAW_X87_ORACLE + '\n' + marker)
        source = source.replace('!dsp_x87_same(&diag)',
            '(!test_raw_x87_same(&diag, &test_raw_empty_observed) || g_fp_sp != fp_sp || '
            'g_fp_top != fp_top || g_fpu_tw != tags || g_fpu_top_bias != bias)')
        print('RAW HOST ORACLE: pre-w72 metadata checks + live-slot comparison; empty payload differences counted', flush=True)
    (out / 'bioshock_fmod_dsp.c').write_bytes(source.encode())
    bodies, pins = [], {}
    for va in VAS:
        symbol = f'sub_{va:08X}'
        matches = []
        for path in (ROOT / 'generated/bioshock2').glob('functions_*.c'):
            text = path.read_text()
            begin = text.find(f'void {symbol}(void) {{')
            if begin >= 0:
                matches.append(text[begin:text.index('\n}\n', begin) + 3])
        assert len(matches) == 1
        original = matches[0]
        pins[symbol] = hashlib.sha256(original.encode()).hexdigest()
        if options.x87:
            original = x87_locals.apply_x87(original.encode(), plan).decode()
        seam = next(s for s in build_android.SEAMS if s[0] == va)
        assert original.count(seam[1]) == 1
        production = original.replace(seam[1], seam[2])
        if va == 0x10FE8EAA:
            # Deliberately corrupt one unused INTEGER word only in the verification
            # oracle, to prove NaN payload tolerance cannot hide integer damage.
            production = production.replace('RECOMP_FLAGS_OUT(); esp += 32;',
                'if (test_corrupt_integer && fmod_inner) MEM32(0x100000u)=0x7fc00001u; '
                'if (test_corrupt_address && fmod_inner) MEM32(test_corrupt_address)^=1u; '
                'RECOMP_FLAGS_OUT(); esp += 32;')
        bodies += [original.replace(f'void {symbol}(', f'void lifted_{va:08X}('), production]
    (out / 'lifted.inc').write_bytes('\n'.join(bodies).encode())
    import pefile
    image = pefile.PE(str(ROOT / 'generated/input/Bioshock2.exe')).get_memory_mapped_image()
    constants = []
    for address, size in ((0x1147EBAC, 4), (0x11481F80, 4), (0x1154A630, 4), (0x1154D130, 8)):
        data = image[address - 0x10900000:address - 0x10900000 + size]
        assert len(data) == size
        constants.append('memcpy(GPTR(0x%08Xu), (unsigned char[]){%s}, %d);' %
                         (address, ','.join(str(x) for x in data), size))
    (out / 'constants.inc').write_bytes('\n'.join(constants).encode())
    rel = out.relative_to(ROOT).as_posix()
    prefix = ['wsl', '--cd', options.wsl_root, '-e'] if options.wsl_root else []
    flags = ['-O1', '-g', '-fsanitize=address,undefined', '-fno-sanitize=alignment'] if options.sanitize else ['-O2']
    if options.x87: flags += ['-DFMOD_TEST_X87_LOCALS=1']
    compiler = ['clang', '--target=aarch64-linux-gnu', '--gcc-toolchain=/usr'] if options.arm else ['gcc']
    command = [*compiler, '-std=gnu11', *flags, '-fno-strict-aliasing', '-ffp-contract=off',
               '-fwrapv', '-w', '-I' + rel, 'tests/test_bs2_fmod_dsp.c', '-lm', '-o', rel + '/test']
    compile_checked(prefix + command)
    results = []
    runner = ['qemu-aarch64', '-L', '/usr/aarch64-linux-gnu'] if options.arm else []
    for mode in (() if options.probes_only else ('0', '1', '2')):
        result = subprocess.run(prefix + runner + ['./' + rel + '/test', mode, str(options.trials)],
                                cwd=ROOT, capture_output=True, text=True, timeout=300)
        print(result.stdout, end='', flush=True)
        (out / f'mode{mode}.log').write_bytes((result.stdout + result.stderr).encode())
        if result.returncode:
            print(result.stderr, file=sys.stderr)
            result.check_returncode()
        results.append(result.stdout)
    probe_failures = []
    for probe in ('downmix-eax', 'downmix-c1', 'filter-c1', 'reverb-c1', 'slots', 'nan-integer',
                  'inline-layout', 'inline-nan', 'diagnostics'):
        mode = '2' if probe in ('nan-integer', 'inline-nan', 'diagnostics') else '1'
        result = subprocess.run(prefix + runner + ['./' + rel + '/test', mode, '1', probe],
                                cwd=ROOT, capture_output=True, text=True, timeout=60)
        (out / ('probe-' + probe + '.log')).write_bytes((result.stdout + result.stderr).encode())
        print(probe, 'PASS' if not result.returncode else 'FAIL', result.stdout, result.stderr, flush=True)
        if result.returncode: probe_failures.append(probe)
    if probe_failures: raise AssertionError('Failed probes: ' + ', '.join(probe_failures))
    mp3_pins, mp3_results = mp3_suite(options, out, rel, prefix, runner, compiler, flags, plan if options.x87 else None)
    pins.update(mp3_pins)
    (out / 'results.json').write_bytes((json.dumps(dict(
        lifted_sha256=pins, sanitized=options.sanitize, arm=options.arm, x87=options.x87, trials=options.trials,
        results=results, mp3=mp3_results), indent=2) + '\n').encode())


if __name__ == '__main__':
    main()
