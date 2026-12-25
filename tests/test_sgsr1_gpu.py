"""Builds test_sgsr1_gpu.c with the NDK and runs it on the device named by BS2_TEST_ANDROID (adb serial)."""
from pathlib import Path
import os
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import build_android

OUT = ROOT / "build/sgsr1-test"
OUT.mkdir(parents=True, exist_ok=True)
clang = next(Path(os.environ["ANDROID_NDK_HOME"]).glob("toolchains/llvm/prebuilt/*/bin/clang.exe"))
binary, port = OUT / "test_sgsr1_gpu", OUT / "port.frag"
port.write_bytes(build_android.sgsr1_shaders()[1].encode())
subprocess.run([str(clang), "--target=aarch64-linux-android29", "-O2", "-Wall", str(ROOT / "tests/test_sgsr1_gpu.c"),
                "-lEGL", "-lGLESv3", "-lm", "-o", str(binary)], check=True)
device = os.environ.get("BS2_TEST_ANDROID")
if not device:
    raise SystemExit("built %s; set BS2_TEST_ANDROID to run it" % binary)
adb, remote = ["adb", "-s", device], "/data/local/tmp/bs2-sgsr1-"
names = {binary: "test", build_android.SGSR1_SOURCE: "original.frag", port: "port.frag"}
for path, name in names.items():
    subprocess.run([*adb, "push", str(path), remote + name], check=True, stdout=subprocess.DEVNULL)
done = subprocess.run([*adb, "shell", "chmod 755 %stest; %stest %soriginal.frag %sport.frag; s=$?; rm -f %s*; exit $s" % ((remote,) * 5)])
raise SystemExit(done.returncode)
