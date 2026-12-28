"""Run the actual BioShock 2 scene hooks with a mock renderer and guest viewport."""
from pathlib import Path
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def test_scene_scale():
    source = (ROOT / "android/host/bioshock_render10.c").read_text(encoding="utf-8")
    begin = source.index("extern void sub_10CDD0D0(void);")
    end = source.index("void void_bioshock_render_register(void)", begin)
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        (folder / "scene.inc").write_text(source[begin:end], encoding="utf-8")
        exe = folder / ("scene.exe" if os.name == "nt" else "scene")
        subprocess.run(["zig", "cc", "-std=gnu11", "-O2", "-I", folder,
                        ROOT / "tests/test_bs2_scene_scale.c", "-o", exe], check=True)
        subprocess.run([exe], check=True, timeout=10)


if __name__ == "__main__":
    test_scene_scale()
