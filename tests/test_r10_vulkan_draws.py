"""Random frames through android/render10/r10_vulkan.c and a mock Vulkan driver (test_r10_vulkan_draws.c): with
BIOSHOCK_R10_DRAW_CACHE and BIOSHOCK_R10_CONSTANTS 0, 1 and 2 the GPU must see the same commands, resources and constants.

Needs clang and qemu-aarch64 (Linux, or WSL on Windows: --wsl), the NDK's Vulkan and OpenGL ES headers, the launcher's
native folder and build/render10/r10_vk_shaders.h.  Run it under tools/build_lock.py; a seed takes about 15 s."""
import argparse, os, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--sysroot', type=Path, required=True, help="the NDK's sysroot/usr/include, or a folder with its vulkan, vk_video, GLES2, GLES3 and KHR")
    p.add_argument('--launcher', type=Path, required=True, help='<launcher>/native')
    p.add_argument('--shaders', type=Path, default=ROOT / 'build/render10', help='folder of r10_vk_shaders.h')
    p.add_argument('--out', type=Path, default=ROOT / 'build/tests/r10-draws')
    p.add_argument('--wsl', action='store_true')
    p.add_argument('--seeds', type=int, default=6)
    p.add_argument('--frames', type=int, default=100)
    a = p.parse_args()

    def path(x):
        x = Path(x).resolve()
        return f'/mnt/{x.drive[0].lower()}{x.as_posix()[2:]}' if a.wsl else x.as_posix()

    pre = ['wsl', '-e'] if a.wsl else []
    a.out.mkdir(parents=True, exist_ok=True)
    # only the API headers: the rest of the NDK's include folder is another C library
    api = a.out / 'api'
    if not (api / 'vulkan').exists():
        import shutil
        for name in ('vulkan', 'vk_video', 'GLES2', 'GLES3', 'KHR'):
            shutil.copytree(a.sysroot / name, api / name, dirs_exist_ok=True)
    include = [ROOT / 'tests/r10_mock', api, a.shaders, a.launcher, ROOT / 'android/render10', ROOT / 'android/host', ROOT / 'android/runtime', ROOT / 'tests']
    binaries = []
    for name, extra in (('draws', []), ('draws-short', ['-DSET_FRAMES=12u', '-DSET_LIMIT=1500u'])):
        binaries.append(path(a.out / name))
        subprocess.run([*pre, 'clang', '--target=aarch64-linux-gnu', '-std=gnu11', '-O1', '-g', '-w', '-fno-strict-aliasing', '-fwrapv', '-DRECOMP_X87_WINDOW',
                        '-DRECOMP_CALL_DIAG', *extra, *['-I' + path(i) for i in include], '-o', binaries[-1], path(ROOT / 'tests/test_r10_vulkan_draws.c'),
                        path(ROOT / 'android/render10/r10_format.c'), '-static', '-lpthread', '-ldl', '-lm'], check=True)

    def one(job):
        binary, seed, frames, churn, dynamic = job
        outs = []
        for mode in range(4):
            env = [f'BIOSHOCK_R10_DRAW_CACHE={min(mode, 2)}', f'BIOSHOCK_R10_CONSTANTS={(0, 1, 2, 0)[mode]}', f'BIOSHOCK_R10_VK_WORKER={seed & 1}']
            r = subprocess.run([*pre, 'env', *env, 'qemu-aarch64', binary, str(seed), str(frames), str(churn), str(dynamic)], capture_output=True, text=True)
            outs.append(r.stdout)
            if r.returncode:
                return f'seed {seed} churn {churn}: mode {mode} exit {r.returncode}\n{r.stdout[-600:]}{r.stderr[-600:]}'
        return None if outs[0] == outs[1] == outs[2] == outs[3] else f'seed {seed} churn {churn}: the modes differ\n{outs[0][:200]}\n{outs[1][:200]}'

    jobs = [(b, s, a.frames, (1, 0, 6)[s % 3], 65536) for b in binaries for s in range(1, a.seeds + 1)] + [(binaries[0], 99, 60, 1, 4194304)]
    with ThreadPoolExecutor(min(4, os.cpu_count() or 1)) as pool:
        bad = [r for r in pool.map(one, jobs) if r]
    print('\n'.join(bad) if bad else f'{len(jobs)} runs of four modes: the same commands and pictures')
    return bool(bad)


if __name__ == '__main__':
    sys.exit(main())
