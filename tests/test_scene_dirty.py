"""BIOSHOCK_SCENE_DIRTY (android/render10/r10_scene_dirty.c) on a small software renderer (test_scene_dirty.c): random pictures; after
every whole copy the game asks for, the copy must equal the scene in every pixel; mode 2 must report nothing, mode 3 (rectangles
made too small) must report differences; 5, 6, 7: the same with waving water; 9, 10, 11, 13, 14, 15: also with particles, fog planes,
dynamic vertices and boxes that reach behind the camera.  Also: r10_rigid_vs.h is what the game's shader caches give.

Builds for the PC: --cc clang (default) or --cc "<zig.exe> cc"."""
import argparse, os, shlex, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--cc', default='clang')
p.add_argument('--seeds', type=int, default=8)
p.add_argument('--pictures', type=int, default=3000)
p.add_argument('--no-table', action='store_true', help='skip the comparison with the shader caches')
a = p.parse_args()
with tempfile.TemporaryDirectory() as d:
    exe = Path(d) / ('test.exe' if os.name == 'nt' else 'test')
    cc = [x.strip('"') for x in shlex.split(a.cc, posix=os.name != 'nt')]
    subprocess.run([*cc, '-std=gnu11', '-O2', '-w', '-fno-strict-aliasing', '-fwrapv', '-fno-sanitize=all', '-I' + str(ROOT / 'tests/scene_dirty'),
                    '-I' + str(ROOT / 'android/render10'), '-o', str(exe), str(ROOT / 'tests/test_scene_dirty.c'), '-lm'], check=True)
    def one(job):
        r = subprocess.run([str(exe), str(job[1]), str(job[0]), str(a.pictures)], capture_output=True, text=True)
        return r.returncode, r.stdout.strip()
    with ThreadPoolExecutor(min(4, os.cpu_count() or 1)) as pool:
        results = list(pool.map(one, [(s, m) for s in range(1, a.seeds + 1) for m in (0, 1, 2, 3, 5, 6, 7, 9, 10, 11, 13, 14, 15)]))
print('\n'.join(t for _, t in results))
bad = [c for c, _ in results if c]
if not a.no_table:
    bad += [1] * (subprocess.run([sys.executable, '-X', 'utf8', '-B', str(ROOT / 'tools/build_rigid_vs.py'), '--check']).returncode != 0)
print('FAIL' if bad else 'PASS')
sys.exit(bool(bad))
