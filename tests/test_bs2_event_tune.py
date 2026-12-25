"""Compile real threads.c event/wait code with host machine/handle stubs.

Run under tools/build_lock.py; Windows uses --wsl-root for the same checkout.
No copied event algorithm: marked source regions are extracted on every run.
"""
import argparse
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[1]


def region(source, start, end):
    begin = source.index(start)
    return source[begin:source.index(end, begin)]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--wsl-root')
    args = parser.parse_args()
    out = ROOT / 'work/gen12/w27'
    out.mkdir(parents=True, exist_ok=True)
    source = (ROOT / 'android/host/threads.c').read_text()
    header = (ROOT / 'android/host/host.h').read_text()
    obj = region(header, 'typedef struct void_object {', '\nuint32_t void_handle_new')
    parts = [region(source, 'static void cond_init_monotonic(', '__attribute__((constructor)) static void conds_init'),
             region(source, 'static struct timespec monotonic_at(', 'static uint64_t ticket_next'),
             region(source, 'static int machine_tune_flag', '\nstatic int wait_release_first_flag'),
             region(source, 'typedef struct object_waiter {', '\nuint32_t void_wait_extra_cond'),
             region(source, '/* Bit1-only cumulative diagnostics.', '\nstatic uint32_t create_mutex')]
    (out / 'object.inc').write_bytes(obj.encode())
    (out / 'events.inc').write_bytes('\n'.join(parts).encode())
    relative = out.relative_to(ROOT).as_posix()
    prefix = ['wsl', '--cd', args.wsl_root, '-e'] if args.wsl_root else []
    subprocess.run(prefix + ['gcc', '-std=c11', '-D_POSIX_C_SOURCE=200809L', '-O2',
        '-Wall', '-Wextra', '-Werror', '-pthread', '-I' + relative,
        'tests/test_bs2_event_tune.c', '-o', relative + '/event-test'], cwd=ROOT, check=True)
    outputs = []
    for tune in (0, 2):
        result = subprocess.run(prefix + ['./' + relative + '/event-test', str(tune)],
            cwd=ROOT, check=True, capture_output=True, text=True, timeout=120)
        (out / ('tune%d.log' % tune)).write_bytes((result.stdout + result.stderr).encode())
        print(result.stdout, end='')
        outputs.append(result.stdout.split('OBSERVABLE ')[1].splitlines()[0])
    assert outputs[0] == outputs[1], outputs
    print('PASS: tune 0/2 identical observable transcript; 100000 ring hops per tune')


if __name__ == '__main__':
    main()
