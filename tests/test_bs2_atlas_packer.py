"""The native search of the font atlas packer against the lifted packer 10DA49A0 (seam 10DA49A7 of tools/build_android.py applied).

    python tests/test_bs2_atlas_packer.py [--generated generated] [--seeds 3] [--rounds 40] [--start 10]

Needs zig (Windows). generated/ is only read. Two builds: guest registers in globals, and in locals as in the APK (RECOMP_LOCAL_REGS)."""
import argparse, os, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MMAN = '''#include <windows.h>
#define PROT_READ 1
#define PROT_WRITE 2
#define MAP_PRIVATE 1
#define MAP_ANONYMOUS 2
#define MAP_NORESERVE 4
#define MAP_FIXED 8
static void *mmap(void *at, size_t n, int a, int b, int c, int d) { return VirtualAlloc(at, n, MEM_RESERVE, PAGE_READWRITE); }
'''


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--generated', type=Path, default=ROOT / 'generated')
    p.add_argument('--out', type=Path, default=ROOT / 'out/atlas_packer')
    p.add_argument('--seeds', type=int, default=3)
    p.add_argument('--rounds', type=int, default=40)
    p.add_argument('--start', type=int, default=10, help='movies of the made-up start (timing)')
    a = p.parse_args()
    (a.out / 'sys').mkdir(parents=True, exist_ok=True)
    (a.out / 'sys/mman.h').write_text(MMAN)
    types = (ROOT / 'android/runtime/recomp_types.h').read_text(encoding='utf8')
    (a.out / 'recomp_types.h').write_text(types.replace(' || !defined(__aarch64__)', ''), encoding='utf8', newline='')
    subprocess.run([sys.executable, str(ROOT / 'tests/bs2_lifted.py'), '--generated', str(a.generated), '--out', str(a.out), '--roots', '10DA49A0,10DA4730',
                    '--stubs', '10925BD0', '--seamed', '10DA49A0'], check=True)
    sys.path.insert(0, str(ROOT / 'tools'))
    import build_android
    text = ''.join(f.read_text(errors='replace') for f in sorted((a.generated / 'bioshock2').glob('functions_*.c')))
    for seam in build_android.SEAMS:
        if seam[0] in (0x10DA49A7, 0x10DA54D5):
            assert text.count(seam[1]) == 1 and text.count('/* 0x%08X:' % seam[0]) == 1, 'seam %08X' % seam[0]
            print('seam %08X: one place in generated/' % seam[0])
    env = dict(os.environ)
    env.setdefault('ZIG_LOCAL_CACHE_DIR', str(a.out / 'zig-local'))
    base = ['zig', 'cc', '-target', 'x86_64-windows-gnu', '-O2', '-UNDEBUG', '-w', '-fno-strict-aliasing', '-fwrapv', '-fno-sanitize=all', '-DRECOMP_X87_WINDOW', '-DRECOMP_CALL_DIAG',
            '-I' + str(a.out), '-I' + str(ROOT / 'android/runtime'), '-I' + str(ROOT / 'android/host'), '-I' + str(ROOT / 'tests')]
    programs = []
    for name, flags in (('globals', []), ('locals', ['-DRECOMP_LOCAL_REGS'])):
        objects = []
        for source, extra in (('bs2_lifted.c', flags), ('test_bs2_atlas_packer.c', [])):
            objects.append(str(a.out / (name + '_' + source + '.o')))
            subprocess.run(base + extra + ['-std=gnu11', '-c', str(ROOT / 'tests' / source), '-o', objects[-1]], check=True, env=env)
        programs.append((name, a.out / (name + '.exe')))
        subprocess.run(base + objects + ['-o', str(programs[-1][1])], check=True, env=env)
    jobs = [(name, exe, seed) for name, exe in programs for seed in range(1, a.seeds + 1)]

    def run(job):
        name, exe, seed = job
        r = subprocess.run([str(exe), str(seed), str(a.rounds)], capture_output=True, text=True, timeout=300)
        return job, r.returncode, r.stdout, r.stderr
    failed = 0
    with ThreadPoolExecutor(4) as pool:
        for (name, _, seed), code, out, err in pool.map(run, jobs):
            print('--- %s, seed %d: %s' % (name, seed, 'ok' if not code else 'FAILED %d' % code))
            print(out if seed == 1 or code else out.splitlines()[-1])
            print(err, end='')
            failed += code != 0
    if not failed and a.start:
        r = subprocess.run([str(programs[1][1]), '1', '1', str(a.start)], capture_output=True, text=True)
        print('\n'.join(r.stdout.splitlines()[-3:]) + r.stderr)
        failed += r.returncode != 0
    print('%d of %d runs failed' % (failed, len(jobs)))
    return failed != 0


if __name__ == '__main__':
    sys.exit(main())
