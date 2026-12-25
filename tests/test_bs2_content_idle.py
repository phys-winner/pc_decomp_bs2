"""Run under tools/build_lock.py; pass --wsl-root when gcc runs in WSL."""
import argparse
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[1]

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--wsl-root')
    args = parser.parse_args()
    rel = Path('work/gen15/out-r7b/host-test')
    out = ROOT / rel
    out.mkdir(parents=True, exist_ok=True)
    (out / 'host.h').write_bytes(b'')
    (out / 'input.h').write_bytes(b'')
    (out / 'bioshock_loading.c').write_bytes((ROOT / 'android/host/bioshock_loading.c').read_bytes())
    (out / 'test.c').write_bytes((ROOT / 'tests/test_bs2_content_idle.c').read_bytes())
    prefix = ['wsl', '--cd', args.wsl_root, '-e'] if args.wsl_root else []
    executable = './' + (rel / 'test').as_posix()
    subprocess.run(prefix + ['gcc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O2',
                             (rel / 'test.c').as_posix(), '-o', executable], cwd=ROOT, check=True)
    subprocess.run(prefix + [executable], cwd=ROOT, check=True)
    subprocess.run(prefix + [executable, 'off'], cwd=ROOT, check=True)
    # The exact match is also enforced by the native build on the lifted body.
    source = (ROOT / 'build/android/seamsrc/bioshock2/functions_0156.c').read_text()
    assert source.count('void_bs2_content_idle(esi);') == 3
    assert 'if (CMP_NE(_flag_a, _flag_b)) {\n        extern void void_bs2_content_idle(uint32_t);' in source
    print('BS2 idle adapter and exact emitted branch: PASS (on/off/EINTR/guest state)')

if __name__ == '__main__':
    main()
