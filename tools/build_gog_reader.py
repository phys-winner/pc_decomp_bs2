"""Build the pinned ARM64 GOG installer reader from the local git checkouts."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "build/gog"
NATIVE = OUT / "native"


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def run(args):
    subprocess.run([str(arg) for arg in args], cwd=ROOT, check=True)


def require_boost_submodules(pins):
    missing = []
    for name in pins["boost"]["submodules"]:
        checkout = ROOT / "reference/boost" / name
        if not checkout.is_dir() or not any(checkout.iterdir()):
            missing.append(name)
    if missing:
        raise RuntimeError("Missing Boost submodule(s): " + ", ".join(missing)
                           + ". Initialize them with: git -C reference/boost submodule update --init --depth 1 --jobs 8 -- "
                           + " ".join(missing))


def elf_info(path):
    data = path.read_bytes()
    if len(data) < 64 or data[:6] != b"\x7fELF\x02\x01" or struct.unpack_from("<H", data, 18)[0] != 183:
        raise ValueError("GOG reader is not a little-endian AArch64 ELF64 shared object")
    phoff = struct.unpack_from("<Q", data, 32)[0]
    phentsize, phnum = struct.unpack_from("<HH", data, 54)
    aligns = []
    for i in range(phnum):
        off = phoff + i * phentsize
        if off + phentsize > len(data):
            raise ValueError("Invalid ELF program-header table")
        if struct.unpack_from("<I", data, off)[0] == 1:
            aligns.append(struct.unpack_from("<Q", data, off + 48)[0])
    if not aligns or min(aligns) < 16384:
        raise ValueError("GOG reader PT_LOAD alignment is below the required 16KiB")
    return data


def main():
    started = time.monotonic()
    pins_path = ROOT / "android/gog/dependencies.json"
    pins = json.loads(pins_path.read_text(encoding="utf-8"))
    require_boost_submodules(pins)

    sdk = Path(os.environ.get("ANDROID_SDK_ROOT", Path.home() / "AppData/Local/Android/Sdk")).expanduser().resolve()
    # The tested reader was built with this NDK; ANDROID_NDK_HOME names the one of the game library.
    ndk = (sdk / "ndk/27.2.12479018").resolve()
    cmake_dir = sdk / "cmake/4.1.2/bin"
    cmake = cmake_dir / ("cmake.exe" if os.name == "nt" else "cmake")
    ninja = cmake_dir / ("ninja.exe" if os.name == "nt" else "ninja")
    strip = ndk / "toolchains/llvm/prebuilt/windows-x86_64/bin/llvm-strip.exe"
    if os.name != "nt":
        strip = ndk / "toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip"
    toolchain = ndk / "build/cmake/android.toolchain.cmake"
    for path in (cmake, ninja, strip, toolchain):
        if not path.is_file():
            raise RuntimeError("Required Android build tool is missing: " + str(path))

    OUT.mkdir(parents=True, exist_ok=True)
    root_map = "-ffile-prefix-map=" + str(ROOT).replace("\\", "/") + "=."
    run([cmake, "-S", ROOT / "android/gog", "-B", NATIVE, "-G", "Ninja",
         "-DCMAKE_MAKE_PROGRAM=" + str(ninja), "-DCMAKE_TOOLCHAIN_FILE=" + str(toolchain),
         "-DANDROID_ABI=arm64-v8a", "-DANDROID_PLATFORM=android-26", "-DANDROID_STL=c++_static",
         "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_C_FLAGS=" + root_map,
         "-DCMAKE_CXX_FLAGS=" + root_map])
    run([cmake, "--build", NATIVE, "--target", "innoextract", "--parallel", "8"])

    built = NATIVE / "libinnoextract.so"
    if not built.is_file():
        raise RuntimeError("CMake did not produce libinnoextract.so")
    elf_info(built)
    run([strip, "--strip-debug", built])
    output = OUT / "libinnoextract.so"
    shutil.copyfile(built, output)
    data = elf_info(output)

    receipt = {
        "schema": 1,
        "source": "android/gog",
        "build_tool": {"path": "tools/build_gog_reader.py", "sha256": sha(Path(__file__))},
        "dependencies": "android/gog/dependencies.json",
        "dependencies_sha256": sha(pins_path),
        "commands": [
            ["cmake", "-S", "android/gog", "-B", "build/gog/native", "-G", "Ninja",
             "-DANDROID_ABI=arm64-v8a", "-DANDROID_PLATFORM=android-26", "-DANDROID_STL=c++_static",
             "-DCMAKE_BUILD_TYPE=Release", "-ffile-prefix-map=<repository>=."],
            ["cmake", "--build", "build/gog/native", "--target", "innoextract", "--parallel", "8"],
            ["llvm-strip", "--strip-debug", "build/gog/native/libinnoextract.so"],
        ],
        "binary": {"file": "libinnoextract.so", "sha256": hashlib.sha256(data).hexdigest(),
                   "bytes": len(data)},
        "abi": "arm64-v8a",
        "min_sdk": 26,
        "max_page_size": 16384,
        "duration_seconds": round(time.monotonic() - started, 3),
    }
    (OUT / "build-receipt.json").write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(receipt, indent=2))


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, RuntimeError, subprocess.CalledProcessError) as exc:
        print("build_gog_reader: " + str(exc), file=sys.stderr)
        sys.exit(1)
