"""Packed SSE as NEON (tools/packed_sse.py, android/runtime/guest_packed.h): every distinct operation of the lifted code, original text
against converted text, compiled with the build's floating point flags and run in Unicorn over all pairs of edge values.

    python tests/packed_sse_test.py CLANG [GENERATED]
"""
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / 'tools'), str(ROOT / 'tests')]
import packed_sse
import state_locals_compare as T
import unicorn as U
import unicorn.arm64_const as A

EDGE = [0x00000000, 0x80000000, 0x7F800000, 0xFF800000, 0x7FC00000, 0xFFC12345, 0x7F800001, 0xFF923456, 0x00000001, 0x80000001, 0x007FFFFF,
        0x00800000, 0x80800000, 0x7F7FFFFF, 0xFF7FFFFF, 0x3F800000, 0xBF800000, 0x3F7FFFFF, 0x3F800001, 0x34000000, 0x42F6E979, 0xC2F6E979,
        0x1E3CE508, 0x5F3759DF, 0xDF3759DF, 0x4B800000, 0x4B7FFFFF, 0xFFFFFFFF, 0x7FFFFFFF, 0x12345678, 0x3EAAAAAB, 0xBEAAAAAB]
FLAGS = ('--target=aarch64-linux-android30 -O2 -fPIC -shared -nostdlib -fno-strict-aliasing -fwrapv -ffp-contract=off -fno-math-errno '
         '-mno-outline-atomics -std=gnu11 -w -Wl,-z,max-page-size=4096').split()
BASE, DATA = 0x10000000, 0x20000000


def operations(generated):
    """{original text with the memory operand at address 0: converted text}"""
    found = {}
    for path in sorted(Path(generated).glob('*/*.c')):
        for line in path.read_text(errors='surrogateescape').splitlines():
            m = packed_sse.LINE.match(line) if '_xmm[' in line else None
            new = packed_sse.statement(m[2]) if m else None
            if not new:
                continue
            address = re.search(r'xmm_ld\(((?:[^()]|\([^()]*\))*)\)', new)
            old = m[2]
            if address:
                old = old.replace('xmm_ld(%s)' % address[1], 'xmm_ld(0)')
                for i in range(4):
                    old = old.replace('MEM32(%s%s)' % (address[1], ' + %d' % (4 * i) if i else ''), 'MEM32(%d)' % (4 * i))
                new = new.replace('xmm_ld(%s)' % address[1], 'xmm_ld(0)')
            if re.search(r'MEM32\((?!\d+\))|xmm_ld\((?!0\))', old + new):
                raise SystemExit('address not replaced: %s -> %s' % (old, new))
            found[old] = new
    return found


def source(found):
    text = ['#define RECOMP_GENERATED_CODE', '#include "recomp_types.h"', '#include "guest_packed.h"', '#undef _xmm', '#undef MEM32',
            '#undef xmm_ld'] + ['#undef ' + r for r in ('eax', 'ebx', 'ecx', 'edx', 'esi', 'edi')]
    text += ['#define MEM32(a) (*(const uint32_t *)((const uint8_t *)x + 128 + (a)))',
             '#define xmm_ld(a) ({ xmm_t _in; memcpy(&_in, (const uint8_t *)x + 128 + (a), 16); _in; })']
    for i, pair in enumerate(found.items()):
        for kind, code in zip('on', pair):
            text.append('__attribute__((visibility("default"))) void %s%d(xmm_t *x) { xmm_t _xmm[8]; uint32_t eax = 0, ebx = 0, ecx = 0, edx = 0, '
                        'esi = 0, edi = 0; memcpy(_xmm, x, 128); %s memcpy(x, _xmm, 128); x[9].u32[0] = eax ^ ebx ^ ecx ^ edx ^ esi ^ edi; }'
                        % (kind, i, code))
    return '\n'.join(text) + '\n'


def main():
    clang = sys.argv[1]
    found = operations(sys.argv[2] if len(sys.argv) > 2 else ROOT / 'generated')
    with tempfile.TemporaryDirectory() as folder:
        c, so = Path(folder) / 't.c', Path(folder) / 't.so'
        c.write_text(source(found))
        subprocess.run([clang, *FLAGS, *('-I%s' % (ROOT / d) for d in ('android/runtime', 'android/host')), str(c), '-o', str(so)], check=True)
        elf, data = T.Elf(str(so)), so.read_bytes()
    uc = U.Uc(U.UC_ARCH_ARM64, U.UC_MODE_ARM)
    uc.mem_map(BASE, 1 << 22)
    offset, count = struct.unpack_from('<Q', data, 32)[0], struct.unpack_from('<H', data, 56)[0]
    for i in range(count):
        kind, _, at, va, _, size = struct.unpack_from('<IIQQQQ', data, offset + 56 * i)
        if kind == 1:
            uc.mem_write(BASE + va, data[at:at + size])
    uc.mem_map(DATA, 1 << 16)
    uc.reg_write(A.UC_ARM64_REG_CPACR_EL1, 3 << 20)
    pairs = [(a, b) for a in EDGE for b in EDGE]
    pairs += [(0, 0)] * (-len(pairs) % 4)
    cases = different = 0
    for i, (old, new) in enumerate(found.items()):
        used = sorted({int(n) for n in re.findall(r'_xmm\[(\d)\]', old)})
        for k in range(0, len(pairs), 4):
            lanes = [[p[0] for p in pairs[k:k + 4]], [p[1] for p in pairs[k:k + 4]]]
            image = [[0x3F800000 + 64 * r + l for l in range(4)] for r in range(10)]
            for j, r in enumerate(used[:2]):
                image[r] = lanes[j]
            image[8] = lanes[1]
            start = b''.join(struct.pack('<4I', *row) for row in image)
            out = []
            for kind in 'on':
                uc.mem_write(DATA, start)
                uc.reg_write(A.UC_ARM64_REG_X0, DATA)
                uc.reg_write(A.UC_ARM64_REG_SP, DATA + 0xF000)
                uc.reg_write(A.UC_ARM64_REG_X30, BASE + (1 << 22) - 16)
                uc.emu_start(BASE + elf.symbols['%s%d' % (kind, i)], BASE + (1 << 22) - 16)
                out.append(bytes(uc.mem_read(DATA, 160)))
            cases += 1
            if out[0] != out[1]:
                different += 1
                if different <= 8:
                    print('DIFFERENT', old[:120], '->', new, [hex(v) for v in lanes[0] + lanes[1]], out[0].hex(' ', 4), out[1].hex(' ', 4), sep='\n  ')
    kinds = sorted({n for new in found.values() for n in re.findall(r'\brc_\w+', new)})
    print(f'{len(found)} distinct operations ({", ".join(kinds)}), {cases} cases of 4 lanes, {different} different')
    return different != 0


if __name__ == '__main__':
    sys.exit(main())
