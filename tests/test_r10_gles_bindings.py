"""Exercise the GLES buffer updates, bindings and blend state with a host mock (zig cc)."""
from pathlib import Path
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def test_gles_bindings():
    source = (ROOT / "android/render10/r10_gles.c").read_text(encoding="utf-8")

    def section(start, stop):
        i = source.index(start)
        return source[i:source.index(stop, i)]

    code = "\n".join((
        section("#define DRAW_UBO_BINDINGS", "/* threads.c calls this"),
        section("typedef struct gl_res {", "typedef struct gl_program {"),
        section("static gl_res *res_be(", "static GLenum tex_target("),
        section("static void gles_resource_update(", "static GLuint fbo_for("),
        section("static void draw_bind_ubo(", "/* 32-bit float color."),
        section("static void gles_layout_destroy(", "static void gles_state_destroy("),
        section("typedef struct gl_query {", "static int gles_query_poll_inner("),
        section("static const r10_blend_desc default_blend", "static void apply_fixed_state("),
        "static void mock_draw(r10_device *d) { r10_state *st = &d->st;",
        section("if (st->dirty & R10_DIRTY_TARGETS) { bind_targets(d);", "gpu_timer_frame(d, 0);"),
        "apply_blend_state(d); applied.valid = 1; st->dirty = 0; }",
    ))
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        (folder / "bindings.inc").write_text(code, encoding="utf-8")
        (folder / "scene.inc").write_text(
            section("static int gles_view_create(", "static GLenum gl_address(")
            + section("static int linear_scene(", "static int scene_upscale("), encoding="utf-8")
        exe = folder / ("bindings.exe" if os.name == "nt" else "bindings")
        subprocess.run(["zig", "cc", "-std=gnu11", "-O2", "-I", folder,
                        "-I", ROOT / "android/host", "-I", ROOT / "android/render10",
                        ROOT / "tests/test_r10_gles_bindings.c", "-o", exe], check=True)
        subprocess.run([exe], check=True, timeout=10)


if __name__ == "__main__":
    test_gles_bindings()
