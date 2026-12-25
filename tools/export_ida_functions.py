"""Export exact-image IDA functions after autoanalysis, then save and exit.

idat -A -S"tools/export_ida_functions.py OUTPUT ORIGINAL MINIMUM" INPUT
INPUT may be a relocated copy; ORIGINAL pins its unmodified identity.
"""
import hashlib
import json
from pathlib import Path
import time

import ida_auto
import ida_ida
import idautils
import idc


def main():
    started = time.monotonic()
    ida_auto.auto_wait()
    input_path = Path(idc.get_input_file_path())
    output = Path(idc.ARGV[1])
    original = Path(idc.ARGV[2]) if len(idc.ARGV) > 2 else input_path
    minimum = int(idc.ARGV[3]) if len(idc.ARGV) > 3 else 1000
    raw = input_path.read_bytes()
    entry = ida_ida.inf_get_start_ea()
    addresses = sorted(set(idautils.Functions()) | {entry})
    if len(addresses) < minimum:
        raise RuntimeError(f"Implausibly small IDA function catalog: {len(addresses)}")
    result = {
        "schema_version": 1,
        "module": input_path.name,
        "original_sha256": hashlib.sha256(original.read_bytes()).hexdigest(),
        "image_sha256": hashlib.sha256(raw).hexdigest(),
        "ida_database": idc.get_idb_path(),
        "image_base": ida_ida.inf_get_min_ea() & ~0xFFFF,
        "functions": [{"address": address} for address in addresses],
        "export_auto_wait_seconds": round(time.monotonic() - started, 3),
    }
    output.parent.mkdir(parents=True, exist_ok=True)
    temporary = output.with_suffix(".json.tmp")
    temporary.write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8", newline="")
    temporary.replace(output)
    print(f"Exported {len(addresses)} IDA functions; entry {entry:#x}", flush=True)
    idc.qexit(0)


try:
    main()
except Exception:
    import traceback
    traceback.print_exc()
    idc.qexit(1)
