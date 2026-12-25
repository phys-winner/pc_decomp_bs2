"""R10REQ1 ingestion. Request text and compiler outputs stay under ignored build/."""
import ctypes
import ctypes.util
import hashlib
import struct
from pathlib import Path

from shaderlib10 import offline as o


def parse(data):
    if not data.startswith(b'R10REQ1\n'):
        raise ValueError('expected R10REQ1')
    at, fields, defines = 8, {}, []
    while True:
        end = data.index(b'\n', at)
        line = data[at:end]
        if line.startswith(b'define='):
            pos = at + 7
            colon = data.index(b':', pos)
            n = int(data[pos:colon]); pos = colon + 1
            name = data[pos:pos+n]; pos += n
            colon = data.index(b':', pos)
            n = int(data[pos:colon]); pos = colon + 1
            value = data[pos:pos+n]; pos += n
            if data[pos:pos+1] != b'\n':
                raise ValueError('invalid define extent')
            defines.append((name, value)); at = pos + 1
            continue
        key, sep, value = line.partition(b'=')
        if not sep or key in fields:
            raise ValueError('invalid request field')
        at = end + 1
        if key == b'source':
            n = int(value)
            if n < 0 or at + n != len(data):
                raise ValueError('invalid source extent')
            break
        fields[key] = value
    if set(fields) != {b'key', b'entry', b'profile', b'flags'}:
        raise ValueError('missing/unexpected request fields')
    source = data[at:]
    flags = int(fields[b'flags'])
    h = o.fnv1a64(source)
    for part in (fields[b'entry'], fields[b'profile'], struct.pack('<I', flags)):
        h = o.fnv1a64(b'\0' + part, h)
    for name, value in defines:
        h = o.fnv1a64(b'\1' + name + b'=' + value, h)
    if fields[b'key'] != ('%016x' % h).encode():
        raise ValueError('request key mismatch')
    return h, source, fields[b'entry'], fields[b'profile'], flags, defines


class Compiler:
    def __init__(self):
        path = ctypes.util.find_library('d3dx10_33') or r'C:\Windows\System32\d3dx10_33.dll'
        self.dll_hash = hashlib.sha256(Path(path).read_bytes()).hexdigest()
        self.dll = ctypes.WinDLL(path)
        self.compile = self.dll.D3DX10CompileFromMemory
        self.compile.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_void_p, ctypes.c_void_p,
                                 ctypes.c_char_p, ctypes.c_char_p, ctypes.c_uint, ctypes.c_uint, ctypes.c_void_p,
                                 ctypes.POINTER(ctypes.c_void_p), ctypes.POINTER(ctypes.c_void_p), ctypes.c_void_p]
        self.compile.restype = ctypes.c_long

    @staticmethod
    def blob(pointer):
        table = ctypes.cast(ctypes.cast(pointer, ctypes.POINTER(ctypes.c_void_p))[0], ctypes.POINTER(ctypes.c_void_p))
        get = ctypes.WINFUNCTYPE(ctypes.c_void_p, ctypes.c_void_p)(table[3])
        size = ctypes.WINFUNCTYPE(ctypes.c_size_t, ctypes.c_void_p)(table[4])
        release = ctypes.WINFUNCTYPE(ctypes.c_ulong, ctypes.c_void_p)(table[2])
        try:
            return ctypes.string_at(get(pointer), size(pointer))
        finally:
            release(pointer)

    def __call__(self, source, entry, profile, flags, defines):
        array = (ctypes.c_char_p * (2 * len(defines) + 2))()
        for i, (name, value) in enumerate(defines):
            array[2*i], array[2*i+1] = name, value
        code, errors = ctypes.c_void_p(), ctypes.c_void_p()
        hr = self.compile(source, len(source), None, array if defines else None, None, entry, profile, flags, 0,
                          None, ctypes.byref(code), ctypes.byref(errors), None)
        message = self.blob(errors).decode('utf-8', 'replace') if errors.value else ''
        if hr < 0 or not code.value:
            if code.value:
                self.blob(code)
            raise RuntimeError('D3DX compile failed %08x: %s' % (hr & 0xffffffff, message[:500]))
        return self.blob(code)


def collect(directory, work, *, compile_missing=True):
    paths = sorted(directory.glob('*.req'))
    if not paths:
        raise ValueError('no R10REQ1 files in ' + str(directory))
    compiler = Compiler()
    cache = work / 'dxbc'; cache.mkdir(parents=True, exist_ok=True)
    requests, programs, seen = [], {}, {}
    for path in paths:
        data = path.read_bytes()
        key, source, entry, profile, flags, defines = parse(data)
        fingerprint = hashlib.sha256(data).hexdigest()
        if key in seen and seen[key] != fingerprint:
            raise ValueError('request key collision %016x' % key)
        if key in seen:
            continue
        seen[key] = fingerprint
        target = cache / (hashlib.sha256((compiler.dll_hash + fingerprint).encode()).hexdigest() + '.dxbc')
        if target.exists():
            dxbc = target.read_bytes()
        else:
            if not compile_missing:
                raise ValueError('request cache missing; run build under lock')
            dxbc = compiler(source, entry, profile, flags, defines)
            if dxbc[:4] != b'DXBC':
                raise ValueError('compiler returned non-DXBC')
            target.write_bytes(dxbc)
        digest = hashlib.sha256(dxbc).hexdigest()
        programs[digest] = dxbc
        requests.append((key, digest))
    return requests, programs, compiler.dll_hash
