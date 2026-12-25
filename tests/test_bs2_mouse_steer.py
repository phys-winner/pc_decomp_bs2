"""The real mouse in BioShock 2's menus: android/host/bioshock_mouse_bs2.h against a simulated movie. Needs zig (Windows)."""
import os, subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
out = ROOT / 'out/mouse_steer'
out.mkdir(parents=True, exist_ok=True)
exe = out / 'test.exe'
subprocess.run(['zig', 'cc', '-target', 'x86_64-windows-gnu', '-O1', '-UNDEBUG', '-Wall', '-std=gnu11', '-I' + str(ROOT / 'android/host'),
                str(ROOT / 'tests/test_bs2_mouse_steer.c'), '-o', str(exe)], check=True, env={**os.environ, 'ZIG_LOCAL_CACHE_DIR': str(out / 'zig-local')})
subprocess.run([str(exe)], check=True)
