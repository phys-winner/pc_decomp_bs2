"""Draw order of flat translucent sheets (android/host/bioshock_sheet_sort.c) inside a copy of the engine's own sort, random scenes: what
touches a sheet on the camera's side comes after it, what lies under it before it, a scene that is right already stays as it is.
The game's own order and the engine's plane mode must show the fault (else the test proves nothing).
Builds for the PC: --cc clang (default) or --cc "<zig.exe> cc"."""
import argparse, os, shlex, subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--cc', default='clang')
p.add_argument('--rounds', type=int, default=20000)
a = p.parse_args()
with tempfile.TemporaryDirectory() as d:
    d = Path(d)
    (d / 'host.h').write_text('#include <stdint.h>\nextern uint8_t test_memory[];\nvoid void_log(const char *f, ...);\n'
                              '#define MEM8(a) (test_memory[a])\n#define MEM32(a) (*(uint32_t *)(test_memory + (a)))\n#define MEMF(a) (*(float *)(test_memory + (a)))\n')
    c = (ROOT / 'tests/test_bs2_sheet_order.c').read_text().replace('../android/host/bioshock_sheet_sort.c', 'sheet_sort.c')
    (d / 'test.c').write_text(c)
    (d / 'sheet_sort.c').write_text((ROOT / 'android/host/bioshock_sheet_sort.c').read_text())
    exe = d / ('test.exe' if os.name == 'nt' else 'test')
    cc = [x.strip('"') for x in shlex.split(a.cc, posix=os.name != 'nt')]
    subprocess.run([*cc, '-std=gnu11', '-O2', '-w', '-fno-strict-aliasing', '-fno-sanitize=all', '-I' + str(d), '-o', str(exe), str(d / 'test.c'), '-lm'], check=True)
    r = subprocess.run([str(exe), str(a.rounds)], capture_output=True, text=True)
print(r.stdout.strip())
sys.exit(r.returncode)
