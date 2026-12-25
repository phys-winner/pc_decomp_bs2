"""NO_OVERWRITE rounds (r10_reuse.h) and left-out draws (r10_partners.h): builds tests/test_r10_reuse.c for this PC with zig cc
(--cc for another compiler) and runs it. Run it under tools/build_lock.py."""
import argparse, os, shlex, subprocess, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--cc', default='zig cc')
    a = p.parse_args()
    out = ROOT / 'build/tests'
    out.mkdir(parents=True, exist_ok=True)
    exe = out / ('test_r10_reuse.exe' if os.name == 'nt' else 'test_r10_reuse')
    subprocess.run([*shlex.split(a.cc), '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-I' + str(ROOT / 'android/render10'),
                    str(ROOT / 'tests/test_r10_reuse.c'), '-o', str(exe)], check=True)
    code = subprocess.run([str(exe)], timeout=300).returncode
    print('r10 reuse / partners: ' + ('ok' if not code else f'FAILED at line {code} of tests/test_r10_reuse.c'))
    return bool(code)


if __name__ == '__main__':
    sys.exit(main())
