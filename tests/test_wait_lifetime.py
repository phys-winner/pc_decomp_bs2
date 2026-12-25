"""Waits of the host against CloseHandle and against jumps of the wall clock (tests/test_wait_lifetime.c).

Compiles the shipped android/host/threads.c complete, with the wait of bioshock_offlock.c and the surface wait of android_main.c.
Windows: zig, stand-ins for the Linux parts in tests/win_threads/, every object on its own pages (a read after the free is a fault).
  python tests/test_wait_lifetime.py                         # the sources of this tree
  python tests/test_wait_lifetime.py --host DIR              # threads.c, bioshock_offlock.c, android_main.c of another state
  python tests/test_wait_lifetime.py --case stress --seeds 8
  python tests/test_wait_lifetime.py --linux-tsan OUT        # only builds a Linux program with the thread sanitizer; run it there
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
CASES = {'close': 2, 'many': 12, 'setclose': 60, 'race': 700, 'exit': 60, 'stress': 2500}


def region(text, start, end):
    at = text.index(start)
    return text[at:text.index(end, at)]


def build(host, out, linux):
    out.mkdir(parents=True, exist_ok=True)
    types = (ROOT / 'android/runtime/recomp_types.h').read_text(encoding='utf8')
    (out / 'recomp_types.h').write_text(types.replace(' || !defined(__aarch64__)', ''), encoding='utf8', newline='')
    off = (host / 'bioshock_offlock.c').read_text(encoding='utf8')
    (out / 'offlock_region.inc').write_text(region(off, 'static uint64_t offlock_ns(void)', '\n}\n') + '\n}\n' +
        region(off, 'static int mixing;', '/* The flag word of a DSP unit'), encoding='utf8', newline='')
    main = (host / 'android_main.c').read_text(encoding='utf8')
    wait = region(main, '    ANativeWindow *old = window;', '    void_guest_affinity_refresh();')
    wait = '\n'.join(l for l in wait.split('\n') if 'display_width' not in l and 'ut3_adpf' not in l)
    (out / 'window_region.inc').write_text('static ANativeWindow *window;\nstatic pthread_mutex_t window_lock = PTHREAD_MUTEX_INITIALIZER;\n' +
        region(main, 'static pthread_cond_t window_cond', 'static int display_width') +
        region(main, 'void void_android_window_ack(', 'JNIEXPORT') +
        'static void surface_gone(void)\n{\n    ANativeWindow *next = NULL; const int surface = 0;\n    pthread_mutex_lock(&window_lock);\n' + wait + '}\n',
        encoding='utf8', newline='')
    exe = out / ('wait_lifetime.elf' if linux else 'wait_lifetime.exe')
    command = ['zig', 'cc', '-target', 'x86_64-linux-gnu.2.31' if linux else 'x86_64-windows-gnu', '-std=gnu11', '-O1', '-g', '-w',
        '-fno-strict-aliasing', '-fwrapv', '-DRECOMP_X87_WINDOW', '-DRECOMP_CALL_DIAG', '-DTHREADS_C="%s"' % (host / 'threads.c').as_posix(), '-I' + str(out)]
    command += ['-fsanitize=thread', '-D_GNU_SOURCE'] if linux else ['-Itests/win_threads', '-include', 'tests/win_threads/win_threads.h']
    command += ['-I' + str(host), '-Iandroid/host', '-Iandroid/runtime', '-Itests/r10_mock', '-Itests', 'tests/test_wait_lifetime.c',
                str(host / 'core_fight.c') if (host / 'core_fight.c').exists() else 'android/host/core_fight.c', '-o', str(exe), '-lpthread']
    env = dict(os.environ)
    env.setdefault('ZIG_LOCAL_CACHE_DIR', str(out / 'zig-local'))
    subprocess.run(command, cwd=ROOT, check=True, env=env)
    return exe


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--host', type=Path, default=ROOT / 'android/host')
    parser.add_argument('--out', type=Path, default=ROOT / 'out/wait_lifetime')
    parser.add_argument('--case', action='append')
    parser.add_argument('--seeds', type=int, default=2)
    parser.add_argument('--linux-tsan', type=Path)
    a = parser.parse_args()
    if a.linux_tsan:
        print(build(a.host.resolve(), a.linux_tsan.resolve(), True))
        return
    exe, failed = build(a.host.resolve(), a.out.resolve(), False), 0
    old = {'BIOSHOCK_MACHINE_HANDOVER': '0'}
    runs = []
    monotonic = 'cond_init_monotonic' in (a.host / 'threads.c').read_text(encoding='utf8')
    if not a.case and not monotonic:
        print('clock cases left out: this threads.c still waits on the wall clock')
    for case in a.case or list(CASES) + ['clock'] * monotonic:
        if case == 'clock':
            for k in range(1, 9):
                runs.append((case, 1, k, old if k == 7 else {}))
            continue
        for seed in range(1, a.seeds + 1):
            for env in ({}, old, {'BIOSHOCK_LEGACY_WAKE': '1'}, {'BIOSHOCK_MACHINE_TUNE': '2'}):
                runs.append((case, seed, CASES[case], env))
    for case, seed, rounds, env in runs:
        label = '%-8s seed %d %s' % (case, seed, ' '.join('%s=%s' % x for x in env.items()))
        try:
            r = subprocess.run([str(exe), case, str(seed), str(rounds)], env={**os.environ, **env}, capture_output=True, text=True, timeout=90)
            code, text = r.returncode, (r.stdout.strip() + ' ' + r.stderr.strip()).strip()
        except subprocess.TimeoutExpired as e:
            code, text = 'HANG', ''
        failed += code != 0
        print('%s %s: %s' % ('ok  ' if code == 0 else 'FAIL', label, text if code == 0 else '[%s] %s' % (code, text)), flush=True)
    print('%d of %d runs failed' % (failed, len(runs)))
    sys.exit(1 if failed else 0)


if __name__ == '__main__':
    main()
