"""BIOSHOCK_DEPTH_UNREAD (android/render10/r10_vulkan.c): depth copies that nothing reads before the next one overwrites them. The real
functions are cut out of r10_vulkan.c and run against a small model of a GPU (test_depth_unread.c). Modes 0, 1, 2: every read sees what
the game asked for; mode 3 (control) must show wrong reads. --mistakes: known mistakes put into the functions must be found.

Builds for the PC: --cc clang (default) or --cc "<zig.exe> cc"; --sysroot: the NDK's sysroot/usr/include (its vulkan and vk_video are used)."""
import argparse, os, re, shlex, shutil, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CUT = ['typedef struct vk_frame \\{', 'static vk_frame frames', '#define DEPTH_COPIES', 'static struct \\{\\n    VkCommandBuffer prefix',
       'static uint32_t depth_copy_count;', 'static struct \\{ uint32_t copies, tried', 'static int depth_unread\\(void\\)', 'static void keep_depth_copy\\(',
       'static VkCommandBuffer new_cb\\(', 'typedef struct vk_image \\{', 'typedef struct vk_buffer \\{', 'static vk_image \\*img\\(', 'static vk_buffer \\*buf\\(',
       'static VkAccessFlags layout_access\\(', 'static uint32_t image_epoch;', 'static void transition\\(', 'static VkImageLayout read_layout\\(', '#define SUBMIT_BUFFERS',
       'static uint32_t finish_commands\\(', 'typedef struct staging_read', 'static staging_read reads', 'static void depth_copy_spoil\\(', 'static VkCommandBuffer depth_copy_commands\\(',
       'static void vk_copy_inner\\([^;{]*\\)\\n\\{', 'typedef struct vk_binding', 'static void prepare_srv\\(', 'static void depth_copy_watch\\(']
MISTAKES = [   # name, old, new
    ('a read does not keep the copy', '    keep_depth_copy(im->image);\n    pending_flush_resource(v->res);', '    pending_flush_resource(v->res);'),
    ('a layout change does not keep the copy', '    keep_depth_copy(im->image);\n    if (im->lazy', '    if (im->lazy'),
    ('any copy leaves out the one before', 'if (depth_copy[i].dst != dst->image) continue;', ''),
    ('a partial copy counts as whole', '!box && !dst_sub && !src_sub && !x && !y && !z && w == id->width && h == id->height &&', ''),
    ('the copy runs before the commands in front of it', 'list[n++] = depth_copy[i].prefix;\n        if (depth_copy[i].copy) list[n++] = depth_copy[i].copy;',
     'if (depth_copy[i].copy) list[n++] = depth_copy[i].copy;\n        list[n++] = depth_copy[i].prefix;'),
    ('slots survive the submission', '    depth_copy_count = 0;\n', ''),
    ('a target without contents is accepted', ' ||\n        dst->layout != read_layout(dst))', ')'),
    ('the fill leaves the wrong layout', 'b.newLayout = b.oldLayout;', 'b.newLayout = VK_IMAGE_LAYOUT_GENERAL;'),
    ('the copy itself is lost', 'if (depth_copy[i].copy) list[n++] = depth_copy[i].copy;', ''),
    ('the used copy is waiting again', 'if (depth_copy[i].dst == image) depth_copy[i].dst = VK_NULL_HANDLE;', ';'),
    ('the open buffer is submitted open', '    vkEndCommandBuffer(cmd);\n    VkCommandBuffer own', '    VkCommandBuffer own'),
]

def cut(text, patterns=CUT):
    out = []
    for pattern in patterns:
        m = [x for x in re.finditer('^(?:' + pattern + ')', text, re.M) if not re.match(r'(?:static |void )[^\n{=]*\([^\n{]*\);', text[x.start():])]   # not a prototype
        if len(m) != 1: raise SystemExit(f'{pattern}: {len(m)} places')
        at = m[0].start(); line = text.index('\n', at)
        if text[at] == '#': out.append(text[at:line + 1]); continue
        brace = text.find('{', at); semicolon = text.find(';', at)
        if brace < 0 or 0 <= semicolon < brace: out.append(text[at:text.index('\n', semicolon) + 1]); continue
        depth, i = 0, brace
        while True:
            depth += {'{': 1, '}': -1}.get(text[i], 0); i += 1
            if not depth: break
        out.append(text[at:text.index('\n', i) + 1])
    return '\n'.join(out)

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--cc', default='clang'); p.add_argument('--sysroot', type=Path, required=True)
    p.add_argument('--seeds', type=int, default=8); p.add_argument('--pictures', type=int, default=4000); p.add_argument('--mistakes', action='store_true')
    a = p.parse_args()
    cc = [x.strip('"') for x in shlex.split(a.cc, posix=os.name != 'nt')]
    source = (ROOT / 'android/render10/r10_vulkan.c').read_text(encoding='utf-8').replace('\r\n', '\n')
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        for name in ('vulkan', 'vk_video'): shutil.copytree(a.sysroot / name, d / name)
        def build(name, text):
            (d / name).mkdir(); (d / name / 'cut.inc').write_text(text, encoding='utf-8')
            exe = d / name / ('test.exe' if os.name == 'nt' else 'test')
            subprocess.run([*cc, '-std=gnu11', '-O2', '-w', '-fno-strict-aliasing', '-fwrapv', '-fno-sanitize=all', '-I' + str(d / name), '-I' + str(d), '-I' + str(ROOT / 'tests/scene_dirty'),
                            '-I' + str(ROOT / 'android/render10'), '-I' + str(ROOT / 'android/runtime'), '-o', str(exe), str(ROOT / 'tests/test_depth_unread.c')], check=True)
            return exe
        def run(job):
            r = subprocess.run([str(job[0]), str(job[1]), str(job[2]), str(a.pictures)], capture_output=True, text=True)
            return r.returncode, r.stdout.strip()
        text = cut(source)
        with ThreadPoolExecutor(min(4, os.cpu_count() or 1)) as pool:
            exe = build('real', text)
            results = list(pool.map(run, [(exe, m, s) for s in range(1, a.seeds + 1) for m in (0, 1, 2, 3)]))
            print('\n'.join(t for _, t in results))
            bad = sum(c != 0 for c, _ in results)
            if a.mistakes:
                def try_one(k):
                    name, old, new = MISTAKES[k]
                    if old not in text: return name, None
                    exe = build(f'm{k}', text.replace(old, new))
                    return name, sum(run((exe, m, s))[0] != 0 for s in (1, 2) for m in (1, 2))
                for name, found in pool.map(try_one, range(len(MISTAKES))): print(f'mistake "{name}": ' + ('text not found' if found is None else f'found in {found} of 4 runs' if found else 'NOT FOUND')); bad += not found
    print('PASS' if not bad else f'{bad} FAILED')
    sys.exit(bool(bad))

if __name__ == '__main__': main()
