"""Build BioShock 2's ARM64 Android GOG reader using read-only pinned sources.

No Git commands or dependency modifications are performed. Source paths and
upstream pins are in android/gog/dependencies.json; override paths there if needed.
Only one compiler job is allowed by this task's host resource constraints.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import time

ROOT = Path(__file__).resolve().parents[1]
SDK = Path(os.environ.get('ANDROID_SDK') or os.environ.get('ANDROID_HOME') or
           Path.home() / 'AppData/Local/Android/Sdk')


def sha(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--jobs', type=int, choices=[1], default=1)
    args = parser.parse_args()
    start = time.monotonic()
    dependencies = json.loads((ROOT / 'android/gog/dependencies.json').read_text())
    sentinels = {'boost': 'boost/version.hpp', 'innoextract': 'src/stream/slice.cpp',
                 'xz': 'CMakeLists.txt', 'bzip2': 'bzlib.c'}
    for name, sentinel in sentinels.items():
        if not (Path(dependencies[name]['directory']) / sentinel).is_file():
            raise FileNotFoundError(f'Missing read-only {name} source: {dependencies[name]["directory"]}')
    ndk = SDK / 'ndk/27.2.12479018'
    cmake = SDK / 'cmake/4.1.2/bin/cmake.exe'
    output = ROOT / 'build/gog'
    commands = [[str(cmake), '-S', str(ROOT / 'android/gog'), '-B', str(output), '-G', 'Ninja',
                 f'-DCMAKE_MAKE_PROGRAM={cmake.with_name("ninja.exe")}',
                 f'-DCMAKE_TOOLCHAIN_FILE={ndk}/build/cmake/android.toolchain.cmake',
                 '-DANDROID_ABI=arm64-v8a', '-DANDROID_PLATFORM=android-26',
                 '-DANDROID_STL=c++_static', '-DCMAKE_BUILD_TYPE=Release',
                 *[f'-D{var}={dependencies[name]["directory"]}' for var, name in
                   [('BOOST', 'boost'), ('INNO', 'innoextract'), ('XZ', 'xz'), ('BZIP', 'bzip2')]]] ,
                [str(cmake), '--build', str(output), '--target', 'innoextract', '-j', str(args.jobs)],
                [str(ndk / 'toolchains/llvm/prebuilt/windows-x86_64/bin/llvm-strip.exe'),
                 '--strip-debug', str(output / 'libinnoextract.so')]]
    for command in commands:
        subprocess.run(command, check=True)
    sources = ['android/gog/CMakeLists.txt', 'android/gog/inspect.cpp',
               'android/gog/dependencies.json', 'tools/build_innoextract.py']
    receipt = dict(schema=1, sources={name: sha(ROOT / name) for name in sources},
                   dependencies=dependencies, commands=commands,
                   dependency_pin_verification='Declared upstream pins from Heroes V manifest; no Git operations performed',
                   binary=dict(file='libinnoextract.so', sha256=sha(output / 'libinnoextract.so'),
                               bytes=(output / 'libinnoextract.so').stat().st_size),
                   abi='arm64-v8a', min_sdk=26, max_page_size=16384,
                   duration_seconds=round(time.monotonic() - start, 3))
    (output / 'build-receipt.json').write_text(json.dumps(receipt, indent=2) + '\n')
    print(json.dumps(receipt['binary']))
    print(f'Build duration: {receipt["duration_seconds"]} seconds')


if __name__ == '__main__':
    main()
