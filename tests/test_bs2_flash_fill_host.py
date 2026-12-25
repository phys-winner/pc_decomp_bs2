"""Build and run actual Flash adapter against a host guest-memory stub.

Run under tools/build_lock.py. On Windows pass --wsl-root with the checkout's
WSL path; the executable and scratch files remain inside this project.
"""
import argparse
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[1]
STUB = r'''#ifndef TEST_HOST_H
#define TEST_HOST_H
#include <stdint.h>
#include <stddef.h>
#define BS2_BS1_HOOKS 0
extern uint8_t guest[0x100000];
#define GPTR(a) (guest + (uint32_t)(a))
#define MEM8(a) (*(uint8_t *)GPTR(a))
#define MEM16(a) (*(uint16_t *)GPTR(a))
#define MEM32(a) (*(uint32_t *)GPTR(a))
#define MEMF(a) (*(float *)GPTR(a))
int void_vm_readable(uint32_t, uint32_t);
void void_log(const char *, ...);
#endif
'''


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--wsl-root')
    args = parser.parse_args()
    relative = Path('work/gen15/r2c/host-test')
    folder = ROOT / relative
    folder.mkdir(parents=True, exist_ok=True)
    (folder / 'host.h').write_bytes(STUB.encode())
    (folder / 'input.h').write_bytes(b'')
    (folder / 'bioshock_flash_aspect.c').write_bytes((ROOT / 'android/host/bioshock_flash_aspect.c').read_bytes())
    (folder / 'test.c').write_bytes((ROOT / 'tests/test_bs2_flash_fill_host.c').read_bytes())
    prefix = ['wsl', '--cd', args.wsl_root, '-e'] if args.wsl_root else []
    subprocess.run(prefix + ['gcc', '-std=c11', '-D_POSIX_C_SOURCE=200809L', '-O2', '-Wall', '-Wextra',
                             '-Werror', '-fno-strict-aliasing', (relative / 'test.c').as_posix(),
                             '-o', (relative / 'test').as_posix()], cwd=ROOT, check=True)
    subprocess.run(prefix + ['./' + (relative / 'test').as_posix()], cwd=ROOT, check=True)


if __name__ == '__main__':
    main()
