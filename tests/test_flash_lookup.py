"""Exercise the actual lookup before and after the Android build seam. Needs a local lift and zig."""
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import build_android


def main():
    source = (ROOT / "generated/bioshock2/functions_0267.c").read_text()
    start = source.index("void sub_10D7C850(")
    original = source[start:source.index("\n}", start) + 2]
    patched = original
    for pc, before, after, *_ in build_android.SEAMS:
        if 0x10D7C850 <= pc <= 0x10D7C91E:
            assert original.count(before) == 1
            patched = patched.replace(before, after)
    assert original.index("RECOMP_BACKEDGE();") < original.index("goto L_10D7C8C0")
    writer = (ROOT / "generated/bioshock2/functions_0268.c").read_text()
    [(pc, before, after)] = [s for s in build_android.SEAMS if s[0] == 0x10D8050D]
    dispatch = writer[writer.index(before):writer.index("L_10D80536:")].replace(before, after)
    with tempfile.TemporaryDirectory(dir=ROOT / "work") as tmp:
        folder = Path(tmp)
        (folder / "lookup.inc").write_text(original.replace("sub_10D7C850", "baseline") + "\n"
                                           + patched)
        (folder / "writer.inc").write_text(dispatch)
        exe = folder / "lookup.exe"
        subprocess.run(["zig", "cc", "-std=gnu11", "-O2", "-I", folder,
                        ROOT / "tests/test_flash_lookup_host.c", "-o", exe], check=True)
        subprocess.run([exe], check=True, timeout=10)


if __name__ == "__main__":
    main()
