"""BIOSHOCK_WINDOW_BUFFER (android/render10/r10_vulkan.c): window buffers of the size of the game's picture. The real swap chain functions
and the placement of the present pass are cut out and run against a model of an Android window (test_window_buffer.c): five platforms (good,
two that tell the buffers' size as the window's, one that refuses small buffers, one whose small swap chain is always out of date).
--mistakes: known mistakes must be found. Options as in test_depth_unread.py."""
import argparse, os, shlex, shutil, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_depth_unread import cut

ROOT = Path(__file__).resolve().parents[1]
CUT = ['static uint32_t picture_w, picture_h;', 'static struct \\{\\n    uint32_t picture_w', 'static int window_buffer_wanted\\(', 'static int window_buffer_stale\\(', 'static void window_buffer_refuse\\(',
       'static VkExtent2D window_buffer_extent\\(', 'static void destroy_swapchain\\(', 'static void destroy_surface\\(', 'static VkResult create_swapchain_images\\(',
       'static int create_swapchain\\(', 'static int follow_window\\(']
MISTAKES = [
    ('the buffers are not turned', '        extent.width = extent.height;\n        extent.height = w;', ''),
    ('a picture of another shape is accepted', 'x || y || (uint32_t)fw != w || (uint32_t)fh != h || ', ''),
    ('a changed resolution is not noticed', ' || (wanted && (picture_w != window_buffer.picture_w || picture_h != window_buffer.picture_h))', ''),
    ('the size of the surface is not checked', '(now.currentExtent.width != caps.currentExtent.width || now.currentExtent.height != caps.currentExtent.height)', '0'),
    ('the size of the window is not checked', 'ANativeWindow_getWidth(swap_window) != native_w || ANativeWindow_getHeight(swap_window) != native_h', '0'),
    ('no second try after a refusal', 'if (r != VK_SUCCESS) why = "no swap chain of that size";\n        else if', 'if'),
    ('no way back to the size of the window', 'window_buffer.window = window_size;', ';'),
    ('single faults add up', ' || window_buffer.presents > 3', ''),
    ('out of date for ever', '++window_buffer.broken == 3', '0'),
    ('larger than the platform allows', ' || picture_w > most || picture_h > most', ''),
    ('switched off is not asked', 'if (!window_buffer.asked || !picture_w', 'if (!picture_w'),
]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--cc', default='clang'); p.add_argument('--sysroot', type=Path, required=True)
p.add_argument('--seeds', type=int, default=6); p.add_argument('--steps', type=int, default=20000); p.add_argument('--mistakes', action='store_true')
a = p.parse_args()
cc = [x.strip('"') for x in shlex.split(a.cc, posix=os.name != 'nt')]
source = (ROOT / 'android/render10/r10_vulkan.c').read_text(encoding='utf-8').replace('\r\n', '\n')
start, end = '        int rotated = swap_transform == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR', '        pc[4] = sx; pc[5] = sy; pc[6] = ox; pc[7] = oy;\n'
assert source.count(start) == 1 and source.count(end) == 1
body = source[source.index(start):source.index(end) + len(end)].replace('        float pc[8];\n', '').replace('swap_h', 'to_h').replace('swap_w', 'to_w').replace('bb->desc.width', 'from_w').replace('bb->desc.height', 'from_h')
# The upscaler of the whole picture and its descriptor stand between the size and the matrix: not a part of the placement.
up, down = '        VkImageView whole_picture = whole_upscale(', '        present_set = set;\n'
assert body.count(up) == 1 and body.count(down) == 1
body = body[:body.index(up)] + body[body.index(down) + len(down):]
fit = (ROOT / 'android/render10/r10_present.c').read_text(encoding='utf-8').replace('\r\n', '\n')
text = cut(fit, ['void r10_fit\\(']) + cut(source, CUT) + '\nstatic void placement(uint32_t from_w, uint32_t from_h, uint32_t to_w, uint32_t to_h, float pc[8])\n{\n' + body + '}\n'
with tempfile.TemporaryDirectory() as d:
    d = Path(d)
    for name in ('vulkan', 'vk_video'): shutil.copytree(a.sysroot / name, d / name)
    def build(name, code):
        (d / name).mkdir(); (d / name / 'cut.inc').write_text(code, encoding='utf-8')
        exe = d / name / ('test.exe' if os.name == 'nt' else 'test')
        subprocess.run([*cc, '-std=gnu11', '-O2', '-w', '-fno-strict-aliasing', '-fwrapv', '-fno-sanitize=all', '-I' + str(d / name), '-I' + str(d), '-I' + str(ROOT / 'tests/scene_dirty'),
                        '-I' + str(ROOT / 'android/render10'), '-o', str(exe), str(ROOT / 'tests/test_window_buffer.c'), '-lm'], check=True)
        return exe
    def run(job):
        r = subprocess.run([str(x) for x in job], capture_output=True, text=True)
        return r.returncode, r.stdout.strip()
    with ThreadPoolExecutor(min(4, os.cpu_count() or 1)) as pool:
        exe = build('real', text)
        results = list(pool.map(run, [(exe, m, f, s, a.steps) for m in (0, 1, 2) for f in range(5) for s in range(1, a.seeds + 1)]))
        print('\n'.join(t for _, t in results))
        bad = sum(c != 0 for c, _ in results)
        def try_one(k):
            name, old, new = MISTAKES[k]
            if text.count(old) != 1: return name, None
            exe = build(f'm{k}', text.replace(old, new))
            return name, sum(run((exe, m, f, 1, a.steps))[0] != 0 for m in (0, 1) for f in range(5))
        for name, found in pool.map(try_one, range(len(MISTAKES) if a.mistakes else 0)):
            print(f'mistake "{name}": ' + ('text not found' if found is None else f'found in {found} of 10 runs' if found else 'NOT FOUND')); bad += not found
print('PASS' if not bad else f'{bad} FAILED')
sys.exit(bool(bad))
