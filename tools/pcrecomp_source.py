"""Prepare the port's pcrecomp overlay without modifying the submodule."""
from functools import cache
import json
from pathlib import Path
import subprocess
import tarfile
from tempfile import TemporaryDirectory

ROOT = Path(__file__).resolve().parents[1]
# Keep the patched package available for lazy imports until Python exits.
(ROOT / "work/w8").mkdir(parents=True, exist_ok=True)
_WORK = TemporaryDirectory(prefix="pcrecomp-", dir=ROOT / "work/w8")


@cache
def patched_tools():
    dependency = json.loads((ROOT / "dependencies.json").read_text())["pcrecomp"]
    checkout = ROOT / dependency["source"]
    revision = subprocess.check_output(
        ["git", "-C", str(checkout), "rev-parse", "HEAD"], text=True).strip()
    if revision != dependency["revision"]:
        raise ValueError(f"pcrecomp revision mismatch: {revision}")
    if not (checkout / "tools/lift/lift32.py").is_file():
        raise FileNotFoundError("Initialize the pcrecomp submodule before lifting.")
    work = Path(_WORK.name)
    # The shared checkout may carry another port's uncommitted lifter edits.
    # Materialize the pinned revision, then the overlay, so those edits cannot
    # leak in and a fresh prepare cannot drop this port's vendor repairs.
    archive = work / "pcrecomp-tools.tar"
    subprocess.run(["git", "-C", str(checkout), "archive", "-o", str(archive), revision, "tools"],
                   check=True)
    with tarfile.open(archive) as tar:
        tar.extractall(work)
    archive.unlink()
    tools = work / "tools"
    # git archive on this machine can emit CRLF. The overlay is LF. Normalize
    # before apply so the prepared lifter does not depend on autocrlf.
    for path in tools.rglob("*"):
        if not path.is_file():
            continue
        data = path.read_bytes()
        if b"\0" in data[:4096]:
            continue
        lf = data.replace(b"\r\n", b"\n").replace(b"\r", b"\n")
        if lf != data:
            path.write_bytes(lf)
    subprocess.run(["git", "-c", "core.autocrlf=false", "apply", str(ROOT / "tools/pcrecomp.patch")],
                   cwd=work, check=True)
    for path in tools.rglob("*"):
        if not path.is_file():
            continue
        data = path.read_bytes()
        if b"\0" in data[:4096]:
            continue
        lf = data.replace(b"\r\n", b"\n").replace(b"\r", b"\n")
        if lf != data:
            path.write_bytes(lf)
    return tools
