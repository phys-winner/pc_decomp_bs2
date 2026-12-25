"""The aim assist switch of the touch look (android/host/bioshock_aim_bs2.h) in a made-up guest. Needs zig (Windows)."""
import os, subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
out = ROOT / 'out/touch_aim'
out.mkdir(parents=True, exist_ok=True)
for name in ('bioshock_touch_bs2.h', 'bioshock_aim_bs2.h'):
    (out / name).write_bytes((ROOT / 'android/host' / name).read_bytes())
for name in ('bioshock_cheats_bs2.h', 'bioshock_obj_cost_bs2.h'):       # not needed here, and they want the whole host
    (out / name).write_text('')
exe = out / 'test.exe'
subprocess.run(['zig', 'cc', '-target', 'x86_64-windows-gnu', '-O1', '-UNDEBUG', '-w', '-fno-strict-aliasing', '-fwrapv', '-fno-sanitize=all', '-std=gnu11',
                '-I' + str(out), '-I' + str(ROOT / 'android/host'), '-I' + str(ROOT / 'tests'), str(ROOT / 'tests/test_bs2_touch_aim.c'), '-o', str(exe), '-lwinpthread'],
               check=True, env={**os.environ, 'ZIG_LOCAL_CACHE_DIR': str(out / 'zig-local')})
raise SystemExit(subprocess.run([str(exe)]).returncode)
