"""Focused host execution of production DXGI allocation and COM method bodies."""
from pathlib import Path
import subprocess
import sys
import tempfile
import pytest

ROOT = Path(__file__).resolve().parents[1]


def production():
    s = (ROOT / "android/render10/r10_dxgi.c").read_text()
    def cut(a, b):
        return s[s.index(a):s.index(b)]
    code = cut("static void sync_fullscreen_window", "static void chain_destroy")
    code += cut("COM_METHOD(sc, GetBuffer", "COM_METHOD(sc, GetContainingOutput")
    code += cut("uint32_t r10_swapchain_create", 'WINAPI_EXPORT("dxgi.dll", CreateDXGIFactory')
    fit = (ROOT / "android/render10/r10_present.c").read_text()
    code += fit[fit.index("void r10_fit("):fit.index("extern void void_android_frame_presented")]
    return code


@pytest.mark.parametrize("defines,guest", [
    (["-D__ANDROID__", "-DBS2_BS1_HOOKS=0"], 1),
    (["-D__ANDROID__"], 0),
    (["-D__ANDROID__", "-DBS2_BS1_HOOKS=1"], 0),
    (["-DBS2_BS1_HOOKS=0"], 0),
])
def test_swapchain(defines, guest):
    with tempfile.TemporaryDirectory(prefix="q06-", dir=ROOT / "work") as tmp:
        folder = Path(tmp)
        (folder / "production.inc").write_text(production())
        exe = folder / "q06.exe"
        subprocess.run([sys.executable, "-X", "utf8", str(ROOT / "tools/build_lock.py"),
                        "run", "--name", "q06-host", "--", "zig", "cc", "-std=gnu11",
                        "-O0", *defines, f"-DEXPECT_GUEST={guest}", "-I", str(folder),
                        str(ROOT / "tests/test_q06_resize_host.c"), "-o", str(exe)],
                       cwd=ROOT, check=True, timeout=180)
        subprocess.run([str(exe)], check=True, timeout=15)
