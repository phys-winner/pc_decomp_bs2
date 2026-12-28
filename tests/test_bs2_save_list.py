"""Run BS2's actual save enumerator with a reader that fails for selected slots."""
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import build_android


def test_save_list():
    source = (ROOT / "generated/bioshock2/functions_0020.c").read_text()
    start = source.index("void sub_10933700(void) {")
    original = source[start:source.index("\n}", start) + 2]
    patched = original
    for pc, before, after, *_ in build_android.SEAMS:
        if 0x10933700 <= pc < 0x10933960:
            assert source.count(before) == original.count(before) == 1
            patched = patched.replace(before, after)
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        (folder / "save_list.inc").write_text(original.replace("sub_10933700", "baseline") + "\n" + patched)
        exe = folder / "save_list.exe"
        subprocess.run(["zig", "cc", "-std=gnu11", "-O2", "-fno-strict-aliasing", "-I", folder,
                        ROOT / "tests/test_bs2_save_list_host.c", "-o", exe], check=True)
        subprocess.run([exe], check=True, timeout=10)


if __name__ == "__main__":
    test_save_list()
