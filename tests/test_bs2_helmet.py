"""Exercise the JNI option, real shader table and visor passes with mock GPU state."""
from pathlib import Path
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
R10 = ROOT / "android/render10"


def test_helmet():
    host = (ROOT / "android/host/bioshock_render10.c").read_text(encoding="utf-8")
    draws = (R10 / "r10_device.c").read_text(encoding="utf-8")
    rigid = (R10 / "r10_scene_dirty.c").read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        option = host[host.index("static int helmet_mode;"):host.index("JNIEXPORT void JNICALL Java_org_bioshock2_port_GameActivity_nativeRenderOptions")]
        (folder / "jni.h").write_text("", encoding="utf-8")
        (folder / "helmet.inc").write_text(
            rigid[rigid.index("enum { STAYS,"):rigid.index("static void forget(")] +
            rigid[rigid.index("static int listed("):rigid.index("static float half_float(")] +
            draws[draws.index("extern int void_bioshock_fov("):draws.index("static void draw(r10_device")] +
            option + "\n#endif\n", encoding="utf-8")
        (folder / "dispatch.inc").write_text(
            draws[draws.index("if (visor_mesh("):draws.index("r10_ahead_drawn();")], encoding="utf-8")
        exe = folder / ("helmet.exe" if os.name == "nt" else "helmet")
        subprocess.run(["zig", "cc", "-std=gnu11", "-O2", "-I", folder, "-I", R10,
                        ROOT / "tests/test_bs2_helmet.c", "-o", exe, "-lm"], check=True)
        subprocess.run([exe], check=True, timeout=10)


if __name__ == "__main__":
    test_helmet()
