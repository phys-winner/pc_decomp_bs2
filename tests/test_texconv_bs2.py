"""Compare the Windows native BioShock 2 converter with the Python reference cooker."""
import ctypes
import importlib.util
import math
import os
from pathlib import Path
import signal
import shutil
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor

import pytest

ROOT = Path(__file__).resolve().parents[1]
GAME = ROOT / "gamedata/gog/SP"
PYTHON = ROOT / "tools/bs2_textures.py"
BUILDER = ROOT / "tools/build_texconv_host.py"
CODEC = ROOT / "build/texture-codec/texconv.dll"
HOST_CONVERTER = Path(os.environ.get("BS2_TEXCONV_HOST", ROOT / "build/texconv-host/bioshock-tex.exe"))
# Eden is a large base-game level, Minerva_B is a Minerva's Den DLC map, GalleryCarousel is a small map.
MAPS = (("large", "Eden"), ("DLC", "Minerva_B"), ("small", "GalleryCarousel"))


def _build_native():
    command = [sys.executable, "-X", "utf8", str(ROOT / "tools/build_lock.py"), "run", "--name", "texconv", "--",
               sys.executable, "-X", "utf8", str(BUILDER)]
    subprocess.run(command, cwd=ROOT, check=True)
    if not HOST_CONVERTER.is_file():
        raise AssertionError(f"Host converter build produced no CLI: {HOST_CONVERTER}")


def _reference_module():
    spec = importlib.util.spec_from_file_location("bs2_textures", PYTHON)
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module


def _index(path, module, expected_family):
    with path.open("rb") as stream:
        header = module.HEADER.unpack(stream.read(module.HEADER.size))
        magic, version, family, count, index_at, payload_bytes = header[:6]
        source_bytes = header[6]
        assert (magic, version, family) == (0x33585455, 2, expected_family)
        assert payload_bytes == index_at - module.HEADER.size
        assert index_at % 8 == 0
        assert path.stat().st_size - index_at == count * module.ENTRY.size
        stream.seek(index_at)
        result = {}
        for _ in range(count):
            row = module.ENTRY.unpack(stream.read(module.ENTRY.size))
            key, raw_at, data_at, raw_bytes, data_bytes, fmt, width, height, levels, dxt, reserved = row
            assert reserved == 0
            assert module.HEADER.size <= raw_at <= index_at and raw_bytes <= index_at - raw_at
            assert module.HEADER.size <= data_at <= index_at and data_bytes <= index_at - data_at
            assert key not in result and (not result or key > next(reversed(result)))
            assert width and height and levels and 1 <= dxt <= 5 and dxt in (1, 3, 5)
            assert fmt == (0x93B0 if expected_family == 2 else fmt)
            assert expected_family == 2 or fmt in (0x9274, 0x9278)
            rw, rh, expected_raw, expected_data = width, height, 0, 0
            for _ in range(levels):
                expected_raw += ((rw + 3) // 4) * ((rh + 3) // 4) * (8 if dxt == 1 else 16)
                expected_data += ((rw + 3) // 4) * ((rh + 3) // 4) * (8 if fmt == 0x9274 else 16)
                rw, rh = max(1, rw // 2), max(1, rh // 2)
            assert (raw_bytes, data_bytes) == (expected_raw, expected_data)
            result[key] = (raw_at, data_at, (raw_bytes, data_bytes, fmt, width, height, levels, dxt))
    return result, source_bytes


def _decode(codec, gl_format, blocks, width, height):
    output = (ctypes.c_uint8 * (width * height * 4))()
    source = (ctypes.c_uint8 * len(blocks)).from_buffer_copy(blocks)
    assert codec.texconv_decode_converted(gl_format, source, width, height, output) == 0
    return bytes(output)


def _compare(native, reference, family, module):
    left, native_source_bytes = _index(native, module, family)
    right, reference_source_bytes = _index(reference, module, family)
    assert native_source_bytes == reference_source_bytes
    assert left.keys() == right.keys(), f"key sets differ: native={len(left)} Python={len(right)}"
    mismatches = []
    with native.open("rb") as nf, reference.open("rb") as rf:
        for key in left:
            na, nd, nm = left[key]
            ra, rd, rm = right[key]
            assert nm == rm, f"metadata differs at key {key:016x}: {nm} != {rm}"
            raw_bytes, data_bytes = nm[:2]
            nf.seek(na); rf.seek(ra)
            assert nf.read(raw_bytes) == rf.read(raw_bytes), f"raw mip data differs at key {key:016x}"
            nf.seek(nd); rf.seek(rd)
            if nf.read(data_bytes) != rf.read(data_bytes):
                mismatches.append(key)
    psnr = None
    if mismatches:
        codec = ctypes.CDLL(str(CODEC))
        codec.texconv_decode_converted.argtypes = [ctypes.c_uint32, ctypes.POINTER(ctypes.c_uint8),
                                                   ctypes.c_uint32, ctypes.c_uint32, ctypes.POINTER(ctypes.c_uint8)]
        codec.texconv_decode_converted.restype = ctypes.c_int
        keys = sorted(left)
        sample = [keys[i * (len(keys) - 1) // 199] for i in range(200)]
        squared_error, samples = 0, 0
        with native.open("rb") as nf, reference.open("rb") as rf:
            for key in sample:
                na, nd, meta = left[key]
                ra, rd, _ = right[key]
                raw_bytes, data_bytes, gl_format, width, height, levels, dxt = meta
                level_bytes = ((width + 3) // 4) * ((height + 3) // 4) * (8 if gl_format == 0x9274 else 16)
                nf.seek(nd); native_blocks = nf.read(level_bytes)
                rf.seek(rd); reference_blocks = rf.read(level_bytes)
                a = _decode(codec, gl_format, native_blocks, width, height)
                b = _decode(codec, gl_format, reference_blocks, width, height)
                squared_error += sum((x - y) ** 2 for x, y in zip(a, b))
                samples += len(a)
        mse = squared_error / samples
        psnr = float("inf") if not mse else 10 * math.log10(255 * 255 / mse)
        assert psnr >= 30, f"encoded blocks differ for {len(mismatches)} keys; sample PSNR {psnr:.2f} dB"
    if family == 2:
        assert not mismatches, f"ASTC blocks differ for {len(mismatches)} keys"
    return len(left), native.stat().st_size, native_source_bytes, len(mismatches), psnr


def _run_pair(work, label, map_name, family_name, family, module):
    reference = work / f"{label}-{family_name}-python.tvt"
    cache = work / f"{label}-{family_name}-native"
    cache.mkdir()
    common_map = ["--map", map_name]
    subprocess.run([sys.executable, "-X", "utf8", "-B", str(PYTHON), "--game-root", str(GAME), "--output", str(reference),
                    "--codec", str(CODEC), "--threads", "4", "--family", family_name, *common_map],
                   cwd=ROOT, check=True)
    native_start = time.perf_counter()
    subprocess.run([str(HOST_CONVERTER), str(GAME), "--cache", str(cache), *common_map, "convert", str(family), "4"],
                   cwd=ROOT, check=True)
    native_seconds = time.perf_counter() - native_start
    native = cache / "Content/port-textures.tvt"
    assert reference.is_file() and native.is_file()
    count, size, source_bytes, mismatches, psnr = _compare(native, reference, family, module)
    return label, family_name, count, size, source_bytes, native_seconds, mismatches, psnr


@pytest.mark.skipif(not (GAME / "Content/Maps").is_dir(), reason="BioShock 2 game data is not installed")
def test_native_bs2_packs_match_python_reference():
    if not CODEC.is_file():
        pytest.fail(f"PC texture codec missing: run tools/build_texture_codec.py first ({CODEC})")
    _build_native()  # The builder's source-hash receipt makes this a no-op when current.
    output_root = Path(os.environ.get("BS2_TEXCONV_TEST_DIR", ROOT / "work/texconv-host"))
    output_root.mkdir(parents=True, exist_ok=True)
    module = _reference_module()
    with tempfile.TemporaryDirectory(prefix="bs2-compare-", dir=output_root) as directory:
        work = Path(directory)
        jobs = [(label, map_name, family_name, family) for label, map_name in MAPS
                for family_name, family in (("etc2", 1), ("astc", 2))]
        with ThreadPoolExecutor(max_workers=6) as pool:
            results = list(pool.map(lambda j: _run_pair(work, *j, module), jobs))
    for label, family, count, size, source_bytes, seconds, mismatches, psnr in results:
        throughput = source_bytes / (1024 * 1024) / seconds
        encoding = "encoded exact" if not mismatches else f"{mismatches} encoded keys differ, sample PSNR {psnr:.2f} dB"
        print(f"{label} {family}: {count} entries, pack {size} bytes; raw equal, {encoding}; "
              f"{source_bytes / (1024 * 1024):.1f} MiB in {seconds:.1f}s = {throughput:.2f} MiB/s (4 workers)")


@pytest.mark.skipif(not (GAME / "Content/Maps").is_dir(), reason="BioShock 2 game data is not installed")
def test_native_scan_takes_the_game_folder_or_sp():
    """The launcher names the folder that holds SP; every map and the script packages (*.U) count there too."""
    _build_native()
    output_root = Path(os.environ.get("BS2_TEXCONV_TEST_DIR", ROOT / "work/texconv-host"))
    output_root.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="bs2-scan-", dir=output_root) as directory:
        lines = [subprocess.run([str(HOST_CONVERTER), str(folder), "--cache", directory, "scan"], cwd=ROOT, check=True,
                                capture_output=True, text=True).stdout for folder in (GAME.parent, GAME)]
    assert lines[0] == lines[1] and int(lines[0].split()[1]) > 0, lines


def test_the_game_reads_the_pack_where_the_converter_writes_it():
    host = (ROOT / "android/host/texture_cache.c").read_text(encoding="utf-8")
    native = (ROOT / "android/texconv/bioshock_tex.cpp").read_text(encoding="utf-8")
    assert 'return child(child(cache, "Content"), TVTX_FILE);' in native
    assert '"%s/Content/" TVTX_FILE,separate?root:game' in host and "SP/Content" not in host


@pytest.mark.skipif(not (GAME / "Content/Maps").is_dir(), reason="BioShock 2 game data is not installed")
def test_native_cancel_removes_partial_pack():
    _build_native()
    output_root = Path(os.environ.get("BS2_TEXCONV_TEST_DIR", ROOT / "work/texconv-host"))
    output_root.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="bs2-cancel-", dir=output_root) as directory:
        cache = Path(directory) / "native"
        process = subprocess.Popen([str(HOST_CONVERTER), str(GAME), "--cache", str(cache), "--map", "GalleryCarousel",
                                    "convert", "1", "4"], cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                   text=True, creationflags=subprocess.CREATE_NEW_PROCESS_GROUP)
        partial = cache / "Content/port-textures.tvt.part"
        deadline = time.monotonic() + 30
        while not partial.exists() and process.poll() is None and time.monotonic() < deadline:
            time.sleep(0.05)
        assert partial.exists(), "converter did not create its in-progress pack"
        process.send_signal(signal.CTRL_BREAK_EVENT)
        output, _ = process.communicate(timeout=90)
        assert process.returncode != 0, output
        assert not partial.exists(), f"cancel left a partial pack behind:\n{output}"
        assert not (cache / "Content/port-textures.tvt").exists(), "cancel committed a pack"
