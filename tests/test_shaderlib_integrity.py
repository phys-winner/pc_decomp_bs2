"""Host checks for packaged shader integrity and terminal decode policy; run via build_lock."""
from pathlib import Path
import importlib.util
import subprocess
import tempfile
import zipfile
import zlib
import struct

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("shaderlib_integrity", ROOT / "tools/shaderlib_integrity.py")
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)


def test_integrity_recovery():
    with tempfile.TemporaryDirectory(dir=ROOT / "work") as tmp:
        folder = Path(tmp)
        receipt = folder / "receipt"
        receipt.write_bytes(module.shaderlib_receipt(b"123456789"))
        exe = folder / "integrity.exe"
        subprocess.run(["zig", "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-I", str(ROOT / "android/render10"), str(ROOT / "tests/test_shaderlib_integrity_host.c"),
                        "-o", str(exe)], check=True)
        subprocess.run([str(exe), str(receipt)], check=True, timeout=15)


def test_packaging_receipt():
    data = b"shader payload" * 100
    receipt = module.shaderlib_receipt(data)
    assert struct.unpack("<8sII", receipt) == (b"BS10CRC1", len(data), zlib.crc32(data))
    with tempfile.TemporaryDirectory(dir=ROOT / "work") as tmp:
        archive = Path(tmp) / "test.apk"
        with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as apk:
            apk.writestr("assets/shaders/bs_shaderlib10.bin", data, compress_type=zipfile.ZIP_STORED)
            apk.writestr("assets/shaders/bs_shaderlib10.crc", receipt, compress_type=zipfile.ZIP_STORED)
        with zipfile.ZipFile(archive) as apk:
            assert apk.getinfo("assets/shaders/bs_shaderlib10.bin").compress_type == zipfile.ZIP_STORED
            assert apk.read("assets/shaders/bs_shaderlib10.crc") == module.shaderlib_receipt(apk.read("assets/shaders/bs_shaderlib10.bin"))
    try:
        module.shaderlib_receipt(b"")
    except ValueError:
        pass
    else:
        raise AssertionError("empty payload accepted")


def test_actual_decode_control_flow():
    # Compile the actual function body. Python zlib supplies the host decoder through
    # a callback; fatal is intercepted so terminal error paths can be asserted.
    import ctypes
    source = (ROOT / "android/render10/r10_shaderlib.c").read_text(encoding="utf-8")
    body = source[source.index("static void *inflate_blob("):source.index("\nuint32_t *r10_shaderlib_spirv(")]
    harness = r'''
#define __ANDROID__ 1
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <setjmp.h>
typedef unsigned long uLongf;
#define Z_OK 0
static const uint8_t *r10_lib;
static uint32_t lib_size, lib_expected_crc;
static void *lib_asset;
static int library_crc_calls;
static unsigned long (*checksum)(unsigned long, const uint8_t *, unsigned long);
static jmp_buf trap;
static char error[1024];
static int (*decoder)(uint8_t *, uLongf *, const uint8_t *, unsigned long);
static int range_ok(uint32_t off, uint64_t n) { return off <= lib_size && n <= lib_size - off; }
static int uncompress(uint8_t *out, uLongf *n, const uint8_t *in, unsigned long size) { return decoder(out,n,in,size); }
static unsigned long crc32(unsigned long c, const uint8_t *p, unsigned long n) { return checksum(c,p,n); }
static uint32_t lib_crc(const uint8_t *p, uint32_t n) { ++library_crc_calls;return (uint32_t)crc32(0,p,n); }
static _Noreturn void void_fatal(const char *fmt, ...) {
    va_list ap;va_start(ap,fmt);vsnprintf(error,sizeof error,fmt,ap);va_end(ap);longjmp(trap,1);
}
'''
    harness += body + r'''
__declspec(dllexport) int run(const uint8_t *in, uint32_t size, uint32_t offset, uint32_t packed,
                              uint32_t raw, int text, void *fn, uint8_t *output,
                              int asset, uint32_t expected_crc, void *crc_fn) {
    r10_lib=in;lib_size=size;decoder=fn;error[0]=0;
    lib_asset=asset ? (void *)1 : NULL;lib_expected_crc=expected_crc;checksum=crc_fn;library_crc_calls=0;
    if (setjmp(trap)) return -1;
    void *p=inflate_blob(offset,packed,raw,text);
    if (!p) return 0;
    memcpy(output,p,raw+(text ? 1 : 0));free(p);return 1;
}
__declspec(dllexport) int crc_calls(void) { return library_crc_calls; }
__declspec(dllexport) const char *last_error(void) { return error; }
'''
    harness = '#include <string.h>\n' + harness
    with tempfile.TemporaryDirectory(dir=ROOT / "work") as tmp:
        folder = Path(tmp)
        cfile, dll = folder / "decode.c", folder / "decode.dll"
        cfile.write_text(harness, encoding="utf-8")
        subprocess.run(["zig", "cc", "-std=c11", "-O2", "-shared", str(cfile), "-o", str(dll)], check=True)
        lib = ctypes.CDLL(str(dll))
        callback = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.POINTER(ctypes.c_ulong), ctypes.c_void_p, ctypes.c_ulong)
        @callback
        def decode(out, length, data, size):
            try:
                value = zlib.decompress(ctypes.string_at(data, size))
            except zlib.error:
                return -3
            if len(value) > length[0]:
                return -5
            ctypes.memmove(out, value, len(value))
            length[0] = len(value)
            return 0
        crc_callback = ctypes.CFUNCTYPE(ctypes.c_ulong, ctypes.c_ulong, ctypes.c_void_p, ctypes.c_ulong)
        @crc_callback
        def checksum(initial, data, size):
            return zlib.crc32(ctypes.string_at(data, size), initial)
        lib.run.argtypes = ([ctypes.c_void_p] + [ctypes.c_uint32]*4
                            + [ctypes.c_int, callback, ctypes.c_void_p,
                               ctypes.c_int, ctypes.c_uint32, crc_callback])

        def run(data, size, offset, packed_size, raw_size, text, decoder, output,
                *, asset=True, startup=None):
            # Keep startup bytes independent of the current library mapping.
            startup = data if startup is None else startup
            return lib.run(data, size, offset, packed_size, raw_size, text, decoder, output,
                           asset, zlib.crc32(startup), checksum)
        lib.last_error.restype = ctypes.c_char_p
        raw = b"known shader source" * 100
        packed = zlib.compress(raw)
        out = ctypes.create_string_buffer(len(raw)+1)
        assert run(packed,len(packed),0,len(packed),len(raw),1,decode,out) == 1
        assert out.raw == raw + b"\0"
        damaged = packed[:-1] + bytes([packed[-1]^1])
        assert run(damaged,len(damaged),0,len(damaged),len(raw),1,decode,out) == -1
        assert (f"decode failed at 0 (packed {len(damaged)}, expected {len(raw)}, "
                f"actual {len(raw)}, zlib -3, CRC32 {zlib.crc32(damaged):08x})").encode() in lib.last_error()
        assert lib.crc_calls() == 1
        assert run(packed,len(packed),0,len(packed),len(raw)+1,0,decode,out) == -1
        assert (f"expected {len(raw)+1}, actual {len(raw)}, zlib 0, "
                f"CRC32 {zlib.crc32(packed):08x}").encode() in lib.last_error()
        assert run(packed,len(packed),0,len(packed),len(raw)-1,0,decode,out) == -1
        assert b"zlib -5" in lib.last_error()
        assert f"CRC32 {zlib.crc32(packed):08x}".encode() in lib.last_error()

        # Mutate outside the packed block to distinguish whole-library CRC from
        # the diagnostic CRC, using a nonzero offset and independent framing.
        prefix, suffix = b"library header", b"independent trailing bytes"
        current = prefix + damaged + suffix
        offset = len(prefix)
        startup = current[:-1] + bytes([current[-1] ^ 1])
        for asset, initial, changed in [(True, current, False),
                                        (True, startup, True),
                                        (False, startup, False)]:
            assert run(current,len(current),offset,len(damaged),len(raw),0,decode,out,
                       asset=asset,startup=initial) == -1
            message = lib.last_error()
            assert lib.crc_calls() == int(asset)
            if changed:
                assert f"source changed after startup at {offset}.".encode() in message
                assert b"decode failed" not in message
                assert b"zlib" not in message and b"CRC32" not in message
            else:
                assert (f"decode failed at {offset} (packed {len(damaged)}, expected {len(raw)}, "
                        f"actual {len(raw)}, zlib -3, CRC32 {zlib.crc32(damaged):08x})").encode() in message
                assert b"source changed" not in message

        # Successful decoding skips the failure-only Android CRC recheck.
        valid_library = prefix + packed + suffix
        assert run(valid_library,len(valid_library),offset,len(packed),len(raw),1,decode,out,
                   startup=valid_library + b"different startup bytes") == 1
        assert out.raw == raw + b"\0"
        assert lib.crc_calls() == 0
        for offset, size, expected in [(len(packed),1,1),(0,len(packed)+1,1),(0,len(packed),0xffffffff)]:
            assert run(packed,len(packed),offset,size,expected,0,decode,out) == -1
            assert b"source range" in lib.last_error()
        assert run(packed,len(packed),0,0,0,0,decode,out) == 0
        # Unload before TemporaryDirectory cleanup on Windows.
        import _ctypes
        _ctypes.FreeLibrary(lib._handle)
