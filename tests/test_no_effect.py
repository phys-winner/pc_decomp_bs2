"""BIOSHOCK_NO_EFFECT (android/render10/r10_vulkan.c): draws and colour writes that cannot change anything are left out. The real functions
are cut out of r10_vulkan.c and run against a small model of a GPU (test_no_effect.c); mode 1 must show the game the same bits as mode 0.
--mistakes: known mistakes put into the functions must be found. --shaders: checks the constant pixel shader against the game's caches
(Windows, d3dcompiler_47.dll, needs gamedata/).

Builds for the PC: --cc clang (default) or --cc "<zig.exe> cc"; --sysroot: the NDK's sysroot/usr/include (its vulkan and vk_video are used)."""
import argparse, os, re, shlex, shutil, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tests'))
from test_depth_unread import cut

CUT = ['typedef struct vk_image \\{', 'typedef struct vk_view \\{', 'typedef struct vk_shader \\{', 'static vk_image \\*img\\(', 'typedef struct pass_key \\{', 'static struct \\{\\n    int active;',
       'static r10_view \\*left_pass;', 'static int area_full_next;', 'static unsigned area_restarts;', 'static r10_view \\*left_clear;',
       'static void end_pass\\(', 'static uint8_t attachment_load\\(', 'static pass_key targets_key\\(', 'static uint64_t area_seen;', 'static VkExtent2D render_extent\\(', 'static int begin_pass_area\\([^;{]*\\)\\n\\{', 'static int begin_pass\\(',
       'static void left_clear_now\\(void\\)\\n\\{', 'static void left_clear_settle\\([^;{]*\\)\\n\\{', 'static void pending_clear_flush\\(r10_view \\*v\\)\\n\\{', 'static int is_attachment\\(', 'static int image_in_pass\\(', '#define MAX_PENDING', 'static r10_view \\*pending\\[',
       'static uint32_t pending_count;', 'static void pending_flush_conflicts\\([^;{]*\\)\\n\\{', 'static void prepare_clear\\(', 'static void pending_add\\(', 'static void pending_flush_resource\\(',
       'static void pending_forget\\([^;{]*\\)\\n\\{', 'static void vk_view_destroy\\(', 'typedef struct vk_binding', 'typedef struct vk_pipeline \\{', 'typedef struct vk_program \\{', 'static const r10_blend_desc default_blend',
       'typedef struct pipe_key \\{', 'typedef struct pipe_timing', 'static VkCompareOp vk_compare\\(', 'static VkBlendFactor vk_blend\\(', 'static VkBlendOp vk_blend_op\\(', 'static VkStencilOp vk_stencil_op\\(',
       '#define R10_SHADOW_STENCIL_PS', 'static int no_effect\\(', 'static int colour_unchanged\\(', 'static VkPipeline compile_pipeline\\(', 'static vk_image \\*no_effect_target\\(', 'static int no_effect_drop\\(',
       'static void vk_clear_rtv\\(', 'static void vk_clear_dsv\\(']
MISTAKES = [   # name, old, new
    ('alpha counts as missing everywhere', 'if (f == VK_FORMAT_B10G11R11_UFLOAT_PACK32) mask &= 7;', 'mask &= 7;'),
    ('red forgotten', 'mask &= 7;   /* no alpha */', 'mask &= 6;'),
    ('any shader counts as constant', '{ if (ps != R10_SHADOW_STENCIL_PS) return 0; }', '{ }'),
    ('any float target', 'else if (f != VK_FORMAT_R8G8B8A8_UNORM && f != VK_FORMAT_B8G8R8A8_UNORM) return 0;', ''),
    ('blending may be off', 'if (!b->enable[i] || !ps', 'if (!ps'),
    ('source factor not looked at', ' || b->src != D3D10_BLEND_ZERO', ''),
    ('target factor not looked at', ' || b->dst != D3D10_BLEND_ONE', ''),
    ('operation not looked at', 'b->op != D3D10_BLEND_OP_ADD || ', ''),
    ('alpha source factor not looked at', ' || b->src_alpha != D3D10_BLEND_ZERO', ''),
    ('alpha target factor not looked at', ' || b->dst_alpha != D3D10_BLEND_ONE', ''),
    ('alpha operation not looked at', 'b->op_alpha != D3D10_BLEND_OP_ADD || ', ''),
    ('first attachment decides for all', 'k.pass.color_count == 1 && k.pass.color[0]', 'k.pass.color_count && k.pass.color[0]'),
    ('a draw with a depth buffer is left out', 'if (st->dsv || active_occlusion', 'if (active_occlusion'),
    ('counted pixels are lost', 'st->dsv || active_occlusion ||', 'st->dsv ||'),
    ('render scale not looked at', 'if (r10_area.w || (area_seen && d->frame < area_seen + 60)) return 0;', ''),
    ('a second target is not looked at', 'if (st->rtv_count != 1 ||', 'if (!st->rtv_count ||'),
    ('the clear left behind is forgotten', '        left_clear = v;\n', ''),
    ('a draw that reads a texture is left out', ' || st->ps.shader->used_srv', ''),
    ('a clear after the draw waits like any other', 'if (left_pass == v) {', 'if (0) {'),
    ('the clear is lost', '        left_clear = v;\n', '        ((vk_view *)v->be)->pending_clear = 0;\n'),
    ('open pass of another view goes on', 'if (!cur.active || cur.dsv || cur.rtv_count != 1 || cur.rtv[0] != v) { end_pass(); left_pass = v; }', ''),
    ('the clear waits for its own target', '    uint32_t same = 0;\n', '    uint32_t same = 0, any = 0;\n    for (uint32_t i = 0; i < n; ++i) any |= attachments[i]->res == v->res;\n    if (!any) return;\n'),
    ('taken by a pass of other targets', 'if (same && extent.width', 'if (extent.width'),
    ('size of the pass ignored', 'if (same && extent.width == bv->width && extent.height == bv->height)', 'if (same)'),
    ('a second clear replaces the first', 'if (left_clear && left_clear->res == v->res) left_clear_now();', 'if (left_clear && left_clear != v && left_clear->res == v->res) left_clear_now();'),
    ('second clear overtakes the first', 'if (left_clear && left_clear->res == v->res) left_clear_now();', ''),
]

def shaders():
    sys.path.insert(0, str(ROOT / 'tools'))
    import build_shaderlib10 as b, ctypes
    from shaderlib10 import offline
    text = (ROOT / 'android/render10/r10_vulkan.c').read_text(encoding='utf-8')
    want = int(re.search(r'#define R10_SHADOW_STENCIL_PS 0x(\w+)ull', text)[1], 16)
    dll = ctypes.WinDLL('d3dcompiler_47.dll')
    for path in sorted(b.CACHES.glob('*.pcs10')):
        for name, _, _, code in b.unpack_cache(path.read_bytes())[0]:
            if offline.fnv1a64(code) != want: continue
            blob = ctypes.c_void_p()
            if dll.D3DDisassemble(code, ctypes.c_size_t(len(code)), 0, None, ctypes.byref(blob)): return 'no disassembly'
            table = ctypes.cast(ctypes.cast(blob, ctypes.POINTER(ctypes.c_void_p))[0], ctypes.POINTER(ctypes.c_void_p))
            at = ctypes.WINFUNCTYPE(ctypes.c_void_p, ctypes.c_void_p)(table[3])(blob); size = ctypes.WINFUNCTYPE(ctypes.c_size_t, ctypes.c_void_p)(table[4])(blob)
            body = [l.strip() for l in ctypes.string_at(at, size).decode('latin1').rstrip('\0').split('\n') if l.strip() and not l.startswith('//')]
            print(f'{want:016x} {name}: {body}')
            return None if body == ['ps_4_0', 'dcl_output o0.xyzw', 'mov o0.xyzw, l(1.000000,0,0,0)', 'ret'] else 'not the constant shader'
    return 'shader not found'

def order(text):
    """the draw is left out before anything of it is prepared, but counts as recorded work"""
    body = text[text.index('static void vk_draw_inner(r10_device *d, const r10_draw *dr)\n{'):]
    at = [body.index(x) for x in ('work_recorded = 1;', 'if (dl_skip(st, dr)) return;', 'if (no_effect() == 1 && no_effect_drop(d)) return;', 'program_for(vs, ps)', 'ring_prepare(reserve)', 'end_pass();')]
    return at[:4] == sorted(at[:4]) and at[2] < min(at[3:])

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--cc', default='clang'); p.add_argument('--sysroot', type=Path, required=True); p.add_argument('--shaders', action='store_true')
    p.add_argument('--seeds', type=int, default=24); p.add_argument('--pictures', type=int, default=4000); p.add_argument('--mistakes', action='store_true')
    a = p.parse_args(); bad = 0
    if a.shaders:
        error = shaders(); bad += error is not None
        if error: print('shader:', error)
    cc = [x.strip('"') for x in shlex.split(a.cc, posix=os.name != 'nt')]
    source = (ROOT / 'android/render10/r10_vulkan.c').read_text(encoding='utf-8').replace('\r\n', '\n')
    if not order(source): print('vk_draw_inner: wrong place'); bad += 1
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        for name in ('vulkan', 'vk_video'): shutil.copytree(a.sysroot / name, d / name)
        def build(name, text):
            (d / name).mkdir(); (d / name / 'cut.inc').write_text(text, encoding='utf-8')
            exe = d / name / ('test.exe' if os.name == 'nt' else 'test')
            subprocess.run([*cc, '-std=gnu11', '-O1', '-w', '-fno-strict-aliasing', '-fwrapv', '-fno-sanitize=all', '-I' + str(d / name), '-I' + str(d), '-I' + str(ROOT / 'tests/scene_dirty'),
                            '-I' + str(ROOT / 'android/render10'), '-I' + str(ROOT / 'android/runtime'), '-o', str(exe), str(ROOT / 'tests/test_no_effect.c')], check=True)
            return exe
        def pair(exe, seed, pictures):
            r = [subprocess.run([str(exe), str(m), str(seed), str(pictures)], capture_output=True, text=True) for m in (0, 1)]
            o = [x.stdout.split('\n') for x in r]
            return r[0].returncode == 0 and r[1].returncode == 0 and o[0][0] == o[1][0] and len(o[0][0]) == 16, r[1].stdout.strip().split('\n')[-1]
        text = cut(source, CUT)
        with ThreadPoolExecutor(min(4, os.cpu_count() or 1)) as pool:
            exe = build('real', text)
            for ok, line in pool.map(lambda s: pair(exe, s, a.pictures), range(a.seeds)):
                print('equal    ' if ok else 'DIFFERENT', line); bad += not ok
            if a.mistakes:
                def try_one(k):
                    name, old, new = MISTAKES[k]
                    if old not in text: return name, None
                    exe = build(f'm{k}', text.replace(old, new))
                    return name, sum(not pair(exe, s, a.pictures)[0] for s in range(8))
                for name, found in pool.map(try_one, range(len(MISTAKES))):
                    print(f'mistake "{name}": ' + ('text not found' if found is None else f'found in {found} of 8 runs' if found else 'NOT FOUND')); bad += not found
    print('PASS' if not bad else f'{bad} FAILED')
    sys.exit(bool(bad))

if __name__ == '__main__': main()
