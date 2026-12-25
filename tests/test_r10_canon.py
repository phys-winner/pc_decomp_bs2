"""One form for pipeline states that draw the same (r10_canon.h): builds tests/test_r10_canon.c for this PC with zig cc (--cc for
another compiler) and runs it. The descriptions come out of r10.h, which itself needs the Android build."""
import argparse, os, re, shlex, subprocess, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--cc', default='zig cc')
    a = p.parse_args()
    out = ROOT / 'build/tests'
    out.mkdir(parents=True, exist_ok=True)
    text = (ROOT / 'android/render10/r10.h').read_text(encoding='utf-8')
    parts = [m.group(0) for n in ('blend_desc', 'stencil_op_desc', 'depth_desc', 'raster_desc', 'element')
             for m in [re.search(r'typedef struct r10_%s \{.*?\} r10_%s;' % (n, n), text, re.S)]]
    parts.append(re.search(r'#define R10_VB_SLOTS \d+', text).group(0))
    names = ('D3D10_BLEND_ONE', 'D3D10_BLEND_ZERO', 'D3D10_BLEND_OP_ADD', 'D3D10_COMPARISON_LESS', 'D3D10_COMPARISON_ALWAYS')
    enums = [e for e in re.findall(r'enum[^{;]*\{.*?\}[^;]*;', text, re.S) if any(re.search(r'\b%s\b' % n, e) for n in names)]
    (out / 'r10_canon_types.h').write_bytes('\n'.join(enums + parts).encode() + b'\n')
    exe = out / ('test_r10_canon.exe' if os.name == 'nt' else 'test_r10_canon')
    subprocess.run([*shlex.split(a.cc), '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-DR10_H', '-I' + str(ROOT / 'android/render10'),
                    '-I' + str(out), str(ROOT / 'tests/test_r10_canon.c'), '-o', str(exe)], check=True)
    code = subprocess.run([str(exe)], timeout=300).returncode
    print('r10 canon: ' + ('ok' if not code else f'FAILED at line {code} of tests/test_r10_canon.c'))
    return bool(code)


if __name__ == '__main__':
    sys.exit(main())
