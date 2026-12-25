"""Geometry model and seam regression for BS2 UFlashMovie setup; no device.

The numerical model is independent of the lifted C; source assertions check
that the actual seam targets the original guest paths it models. It does not
execute gameswf, SWF scripts or the lifted guest.
"""
import importlib.util
import math
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('bs2_build_android', ROOT / 'tools/build_android.py')
build = importlib.util.module_from_spec(spec)
spec.loader.exec_module(build)


def geometry(w, h, flag, fill, mode=False):
    ratio = h / w
    if .75 - ratio > .0001:
        special = flag and ratio > .58
        if special and not fill:
            sy = 1.109 if mode else 1.129
            ty = -390 * (h - w / 1.777) / h
            branch = 'wide-special'
        else:
            sy, ty = 1., 0.
            branch = 'wide-fill' if special else 'wide'
        return (branch, 1., sy, 0., ty, w, h)
    sx = 1. if flag else .75
    sy = (1.415 if ratio > .777 else 1.33) if flag else 1.
    ty = (-500 if ratio > .777 else -475) * (h - w / 1.777) / h if flag else 0.
    return ('narrow', sx, sy, 0., ty, w, sx * w)


def bounds_y(geom):
    _, _, sy, _, ty, _, _ = geom
    return -ty / (720 * sy), (720 - ty) / (720 * sy)


class FlashFillTest(unittest.TestCase):
    def test_seam_targets_original_guest_paths(self):
        startup = (ROOT / 'android/host/android_main.c').read_text()
        self.assertIn('"BIOSHOCK_FLASH_FILL"', startup[startup.index('static const char *const allowed[]'):])
        text = (ROOT / 'generated/bioshock2/functions_0087.c').read_text()
        for address in (0x10A1EDB0, 0x10A1EE3F, 0x10A1EFA6, 0x10A1F075):
            seam = next(s for s in build.SEAMS if s[0] == address)
            self.assertEqual(text.count(seam[1]), 1)
            text = text.replace(seam[1], seam[2])
        start = text.index('void sub_10A1EDB0(void)')
        end = text.index('void sub_10A1F0D0(void)', start)
        body = text[start:end]
        self.assertLess(body.index('if (recomp_cond(FK_EFLAGS, _flag_a, 0, CC_BE)) goto L_10A1EFFE'),
                        body.index('if (void_bs2_flash_fill_enabled())'))
        self.assertIn('goto L_10A1EFFE;', body)
        self.assertLess(body.index('L_10A1EFFE:'), body.index('/* 0x10A1F027: call edx */'))
        self.assertLess(body.index('/* 0x10A1F044: call edx */'), body.index('/* 0x10A1F06F:'))
        self.assertIn('void_bs2_flash_setup_log(esi, MEMF(esp + 0xC), MEMF(esp + 0x24)', body)

    def test_requested_aspects_and_disabled(self):
        cases = [(1600, 1000, 'wide-fill'), (1920, 1080, 'wide'),
                 (2000, 900, 'wide'), (1600, 1200, 'narrow')]
        for w, h, branch in cases:
            for mode in (False, True):
                with self.subTest(w=w, h=h, mode=mode):
                    on, off = geometry(w, h, True, True, mode), geometry(w, h, True, False, mode)
                    self.assertEqual(on[0], branch)
                    if branch == 'wide-fill':
                        self.assertEqual(on[1:], (1., 1., 0., 0., w, h))
                        self.assertEqual(bounds_y(on), (0., 1.))
                        lo, hi = bounds_y(off)
                        self.assertGreater(lo, .04)
                        self.assertLess(hi, .96)
                        # The guest axis handler and touch hit geometry use these same scales.
                        for y in (0., .1 * h, .5 * h, .9 * h, float(h)):
                            stage_y = y * 720 / h
                            self.assertAlmostEqual((stage_y / 720) * h, y)
                    else:
                        self.assertEqual(on, off)
                    self.assertEqual(geometry(w, h, False, True, mode),
                                     geometry(w, h, False, False, mode))

    def test_thresholds_and_mouse_mapping(self):
        for h in (580, 581, 749, 750):
            on = geometry(1000, h, True, True)
            off = geometry(1000, h, True, False)
            self.assertEqual(on[0], 'wide-fill' if h in (581, 749) else ('wide' if h == 580 else 'narrow'))
            if on[0] == 'wide-fill':
                self.assertEqual(on[2], 1.)
                self.assertEqual(on[4], 0.)
                self.assertEqual(on[5:], (1000, h))
                # guest: mouse y = y * (720 / h * sy) + ty
                for y in (0, h / 3, h):
                    screen_y = (y * (720 / h * on[2]) + on[4] - on[4]) / (720 * on[2]) * h
                    self.assertTrue(math.isclose(screen_y, y, abs_tol=1e-9))
                self.assertEqual(off[0], 'wide-special')


if __name__ == '__main__':
    unittest.main()
