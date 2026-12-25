"""Compile and exercise the File Streaming suspend-sleep adapter on the host."""
import argparse
import os
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[1]
REL = Path('work/gen15/r6c/host-test')
STUB = r'''#ifndef TEST_HOST_H
#define TEST_HOST_H
#include <stdint.h>
#define BS2_BS1_HOOKS 0
uint32_t *test_mem(uint32_t);
#define MEM32(a) (*test_mem((uint32_t)(a)))
extern uint32_t g_eax;
int void_vm_readable(uint32_t, uint32_t);
int void_machine_is_owned(void);
void void_blocking_begin(void);
void void_blocking_end(void);
uint64_t void_monotonic_ns(void);
void void_log(const char *, ...);
#endif
'''


def build_and_run(wsl_root=None):
    out = ROOT / REL
    out.mkdir(parents=True, exist_ok=True)
    (out / 'host.h').write_bytes(STUB.encode())
    (out / 'input.h').write_bytes(b'')
    (out / 'test.c').write_bytes((ROOT / 'tests/test_bs2_stream_suspend.c').read_bytes())
    (out / 'bioshock_stream_suspend.c').write_bytes(
        (ROOT / 'android/host/bioshock_stream_suspend.c').read_bytes()
    )
    prefix = ['wsl', '--cd', wsl_root, '-e'] if wsl_root else []
    executable = './' + (REL / 'test').as_posix()
    compile_command = [
        'gcc', '-std=c11', '-D_POSIX_C_SOURCE=200809L', '-Dnanosleep=fake_nanosleep',
        '-Wall', '-Wextra', '-Werror', '-O2',
        (REL / 'test.c').as_posix(), (REL / 'bioshock_stream_suspend.c').as_posix(),
        '-pthread', '-o', executable,
    ]
    command = prefix + ['python3', '-X', 'utf8', 'tools/build_lock.py', 'run',
                        '--name', 'bs2-stream-host-test', '--', *compile_command]
    subprocess.run(command, cwd=ROOT, check=True)
    cases = ('off', 'zero', 'normal', 'pending', 'wake', 'mismatch', 'invalid',
             'changed', 'unowned', 'paused', 'pausedoff', 'noack', 'wrongbits', 'trace')
    for case in cases:
        enabled = '0' if case == 'off' else '1'
        env_args = ['env', f'BIOSHOCK_FILE_STREAM_SUSPEND_WAKE={enabled}']
        # 'paused' runs without the variable: the backoff is on by default.
        if case == 'pausedoff':
            env_args.append('BIOSHOCK_FILE_STREAM_PAUSED_BACKOFF=0')
        if case == 'trace':
            env_args.append('BIOSHOCK_PAUSE_TRACE=1')
        subprocess.run(prefix + [*env_args, executable, case], cwd=ROOT, check=True)


def test_stream_suspend_adapter():
    if os.name == 'nt':
        root = subprocess.check_output(
            ['wsl', '--cd', str(ROOT), '-e', 'pwd'], text=True, stderr=subprocess.DEVNULL
        ).strip()
        build_and_run(root)
    else:
        build_and_run()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--wsl-root')
    args = parser.parse_args()
    build_and_run(args.wsl_root)


if __name__ == '__main__':
    main()
