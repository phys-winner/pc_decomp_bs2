"""Build and stage ARM64 OpenAL/Oboe from pinned sources, licenses and build provenance.

Staging uses the pinned Git submodules and local Android toolchain.
--rebuild replays the exact retained recipe in a private build directory; it
never runs its device fixture, and accepts only byte-identical pinned outputs.
The retained recipe uses SDK CMake 3.22.1 and Ninja, verified before use.
"""
import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
from build_android import BASE_PORT, dependency_input, input_key
REFERENCE = BASE_PORT / "reference/ut3/reference/audio-runtime"
MANIFEST = ROOT / "dependencies-audio.json"
BUILD = ROOT / "build/native-audio"
AUDIO_API = 26
# BioShock 2 backport of OpenAL Soft #1322. Applied in the private rebuild
# before the retained UT3 overlays. The UT3 recipe and its API 30 library stay
# the unpatched pin; CMake 4.x miscompiles this tree, so SDK 3.22.1 is pinned.
OBOE_CLOSE_PATCH = ROOT / "tools/oboe-close-1322.patch"
PROVENANCE_NOTE = (
    "\nBioShock overlay: OpenAL Soft pull 1322 (close Oboe streams in destructors, "
    "after the playback probe, and before reset). Patch tools/oboe-close-1322.patch "
    "sha256 a55ccd1bd78ac9213ec9e86b1f41d661aa8ef41096bcb13b9f247c34c6b0fc72 "
    "commit c86ec9ea5d2c685ba03b037da3309ef2e55f6c62.\n"
)


def sha(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def verify(path, digest):
    if not path.is_file() or sha(path) != digest:
        raise ValueError("Native audio hash mismatch or missing file: " + str(path))


def copy_verified(source, destination, digest):
    verify(source, digest)
    if destination.exists():
        verify(destination, digest)
    else:
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, destination)
        verify(destination, digest)


def load(path):
    return json.loads(path.read_text(encoding="utf-8"))


def relpath(text):
    return Path(text.replace("\\", "/"))


def verify_snapshot(manifest):
    for relative, digest in manifest["files"].items():
        verify(dependency_input(relative), digest)
    count = 0
    for name, source in manifest["sources"].items():
        info = load(dependency_input(source["provenance"]))
        if info["revision"] != source["revision"]:
            raise ValueError("Native audio revision changed: " + name)
        tree = BASE_PORT / "reference" / name / "source"
        for relative, digest in info["source_tree_sha256"].items():
            verify(tree / relpath(relative), digest)
            count += 1
    for name, relative in manifest["runtime"].items():
        data = (dependency_input(relative)).read_bytes()[:64]
        if data[:6] != b"\x7fELF\x02\x01" or struct.unpack_from("<H", data, 18)[0] != 183:
            raise ValueError("Expected little-endian AArch64 ELF64: " + name)
    return count


def rewrite_recipe(source, api):
    """Return the retained recipe with the OpenAL Soft #1322 hook and platform."""
    if api is not None:
        original = '"-DANDROID_PLATFORM=android-30"'
        if source.count(original) != 1:
            raise ValueError("Pinned OpenAL recipe's Android platform changed")
        source = source.replace(original, f'"-DANDROID_PLATFORM=android-{api}"', 1)
    anchor = 'alsource=OUT/"source-openal";osource=OUT/"source-oboe";overlay(openal,ai,alsource);overlay(oboe,oi,osource);patches={}\n'
    if source.count(anchor) != 1:
        raise ValueError("Pinned OpenAL recipe overlay anchor changed")
    hook = (
        '    oboe_cpp = alsource/"alc/backends/oboe.cpp"\n'
        '    oboe_before = sha(oboe_cpp)\n'
        '    checked(["git","apply","--check",str(ROOT/"oboe-close-1322.patch")], cwd=alsource)\n'
        '    checked(["git","apply",str(ROOT/"oboe-close-1322.patch")], cwd=alsource)\n'
        '    patches[str(oboe_cpp.relative_to(OUT))] = dict(original_sha256=oboe_before, steps=[dict('
        'patch="oboe-close-1322.patch", patch_sha256=sha(ROOT/"oboe-close-1322.patch"), '
        'input_sha256=oboe_before, output_sha256=sha(oboe_cpp))], patched_sha256=sha(oboe_cpp))\n'
    )
    source = source.replace(anchor, anchor + hook, 1)
    cmake = 'cmake=sdk/"cmake/3.22.1/bin/cmake.exe"'
    if source.count(cmake) != 1:
        raise ValueError("Pinned OpenAL recipe CMake path changed")
    return source


def verify_cmake(sdk, config):
    """Verify the SDK package binaries and reported version before replay."""
    version = config["cmake_version"]
    cmake = sdk / "cmake" / version / "bin/cmake.exe"
    try:
        verify(cmake, config["cmake_sha256"])
        verify(cmake.parent / "ninja.exe", config["ninja_sha256"])
        output = subprocess.run([str(cmake), "--version"], check=True,
                                capture_output=True, text=True).stdout
        # Google's package appends its source revision to the release version.
        reported = output.splitlines()[0].removeprefix("cmake version ")
        if reported.split("-", 1)[0] != version:
            raise ValueError("Unexpected CMake version: " + reported)
    except (ValueError, OSError, subprocess.CalledProcessError, IndexError) as error:
        raise ValueError(f'Native audio requires pinned SDK CMake {version} and Ninja; '
                         f'install/repair with sdkmanager "cmake;{version}": {error}') from error


def rebuild(manifest, api=None):
    config = dict(manifest["toolchain"])
    sdk = Path(os.environ.get("ANDROID_SDK_ROOT", Path.home() / "AppData/Local/Android/Sdk"))
    verify_cmake(sdk, config)
    config["android_sdk"] = str(sdk)
    compiler = sdk / "ndk" / config["android_ndk_version"] / "toolchains/llvm/prebuilt/windows-x86_64/bin/clang++.exe"
    verify(compiler, config["compiler_sha256"])
    verify(OBOE_CLOSE_PATCH, manifest["files"]["tools/oboe-close-1322.patch"])
    private = BUILD / ("rebuild" if api is None else f"rebuild-api{api}")
    for name in manifest["sources"]:
        shutil.copytree(BASE_PORT / "reference" / name, private / "reference" / name, dirs_exist_ok=True,
                        ignore=shutil.ignore_patterns(".git", "__pycache__"))
    for name in ("metrics.cpp", "metrics.h", "native_probe.cpp"):
        target = private / "android/audio" / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(REFERENCE / "rebuild/android/audio" / name, target)
    recipe = private / "tools/build_native_audio.py"
    recipe.parent.mkdir(parents=True, exist_ok=True)
    source = rewrite_recipe(dependency_input(manifest["upstream_recipe"]).read_text(encoding="utf-8"), api)
    recipe.write_text(source, encoding="utf-8", newline="\n")
    shutil.copyfile(OBOE_CLOSE_PATCH, private / "oboe-close-1322.patch")
    (private / "research").mkdir(exist_ok=True)
    (private / "port.json").write_text(json.dumps(config, indent=2) + "\n")
    # Do not pass --run: the retained recipe's device fixture is never executed.
    subprocess.run([sys.executable, str(recipe)], cwd=private, check=True)
    runtime = private / "build/native-audio/runtime"
    pinned = manifest.get("rebuild_runtime_sha256")
    if pinned:
        for name, digest in pinned[str(api or 30)].items():
            verify(runtime / name, digest)
    return runtime


def without_user_name(data):
    """NDK header paths (__FILE__) carry the build user's name: write a neutral one of the same length."""
    name = Path.home().name.encode("utf-8")
    neutral = (b"builder" * len(name))[:len(name)]
    for slash in (b"/", b"\\"):
        data = data.replace(b"Users" + slash + name + slash, b"Users" + slash + neutral + slash)
    return data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rebuild", action="store_true")
    args = parser.parse_args()
    if not MANIFEST.is_file():
        parser.error("Missing dependencies-audio.json")
    manifest = load(MANIFEST)
    count = verify_snapshot(manifest)
    if args.rebuild:
        rebuild(manifest)
    manifest_sha, tool_sha = sha(MANIFEST), sha(Path(__file__))
    receipt = BUILD / "build-receipt.json"
    previous = load(receipt) if receipt.is_file() else {}
    runtime = BUILD / "runtime"
    if (previous.get("manifest_sha256") != manifest_sha or previous.get("tool_sha256") != tool_sha
            or previous.get("configuration", {}).get("api") != AUDIO_API
            or any(not (runtime / name).is_file() or sha(runtime / name) != previous.get("runtime", {}).get(name)
                   for name in manifest["runtime"])):
        rebuilt = rebuild(manifest, AUDIO_API)
        runtime.mkdir(parents=True, exist_ok=True)
        for name in manifest["runtime"]:
            (runtime / name).write_bytes(without_user_name((rebuilt / name).read_bytes()))
    for name, relative in manifest["licenses"].items():
        destination = BUILD / "licenses" / name
        if name == "SOURCE-PROVENANCE.txt":
            verify(dependency_input(relative), manifest["files"][relative])
            data = dependency_input(relative).read_bytes() + PROVENANCE_NOTE.encode("ascii")
            destination.parent.mkdir(parents=True, exist_ok=True)
            if not destination.is_file() or destination.read_bytes() != data:
                destination.write_bytes(data)
        else:
            copy_verified(dependency_input(relative), destination, manifest["files"][relative])
    copy_verified(dependency_input(manifest["upstream_receipt"]), BUILD / "upstream-build-receipt.json",
                  manifest["files"][manifest["upstream_receipt"]])
    report = {"timestamp_utc": datetime.now(timezone.utc).isoformat(), "mode": "rebuild" if args.rebuild else "stage",
              "manifest_sha256": manifest_sha, "tool_sha256": tool_sha,
              "verified_source_files": count, "runtime": {name: sha(BUILD / "runtime" / name) for name in manifest["runtime"]},
              "licenses": {name: sha(BUILD / "licenses" / name) for name in manifest["licenses"]},
              "configuration": dict(manifest["configuration"], api=AUDIO_API), "device_commands_executed": False,
              "current_UT3_device_audio_verified": False}
    receipt.write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
