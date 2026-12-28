"""Integrity receipt for the exact shader asset packaged in this APK (not authentication)."""
import struct
import zlib


def shaderlib_receipt(data):
    if not data or len(data) > 0xffffffff:
        raise ValueError("shader library size is outside the runtime range")
    return struct.pack("<8sII", b"BS10CRC1", len(data), zlib.crc32(data))
