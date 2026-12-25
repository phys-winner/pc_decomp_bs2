"""Standalone object-cache regression checks; no NDK or build required."""
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

spec = importlib.util.spec_from_file_location(
    "build_android", Path(__file__).resolve().parents[1] / "tools/build_android.py")
build = importlib.util.module_from_spec(spec)
spec.loader.exec_module(build)


class CacheKeyTest(unittest.TestCase):
    def test_x87_policy_and_image_invalidate_plan(self):
        with tempfile.TemporaryDirectory() as folder:
            generated = Path(folder)
            images = generated / 'input'
            images.mkdir()
            image = images / 'test.exe'
            image.write_bytes(b'first image')
            with patch.dict(os.environ, {'BS2_X87_BOUNDED_TABLES': '1'}):
                bounded = build.x87_analysis_input(generated, [])
            with patch.dict(os.environ, {'BS2_X87_BOUNDED_TABLES': '0'}):
                original = build.x87_analysis_input(generated, [])
                self.assertNotEqual(bounded, original)
                image.write_bytes(b'changed image')
                self.assertNotEqual(original, build.x87_analysis_input(generated, []))

    def test_profile_contents(self):
        with tempfile.TemporaryDirectory() as folder:
            profile = Path(folder) / "same.profdata"
            flags = ["-O2", "-fprofile-instr-use=" + profile.as_posix()]
            for base in (b"current headers", b"legacy headers"):
                profile.write_bytes(b"first training")
                first_input = build.profile_cache_input(profile)
                first = build.object_cache_key(base, b"source", flags, b"extra", first_input)
                self.assertEqual(first_input[-32:], hashlib.sha256(b"first training").digest())
                self.assertEqual(first, build.object_cache_key(
                    base, b"source", flags, b"extra", build.profile_cache_input(profile)))
                profile.write_bytes(b"second training")
                second = build.object_cache_key(
                    base, b"source", flags, b"extra", build.profile_cache_input(profile))
                self.assertNotEqual(first, second)
                # Old path-only stamps must not be accepted by legacy migration.
                self.assertNotEqual(first, build.object_cache_key(base, b"source", flags, b"extra"))

    def test_no_profile_preserves_historical_key(self):
        flags = ["-O2", "-Iandroid/runtime"]
        expected = hashlib.sha256(
            b"headers" + b"source" + json.dumps(flags).encode() + b"extra").hexdigest()
        self.assertEqual(build.profile_cache_input(None), b"")
        self.assertEqual(expected, build.object_cache_key(
            b"headers", b"source", flags, b"extra", build.profile_cache_input(None)))

    def test_missing_profile(self):
        with tempfile.TemporaryDirectory() as folder:
            profile = Path(folder) / "missing.profdata"
            with self.assertRaisesRegex(ValueError, "Cannot read PGO profile") as caught:
                build.profile_cache_input(profile)
            self.assertIn(str(profile), str(caught.exception))

    def test_default_profile_unpacks_once_and_flags_override(self):
        import argparse, lzma
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            raw = b"profdata-bytes" * 1000
            packed = root / "p.profdata.xz"
            packed.write_bytes(lzma.compress(raw))
            cache = root / "cache"
            first = build.default_pgo_profile(packed, cache)
            self.assertEqual(first.read_bytes(), raw)
            stamp = first.stat().st_mtime_ns
            self.assertEqual(build.default_pgo_profile(packed, cache), first)
            self.assertEqual(first.stat().st_mtime_ns, stamp)
            self.assertIsNone(build.default_pgo_profile(root / "missing.xz", cache))
            default = lambda: first
            args = lambda **kw: argparse.Namespace(**{"pgo_gen": False, "pgo_use": None, "no_pgo": False, **kw})
            self.assertEqual(build.resolve_pgo(args(), default), first)
            self.assertIsNone(build.resolve_pgo(args(no_pgo=True), default))
            self.assertIsNone(build.resolve_pgo(args(pgo_gen=True), default))
            explicit = root / "explicit.profdata"
            self.assertEqual(build.resolve_pgo(args(pgo_use=explicit), default), explicit)

if __name__ == "__main__":
    unittest.main()
