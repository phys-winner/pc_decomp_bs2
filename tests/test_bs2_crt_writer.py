"""Original x86 PE oracle for BS2 CRT imports and raw CRC archive writer.
Run through tools/build_lock.py; Windows uses the installed WSL gcc.
The existing native-port test and its harness are used without modification.
"""
from pathlib import Path
import importlib.util
import argparse
import os
import random
import shutil
import struct
import subprocess
import pefile
from unicorn import Uc, UC_ARCH_X86, UC_MODE_32
from unicorn.x86_const import (UC_X86_REG_EAX, UC_X86_REG_EBX, UC_X86_REG_ECX,
    UC_X86_REG_EDX, UC_X86_REG_ESI, UC_X86_REG_EDI, UC_X86_REG_EBP,
    UC_X86_REG_ESP, UC_X86_REG_EFLAGS)

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'work/gen11/ports/oracle'
DATA, SRC, OBJECT, STACK, STOP = 0x10000, 0x10100, 0x600000, 0x800000, 0x900000
VAS = [0x10014FB0, 0x10015320, 0x10014A20, 0x100158E6, 0x100144D0, 0x1093CED0]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--wsl-root")
    options = parser.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    spec = importlib.util.spec_from_file_location('existing_ports_test', ROOT / 'tests/test_bs2_native_ports.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    (OUT / 'host.h').write_text(module.STUB)
    for name in ['bioshock_checksums.c', 'bioshock_inflate.c', 'bioshock_native_ports.h', 'crt_native.c', 'bioshock_crc_writer.c']:
        shutil.copyfile(ROOT / 'android/host' / name, OUT / name)
    shutil.copyfile(ROOT / 'tests/test_bs2_native_ports.c', OUT / 'existing.c')
    uc = Uc(UC_ARCH_X86, UC_MODE_32)
    uc.mem_map(0x1000, 0xA00000)
    for path in [ROOT / 'gamedata/gog/SP/Builds/Binaries/Bioshock2.exe', ROOT / 'generated/input/msvcr80.dll']:
        pe = pefile.PE(str(path))
        base = pe.OPTIONAL_HEADER.ImageBase
        image = pe.get_memory_mapped_image()
        uc.mem_map(base, (pe.OPTIONAL_HEADER.SizeOfImage + 4095) & ~4095)
        uc.mem_write(base, image)
    rng = random.Random(1093)
    rows = []
    for va in VAS:
        for case in range(80):
            buf = bytearray(rng.randbytes(1024))
            n = [0, 1, 2, 3, 4, 7, 16, 31, 32, 63, 64, 127, 128, 255][case % 14]
            dst = DATA + (case % 4)
            src = SRC + (case % 7)
            if va in VAS[:2] and case % 3:
                src = dst + (1 if case % 3 == 1 else -1)
            if va == 0x10014A20:
                src = rng.getrandbits(32)
            if va == 0x100144D0:
                for i in range(n): buf[dst - DATA + i] = 1 + rng.randrange(255)
                buf[dst - DATA + n] = 0
            if va == 0x100158E6:
                buf[src - DATA:src - DATA + n] = buf[dst - DATA:dst - DATA + n]
                if n and case % 3:
                    idx = [0, n // 2, n - 1][case % 3]
                    buf[src - DATA + idx] ^= 0xFF
            if va == 0x1093CED0:
                src = dst  # writer data argument is arg0; arg1 is signed length
                if case % 10 == 0: n = 0xFFFFFFFF
                if case % 10 == 1: n = 0x80000000
            seed = rng.getrandbits(32)
            uc.mem_write(DATA, bytes(buf))
            uc.mem_write(OBJECT, struct.pack('<III', 0x11460D64, 0, seed))
            args = [dst, n, 0] if va == 0x1093CED0 else [dst, src, n]
            uc.mem_write(STACK, struct.pack('<IIII', STOP, *args))
            for reg, value in [(UC_X86_REG_ESP, STACK), (UC_X86_REG_ECX, OBJECT),
                (UC_X86_REG_EAX, 0xAAAAAAAA), (UC_X86_REG_EDX, 0xBBBBBBBB),
                (UC_X86_REG_EBX, 0x1234), (UC_X86_REG_ESI, 0x2345),
                (UC_X86_REG_EDI, 0x3456), (UC_X86_REG_EBP, 0x4567), (UC_X86_REG_EFLAGS, 0x202)]:
                uc.reg_write(reg, value)
            uc.emu_start(va, STOP, count=2000000)
            assert uc.reg_read(UC_X86_REG_ESP) == STACK + (12 if va == VAS[-1] else 4)
            if va == VAS[-1]: assert uc.reg_read(UC_X86_REG_ECX) == OBJECT
            for reg, value in [(UC_X86_REG_EBX, 0x1234), (UC_X86_REG_ESI, 0x2345),
                (UC_X86_REG_EDI, 0x3456), (UC_X86_REG_EBP, 0x4567)]:
                assert uc.reg_read(reg) == value
            expected = bytes(uc.mem_read(DATA, 1024))
            state = struct.unpack('<I', uc.mem_read(OBJECT + 8, 4))[0]
            result = uc.reg_read(UC_X86_REG_EAX)
            flags = uc.reg_read(UC_X86_REG_EFLAGS)
            def array(b): return '{' + ','.join(str(x) for x in b) + '}'
            rows.append('{%su,%su,%su,%su,%su,%su,%su,%su,%s,%s}' % (
                va, dst, src, n, seed, result, state, flags, array(buf), array(expected)))
    (OUT / 'vectors.h').write_text('static const struct vector vectors[] = {\n' + ',\n'.join(rows) + '\n};\n')
    shutil.copyfile(ROOT / 'tests/test_bs2_crt_writer.c', OUT / 'test.c')
    rel = OUT.relative_to(ROOT).as_posix()
    prefix = []
    if options.wsl_root:
        prefix = ['wsl', '--cd', options.wsl_root, '-e']
    elif os.name == 'nt':
        resolved = str(ROOT.resolve()).replace('\\', '/')
        wslroot = '/mnt/' + resolved[0].lower() + resolved[2:]
        prefix = ['wsl', '--cd', wslroot, '-e']
    subprocess.run(prefix + ['gcc', '-std=c11', '-D_POSIX_C_SOURCE=200809L', '-O2', '-fno-strict-aliasing',
        '-Wall', '-Wextra', '-Werror', rel + '/test.c', '-lz', '-o', rel + '/test'], cwd=ROOT, check=True)
    subprocess.run(prefix + ['./' + rel + '/test'], cwd=ROOT, check=True)
    print('PASS: 480 original-x86 oracle vectors (80 per port), native and verify; existing tests unchanged')


if __name__ == '__main__':
    main()
