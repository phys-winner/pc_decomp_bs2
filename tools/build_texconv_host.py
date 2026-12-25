"""Build the BioShock 2 texture converter CLI as a native Windows x86-64 executable."""
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "build/texconv-host"
BASE_PORT = ROOT
ASTC = BASE_PORT / "reference/astcenc/Source"
ETC = BASE_PORT / "reference/etcpak"
ZIG = os.environ.get("ZIG", shutil.which("zig"))
NDK = Path(os.environ.get("ANDROID_NDK_HOME", Path.home() / "AppData/Local/Android/Sdk/ndk/30.0.16248370"))
ZLIB_INCLUDE = NDK / "toolchains/llvm/prebuilt/windows-x86_64/sysroot/usr/include"
ZLIB_DLL = Path("C:/Program Files/Git/ucrt64/bin/zlib1.dll")


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def build():
    if not ZIG:
        raise SystemExit("zig is required for the Windows host converter build")
    astc_sources = sorted(ASTC.glob("astcenc_*.cpp"))
    etc_sources = [ETC / n for n in ("ProcessRGB.cpp", "Tables.cpp", "Dither.cpp", "Decode.cpp")]
    converter = ROOT / "android/texconv/bioshock_tex.cpp"
    codec = ROOT / "android/texconv/codec.cpp"
    zipmount = ROOT / "android/host/zipmount.c"
    sources = astc_sources + etc_sources + [codec, converter, zipmount]
    headers = sorted((ROOT / "android/texconv").glob("*.h")) + [ROOT / "android/host/zipmount.h", ROOT / "tools/texconv_host_win.h"]
    manifest = ROOT / "dependencies-textures.json"
    files = sources + headers + [manifest, Path(__file__)]
    key = {str(p): sha(p) for p in files}
    receipt_path = OUT / "receipt.json"
    if receipt_path.is_file() and json.loads(receipt_path.read_text()).get("inputs") == key:
        print(f"Host converter up to date: {OUT / 'bioshock-tex.exe'}")
        return
    if not all(p.is_file() for p in sources + [ASTC / "astcenc.h", ZLIB_INCLUDE / "zlib.h", ZLIB_DLL]):
        raise SystemExit("Missing pinned ASTC/ETC sources, NDK zlib headers, or Git zlib1.dll")
    OUT.mkdir(parents=True, exist_ok=True)
    objdir = OUT / "obj"
    objdir.mkdir(exist_ok=True)
    includes = [f"-I{ASTC}", f"-I{ETC}", f"-I{ROOT / 'android/texconv'}", f"-idirafter{ZLIB_INCLUDE}"]
    platform = ["-target", "x86_64-windows-gnu", "-O2", "-std=c++17", "-DWIN32_LEAN_AND_MEAN", "-D_FILE_OFFSET_BITS=64", *includes]
    # The Android build selects NEON; the desktop's equivalent is SSE2. astcenc's bitstream is architecture independent.
    astc_flags = ["-DASTCENC_NEON=0", "-DASTCENC_SSE=41", "-DASTCENC_AVX=0", "-DASTCENC_SVE=0", "-DASTCENC_POPCNT=0", "-DASTCENC_F16C=0", "-D__SSE4_1__", "-msse4.1"]
    units = []
    for src in astc_sources:
        units.append((src, astc_flags, "astc_" + src.stem + ".o", False))
    for src in etc_sources:
        units.append((src, ["-DBCDEC_STATIC", "-DBCDEC_IMPLEMENTATION"], "etcpak_" + src.stem + ".o", False))
    units += [(codec, astc_flags, "codec.o", False), (converter, ["-DTEXCONV_CLI"], "bioshock_tex.o", False),
              (zipmount, [], "zipmount.o", True)]
    def compile_one(unit):
        src, extra, name, is_c = unit
        obj = objdir / name
        compiler = "cc" if is_c else "c++"
        args = [ZIG, compiler, *platform, *( ["-std=c11"] if is_c else []), *extra, "-c", str(src), "-o", str(obj)]
        subprocess.run(args, cwd=ROOT, check=True)
        return obj
    with ThreadPoolExecutor(max_workers=min(6, len(units))) as pool:
        objects = list(pool.map(compile_one, units))

    # Git for Windows ships the native zlib DLL but not an import library. Create the tiny import lib locally.
    def_path = OUT / "zlib.def"
    def_path.write_text("LIBRARY zlib1.dll\nEXPORTS\n inflateInit_\n inflate\n inflateEnd\n", newline="\n")
    zlib_lib = OUT / "libz.a"
    subprocess.run([ZIG, "dlltool", "-m", "i386:x86-64", "-D", "zlib1.dll", "-d", str(def_path), "-l", str(zlib_lib)], check=True)
    exe = OUT / "bioshock-tex.exe"
    subprocess.run([ZIG, "c++", "-target", "x86_64-windows-gnu", "-O2", "-o", str(exe), *map(str, objects), str(zlib_lib)],
                   cwd=ROOT, check=True)
    shutil.copy2(ZLIB_DLL, OUT / "zlib1.dll")
    receipt_path.write_text(json.dumps({"inputs": key, "exe_sha256": sha(exe)}, indent=2) + "\n", newline="\n")
    print(f"Built {exe} ({exe.stat().st_size} bytes)")


if __name__ == "__main__":
    build()
