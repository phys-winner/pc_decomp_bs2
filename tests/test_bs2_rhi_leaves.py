"""Native leaves of the engine's renderer against the untouched lifted functions (registers, flags, XMM, memory, device).

    python tests/test_bs2_rhi_leaves.py --generated generated --sysroot <NDK sysroot/usr/include> --launcher <launcher>/native --wsl

Needs clang and qemu-aarch64 (Linux, or WSL on Windows: --wsl; then --out must lie on a drive that WSL mounts)."""
import argparse, os, shutil, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SEAMED = {'test_bs2_skin_async.c': '10C4E9D0', 'test_bs2_stream_rank.c': '10B91310,10B94410'}      # functions that the test also wants with their seams
COPIES = {'test_bs2_offlock_mix.c': 'mix'}       # trees of tools/offlock_sources.py that the test runs beside the lifted original
# source: (lifted roots, functions that a taken case never reaches)
TESTS = {
    'test_bs2_offlock_mix.c': (
        '10F98760,10FCD576,10FE5803,10FD73C8,10F9C397,10F9D4AA,10F9DB0A,10F9DFCF,10F9EA61,10FA1A1D,10FA2B27,10FA2FD2,10FA3618,10FA4455,10FA4D1E,10FA5905,'
        '10FA6BBC,10FA7CC5,10FA89EC,10FA96D7,10FAAFE6,10FAB498,10FE104E,10FAC34D,10FAC36E,10FAC38F,10F9524C,10F95298,10F61C63', '10F57202,10F5743A'),
    'test_bs2_octree.c': ('10C56860', '10925BD0'),
    'test_bs2_reverb.c': ('10FE8EAA', '10FA6F7C,10FED2C8'),
    'test_bs2_stream_rank.c': ('10B91310,10B94410,10B90910,1003CF00', '10925BD0,1000434C,10008A70'),
    'test_bs2_rhi_leaves.c': (
        '10C85D90,10C839E0,10C84C40,10CCE0B0,10D11AA0,112A4640,112A45E0,1129E760,1129E780,1129EDB0,10C83A80,10C83A90',
        '10CECDE0,10911630,10CCC200,10CCD260,1111903D,1129E050,112A3680'),
    'test_bs2_rhi_state.c': (
        '10CC3A60,10CCE4B0,112A4700,112A44B0,112A4750,112A47B0,112A46A0,112A46D0,112A75D0,112A4280,112A42B0,1129E960,1129E8E0,1129E860,1129E7E0,'
        '1129E980,1129E900,1129E880,1129E800,1129E9E0,1129EA00,1129EAE0,1129EA60,10C91DF0,10C855C0,10C85580,112A6970,11118F50',
        '10CECDE0,10CECD60,10925BD0,112A3680,109116F0,10CCC0F0,10CCD4F0,10911690,10CCBFD0,10CCD400,109117B0,10CCC060,10CCD330,10911750,'
        '10CCC170,10CCD5A0,1129E110,1129E1E0,1129E2C0,112A7530,112A8CD0,113028F7'),
    'test_bs2_rhi_streams.c': (
        '10955CB0,10959D40,10959DB0,10959D50,10959D90,1095A170,1095A1E0,1095A180,1095A1C0,1095B310,1095B360,1095B320,1095B340,'
        '1095B730,1095B770,1095B740,1095B760,109E8C40,109E6DF0,109E6DE0,109E6E00,109538C0,109F7BE0,109F7BF0,109EC620,109F7C00,'
        '109F7BD0,10A72970,10A734C0,10A72980,10A7A840,10A7B770,10A7A850,10A83870,10A85800,10A83880,10A88BB0,10A88FB0,10A88BC0,'
        '10A8E680,10A8ED00,10A8E690,10A8E740,10A8ED70,10A8E750,10A8E820,10A8EDE0,10A8E830,10C06460,10C06480,10C06470,10C06490,'
        '10C097B0,10C09500,10C097A0,10C09510,10C09840,10C095B0,10C09830,10C095C0,10C09850,10C09B10,10C09AF0,10C09B00,10C09B30,'
        '10C09B20,10C15230,10C15270,10C15240,10C15330,10C15370,10C15340,10C47390,10C47370,10C47380,10C473A0,10C47670,10C47640,'
        '10C47650,10C47680,109538B0,1095AAF0,1095AB00,1095E800,1095AB30,1095E820,10B2E730,10B2E760,10B2E990,10B2E740,10B2E9B0,'
        '10A3D550,10C90000,10C970D0,10C90A90,10C90B80,10C98510,10C91300,10C90C90,10C95590,'
        '10CD1D80,10CE70B0,10C90300,10CD4560,112A4460,112A4640,112A45E0,112A42B0,112A43E0,1129AD90,112A4420,112A4260,1129ED90,1129EC80,1129EBF0,1129EAE0,'
        '1129EA60,1129E9E0,1129E760,1129EDB0,1129ECB0,1129EC20,1129EB10,1129EA80,1129EA00,1129E780,10C83A80,10C83A90,11118F50',
        '10CECDE0,10911630,10CCC200,10CCD260,1111903D,1129E050,112A3680,10925BD0,10CC3B60,10C8A0D0,10CC84E0,10CC70C0,10C814F0,'
        '112B07B0,112B0610,109124B0,10CECD60,10CCE190'),
    'test_bs2_skin_async.c': ('10C4E9D0,10C6AE20,10C6A6F0,10C6A9E0,11118F50', '10925BD0,10D0D6B0'),
}


def copies(source, generated, folder):
    """The private copies of a tree, written into folder: (extra sources, extra include folders)."""
    if source not in COPIES:
        return [], []
    sys.path.insert(0, str(ROOT / 'tools'))
    import offlock_sources
    offlock_sources.TREES = {k: v for k, v in offlock_sources.TREES.items() if k == COPIES[source]}
    module = Path(generated) / offlock_sources.TREES[COPIES[source]][0]
    made = offlock_sources.build(Path(generated), sorted(module.glob('functions_*.c')), {}, folder)
    return [path for path, _ in made] + [ROOT / 'android/host/bioshock_offlock_dsp.c'], [Path(generated), module]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--generated', type=Path, default=ROOT / 'generated')
    p.add_argument('--sysroot', type=Path, required=True, help="the NDK's sysroot/usr/include, or a folder with its vulkan, vk_video, GLES2, GLES3 and KHR")
    p.add_argument('--launcher', type=Path, required=True, help='<launcher>/native')
    p.add_argument('--out', type=Path, default=ROOT / 'build/tests/rhi-leaves')
    p.add_argument('--wsl', action='store_true')
    p.add_argument('--seeds', type=int, default=4)
    p.add_argument('--rounds', type=int, default=4000)
    p.add_argument('--only', default='', help='part of a test name')
    a = p.parse_args()

    def path(x):
        x = Path(x).resolve()
        return f'/mnt/{x.drive[0].lower()}{x.as_posix()[2:]}' if a.wsl else x.as_posix()

    pre = ['wsl', '-e'] if a.wsl else []
    api = a.out / 'api'
    if not (api / 'vulkan').exists():
        for name in ('vulkan', 'vk_video', 'GLES2', 'GLES3', 'KHR'):
            shutil.copytree(a.sysroot / name, api / name, dirs_exist_ok=True)
    jobs = []
    for source, (roots, stubs) in TESTS.items():
        if a.only not in source:
            continue
        folder = a.out / source[:-2]
        subprocess.run([sys.executable, '-X', 'utf8', str(ROOT / 'tests/bs2_lifted.py'), '--generated', str(a.generated), '--out', str(folder),
                        '--roots', roots, '--stubs', stubs, '--check-seams', '--seamed', SEAMED.get(source, '')], check=True)
        more, more_include = copies(source, a.generated, folder)
        include = [folder, ROOT / 'tests/r10_mock', api, a.launcher, ROOT / 'android/render10', ROOT / 'android/host', ROOT / 'android/runtime', ROOT / 'tests', *more_include]
        subprocess.run([*pre, 'clang', '--target=aarch64-linux-gnu', '-std=gnu11', '-O1', '-g', '-w', '-fno-strict-aliasing', '-fwrapv', '-ffp-contract=off',
                        '-DRECOMP_X87_WINDOW', '-DRECOMP_CALL_DIAG', *['-I' + path(i) for i in include], '-o', path(folder / 'test'),
                        path(ROOT / 'tests' / source), path(ROOT / 'tests/bs2_lifted.c'), *[path(m) for m in more], '-static', '-Wl,--unresolved-symbols=ignore-in-object-files',
                        '-lpthread', '-ldl', '-lm'], check=True)
        jobs += [(source, path(folder / 'test'), s) for s in range(1, a.seeds + 1)]

    def one(job):
        source, binary, seed = job
        r = subprocess.run([*pre, 'qemu-aarch64', binary, str(a.rounds), str(seed)], capture_output=True, text=True)
        return r.returncode, f'{source} seed {seed}: ' + (r.stdout.strip() if not r.returncode else f'exit {r.returncode}\n{r.stdout[-600:]}{r.stderr[-1500:]}')

    with ThreadPoolExecutor(min(4, os.cpu_count() or 1)) as pool:
        done = list(pool.map(one, jobs))
    print('\n'.join(text for _, text in done))
    return any(code for code, _ in done)


if __name__ == '__main__':
    sys.exit(main())
