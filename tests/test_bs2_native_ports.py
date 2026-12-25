"""Compile/run the actual C adapters against host references (no device).

Run under tools/build_lock.py. Linux needs gcc and zlib development headers.
Windows can use WSL with --wsl-root pointing at this same checkout in WSL.
"""
import argparse
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[1]
STUB = r'''
#ifndef TEST_HOST_H
#define TEST_HOST_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef void (*void_fn)(void);
extern uint8_t guest[];
extern uint32_t g_eax, g_ecx, g_edx, g_esp, g_ebx, g_esi, g_edi, g_ebp, g_mxcsr;
extern uint32_t g_flag_k, g_flag_a, g_flag_b, g_flag_cf;
#define GPTR(a) (guest + (uint32_t)(a))
#define MEM8(a) (*(uint8_t *)GPTR(a))
#define MEM16(a) (*(uint16_t *)GPTR(a))
#define MEM32(a) (*(uint32_t *)GPTR(a))
#define ARG(i) MEM32(g_esp + 4u + 4u * (i))
enum { FK_TEST, FK_CMP, FK_ADD };
int void_vm_readable(uint32_t, uint32_t);
int void_vm_writable(uint32_t, uint32_t);
void void_blocking_begin(void);
void void_blocking_end(void);
uint64_t void_perf_now_ns(void);
void void_log(const char *, ...);
#endif
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--wsl-root")
    args = parser.parse_args()
    relative = Path("work/gen10/native-ports-tests")
    folder = ROOT / relative
    folder.mkdir(parents=True, exist_ok=True)
    (folder / "host.h").write_bytes(STUB.encode())
    for name in ("bioshock_checksums.c", "bioshock_inflate.c", "bioshock_native_ports.h"):
        (folder / name).write_bytes((ROOT / "android/host" / name).read_bytes())
    (folder / "test.c").write_bytes((ROOT / "tests/test_bs2_native_ports.c").read_bytes())
    prefix = ["wsl", "--cd", args.wsl_root, "-e"] if args.wsl_root else []
    subprocess.run(prefix + ["gcc", "-std=c11", "-D_POSIX_C_SOURCE=200809L", "-O2", "-fno-strict-aliasing",
                            "-Wall", "-Wextra", "-Werror", (relative / "test.c").as_posix(),
                            "-lz", "-o", (relative / "test").as_posix()], cwd=ROOT, check=True)
    subprocess.run(prefix + ["./" + (relative / "test").as_posix()], cwd=ROOT, check=True)


if __name__ == "__main__":
    main()
