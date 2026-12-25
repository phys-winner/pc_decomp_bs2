"""Project-wide build lock: only one compile process (recompiler, CMake/NDK, clang, gradle, apk build) at a time.

Usage:
  python -X utf8 tools/build_lock.py run --name <worker> -- <command> [args...]
  python -X utf8 tools/build_lock.py status
  python -X utf8 tools/build_lock.py release --force     (only if the holder is dead)
"""
import json
import os
import subprocess
import sys
import time

LOCK = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "work", "build.lock")
STALE_SEC = 4 * 3600


def _pid_alive(pid):
    try:
        out = subprocess.run(["tasklist", "/FI", f"PID eq {pid}", "/NH"], capture_output=True, text=True).stdout
        return str(pid) in out
    except Exception:
        return True


def acquire(name):
    os.makedirs(os.path.dirname(LOCK), exist_ok=True)
    waited = 0
    while True:
        try:
            fd = os.open(LOCK, os.O_CREAT | os.O_EXCL | os.O_WRONLY)
            with os.fdopen(fd, "w") as f:
                json.dump({"name": name, "pid": os.getpid(), "since": time.time()}, f)
            return
        except FileExistsError:
            try:
                info = json.load(open(LOCK))
                if time.time() - info.get("since", 0) > STALE_SEC or not _pid_alive(info.get("pid", 0)):
                    os.remove(LOCK)
                    continue
            except Exception:
                pass
            if waited % 300 == 0:
                print(f"[build_lock] waiting for {LOCK}: {open(LOCK).read() if os.path.exists(LOCK) else ''}", flush=True)
            time.sleep(15)
            waited += 15


def release():
    try:
        os.remove(LOCK)
    except FileNotFoundError:
        pass


def main():
    args = sys.argv[1:]
    if not args or args[0] == "status":
        print(open(LOCK).read() if os.path.exists(LOCK) else "free")
        return 0
    if args[0] == "release":
        release()
        return 0
    if args[0] == "run":
        name = "worker"
        if "--name" in args:
            name = args[args.index("--name") + 1]
        cmd = args[args.index("--") + 1:]
        acquire(name)
        try:
            return subprocess.call(cmd)
        finally:
            release()
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main())
