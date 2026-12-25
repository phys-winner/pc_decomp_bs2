"""WSL gcc -O2 benchmark of actual generated routines and native adapters.

Run under tools/build_lock.py. --before is a saved android/host directory.
Only the scratch runtime header's ARM-only build guard and guest base change.
The generated function bodies and runtime flag/register macros stay intact.
"""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import pefile

ROOT = Path(__file__).resolve().parents[1]
NAMES = ['10014FB0', '10014A20', '100144D0', '10C71150']


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--wsl-root')
    parser.add_argument('--before', default='work/gen11/hotpath/before')
    args = parser.parse_args()
    out = ROOT / 'work/gen11/hotpath/bench'
    out.mkdir(parents=True, exist_ok=True)
    header = (ROOT / 'android/runtime/recomp_types.h').read_text()
    header = header.replace('#error "This header is the ARM64 runtime model; x86 builds use native/recomp_types.h"', '')
    header = header.replace('#define VOID_GUEST_BASE 0x2000000000ull',
                            'extern uint8_t guest[];\n#define VOID_GUEST_BASE ((uintptr_t)guest)')
    (out / 'recomp_types.h').write_bytes(header.encode())
    shutil.copyfile(ROOT / 'android/runtime/bs2_config.h', out / 'bs2_config.h')
    shutil.copyfile(ROOT / 'android/runtime/instruction_math.h', out / 'instruction_math.h')
    host = '''#include "recomp_types.h"
typedef void (*void_fn)(void);
#define ARG(i) MEM32(g_esp + 4u + 4u * (i))
int void_vm_readable(uint32_t, uint32_t);
int void_vm_writable(uint32_t, uint32_t);
uint64_t void_perf_now_ns(void);
void void_log(const char *, ...);
void void_dispatch_add(uint32_t, void_fn);
'''
    (out / 'host.h').write_bytes(host.encode())
    bodies = []
    for source in ['generated/msvcr80/functions_0005.c', 'generated/bioshock2/functions_0204.c']:
        text = (ROOT / source).read_text()
        for name in NAMES:
            match = re.search(r'void sub_' + name + r'\(void\) \{.*?(?=\nvoid |\Z)', text, re.S)
            if match:
                bodies.append(match.group())
    assert len(bodies) == len(NAMES)
    dependencies = sorted(set(re.findall(r'sub_[0-9A-F]+', '\n'.join(bodies))) -
                          {'sub_' + n for n in NAMES})
    prototypes = '\n'.join('void ' + n + '(void);' for n in dependencies)
    stubs = '\n'.join('void ' + n + '(void) { abort(); }' for n in dependencies)
    lifted = '#define RECOMP_GENERATED_CODE\n#include "host.h"\n' + prototypes + '\n' + '\n'.join(bodies) + '\n' + stubs
    (out / 'lifted.c').write_bytes(lifted.encode())
    image = pefile.PE(str(ROOT / 'generated/input/msvcr80.dll'))
    (out / 'msvcr80.bin').write_bytes(image.get_memory_mapped_image())
    shutil.copyfile(ROOT / 'tests/bench_bs2_native_ports.c', out / 'bench.c')
    prefix = ['wsl', '--cd', args.wsl_root, '-e'] if args.wsl_root else []
    rel = out.relative_to(ROOT).as_posix()
    for label, source in [('before', ROOT / args.before), ('after', ROOT / 'android/host')]:
        for name in ['bioshock_checksums.c', 'bioshock_native_ports.h', 'crt_native.c']:
            shutil.copyfile(source / name, out / name)
        (out / 'ports.c').write_bytes(b'''#include "bioshock_checksums.c"
#include "crt_native.c"
int bench_statistics_changed(void)
{
    for (unsigned id = 0; id < BS2_PORT_TOTAL; ++id)
        if (ports_stats[id].calls || ports_stats[id].mismatches || ports_stats[id].last_log) return 1;
    return 0;
}
''')
        command = ['gcc', '-std=c11', '-D_POSIX_C_SOURCE=200809L', '-DRECOMP_LOCAL_REGS',
                   '-O2', '-fno-strict-aliasing', '-Wno-unused-label',
                   rel + '/bench.c', rel + '/ports.c', rel + '/lifted.c', '-lz', '-lm',
                   '-o', rel + '/bench']
        if label == 'after':
            command.insert(1, '-DBENCH_EXPECT_FAST')
        subprocess.run(prefix + command, cwd=ROOT, check=True)
        print(label, flush=True)
        subprocess.run(prefix + ['./' + rel + '/bench', rel + '/msvcr80.bin'], cwd=ROOT, check=True)


if __name__ == '__main__':
    main()
