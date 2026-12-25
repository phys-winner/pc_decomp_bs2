"""BS2 v28 PCS10 -> renderer v3 library. No cache rewriting or BS1 permutations.

python -X utf8 -B tools/build_shaderlib10.py build
python -X utf8 -B tools/build_shaderlib10.py validate

Native translation and shader compilation automatically run under build_lock.py.
The host translator is copied from the read-only BS1 build; its exact hash and
the copied packing helper provenance are recorded in the receipt.
"""
import argparse
import collections
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import zlib

from shaderlib10 import offline as o
from shaderlib10 import requests as req

ROOT = Path(__file__).resolve().parents[1]
WORK = ROOT / 'build/render10/shaderlib'
OUT = WORK.parent / 'bs_shaderlib10.bin'
CACHES = ROOT / 'gamedata/gog/SP/ShaderCache'
REQUESTS = ROOT / 'build/render10/requests'
REQUEST_WORK = WORK / 'requests'
REQUIRED_REQUESTS = ROOT / 'tools/shaderlib10/bs2-request-keys.txt'
SDK = Path(os.environ.get('ANDROID_SDK_ROOT', Path.home() / 'AppData/Local/Android/Sdk'))
SHADER_TOOLS = Path(os.environ.get('ANDROID_NDK_HOME', SDK / 'ndk/30.0.16248370')) / 'shader-tools/windows-x86_64'
o.WORK, o.SHADER_TOOLS = WORK, SHADER_TOOLS


def sha(data):
    return hashlib.sha256(data).hexdigest()


def save(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes((json.dumps(data, indent=2) + '\n').encode())


def chunks(code):
    if len(code) < 32 or code[:4] != b'DXBC':
        raise ValueError('not DXBC')
    size, count = struct.unpack_from('<II', code, 24)
    if size != len(code) or 32 + 4 * count > size:
        raise ValueError('invalid DXBC header')
    spans, result = [], {}
    for i in range(count):
        at, = struct.unpack_from('<I', code, 32 + 4 * i)
        if at < 32 + 4 * count or at + 8 > size:
            raise ValueError('invalid chunk offset')
        length, = struct.unpack_from('<I', code, at + 4)
        end = at + 8 + length
        if end > size or any(at < b and a < end for a, b in spans):
            raise ValueError('invalid/overlapping chunk extent')
        spans.append((at, end))
        tag = code[at:at + 4]
        if tag in result:
            raise ValueError('duplicate DXBC chunk')
        result[tag] = code[at + 8:end]
    stage = result.get(b'SHDR', result.get(b'SHEX', b''))
    if len(stage) < 8 or struct.unpack_from('<I', stage, 4)[0] * 4 != len(stage):
        raise ValueError('invalid shader token stream length')
    return result


def unpack_cache(data):
    """Version 28: compact UTF16 name, GUID, u32 size, u32 stamp, DXBC, to EOF."""
    if len(data) < 4 or struct.unpack_from('<I', data)[0] != 28:
        raise ValueError('expected BS2 PCS version 28')
    at, rows, identities, offsets = 4, [], set(), []
    while at < len(data):
        start = at
        first = data[at]
        at += 1
        if first & 128:
            raise ValueError('negative compact string length')
        count, more, shift = first & 63, first & 64, 6
        while more:
            if at >= len(data) or shift > 27:
                raise ValueError('truncated compact string length')
            part = data[at]
            at += 1
            count |= (part & 127) << shift
            more, shift = part & 128, shift + 7
        name_at = at
        if not 1 <= count <= 2048 or at + count * 2 + 24 > len(data):
            raise ValueError('invalid cache name extent')
        name = data[at:at + count * 2].decode('utf-16le')
        at += count * 2
        if not name.endswith('\0') or '\0' in name[:-1]:
            raise ValueError('invalid cache name terminator')
        name = name[:-1]
        guid = data[at:at + 16]
        size, stamp = struct.unpack_from('<II', data, at + 16)
        at += 24
        if not size or size % 4 or size > len(data) - at:
            raise ValueError('invalid cache bytecode extent')
        identity = (name.casefold(), guid)
        if identity in identities:
            raise ValueError('duplicate cache identity')
        identities.add(identity)
        code = data[at:at + size]
        chunks(code)
        offsets.append({'record': start, 'name': name_at, 'code': at, 'end': at + size})
        rows.append((name, struct.unpack('<4I', guid), stamp, code))
        at += size
    assert at == len(data)
    return rows, offsets


def inputs():
    unique, materials, sources = {}, [], []
    paths = sorted(CACHES.glob('*.pcs10'))
    if not paths:
        raise ValueError('no pcs10 files')
    for p in paths:
        raw = p.read_bytes()
        rows, offsets = unpack_cache(raw)
        for name, guid, stamp, code in rows:
            digest = sha(code)
            unique.setdefault(digest, code)
            materials.append((name, guid, stamp, digest))
        sources.append({'path': p.relative_to(ROOT).as_posix(), 'sha256': sha(raw),
                        'version': 28, 'bytes': len(raw), 'records': len(rows),
                        'first': offsets[0], 'last': offsets[-1], 'eof': offsets[-1]['end']})
        # Every record offset is retained as independently reviewable parser evidence.
        save(WORK / 'inventory' / (p.name + '.offsets.json'), offsets)
    return materials, unique, sources


def opcode_inventory(unique):
    names = json.loads((ROOT / 'tools/shaderlib10/opcodes.json').read_text())
    counts, stages, per_shader = collections.Counter(), collections.Counter(), {}
    for digest, code in unique.items():
        parts = chunks(code)
        stream = parts.get(b'SHDR', parts.get(b'SHEX'))
        words = struct.unpack('<%dI' % (len(stream) // 4), stream)
        stages['%d_%d_%d' % (words[0] >> 16, (words[0] >> 4) & 15, words[0] & 15)] += 1
        at, used = 2, set()
        while at < len(words):
            opcode = words[at] & 0x7ff
            length = words[at + 1] if opcode == 53 else (words[at] >> 24) & 127
            if not length or at + length > len(words):
                raise ValueError('bad opcode extent in ' + digest)
            used.add(names.get(str(opcode), 'opcode_' + str(opcode)))
            at += length
        assert at == len(words)
        counts.update(used)
        per_shader[digest] = sorted(used)
    save(WORK / 'inventory/opcode-inventory.json', {'stages': stages, 'containers_by_opcode': counts})
    return per_shader


def translate():
    """Called exclusively as a child of the project build lock; sequential compiles."""
    exe = WORK / 'bs_shaderc.exe'
    if not exe.exists():
        raise SystemExit('Build the host translator first: python tools/shaderlib10/build_host.py')
    native_key = sha(exe.read_bytes()) + sha((WORK / 'input.bin').read_bytes())
    stamp = WORK / 'translator-input.txt'
    if not stamp.exists() or stamp.read_text() != native_key:
        done = subprocess.run([str(exe), str(WORK / 'input.bin'), str(WORK / 'translated.jsonl')],
                              capture_output=True, text=True, check=True)
        (WORK / 'translator.log').write_bytes(done.stderr.encode())
        save(WORK / 'translator-summary.json', json.loads(done.stdout))
        stamp.write_bytes(native_key.encode())
    # Resume individual validated compilation results after interruption.
    cache = WORK / 'spirv'
    cache.mkdir(exist_ok=True)
    tool_hash = sha((SHADER_TOOLS / 'glslc.exe').read_bytes())
    results, jobs = [], []
    for i, line in enumerate((WORK / 'translated.jsonl').read_text(encoding='utf-8').splitlines()):
        r = json.loads(line)
        if 'error' not in r and r['type'] in (0, 1):
            if any(q.strip() for q in r['qualifiers'].values()):
                r['error'] = 'interpolation qualifiers require runtime VS pairing'
            else:
                text = o.vk_fixup(r['vk'], r['type'] == 0)
                stage = 'frag' if r['type'] == 0 else 'vert'
                for field, source in [('spirv', text)] + ([('spirv_noclip', o.strip_clip(text))] if r['clip_distance'] else []):
                    key = sha((tool_hash + stage + source).encode())
                    target = cache / (key + '.spv')
                    jobs.append((r, source, stage, target))
                    r[field + '_file'] = str(target.relative_to(WORK))
        elif 'error' not in r:
            r['error'] = 'loader supports pixel/vertex only; stage=' + str(r['type'])
        results.append(r)
    batch_dir = WORK / 'vk-batch'
    batch_dir.mkdir(exist_ok=True)
    # glslc -c accepts multiple independent inputs; a single process compiles them
    # sequentially, avoiding Windows startup cost without concurrent compilers.
    pending = {}
    for r, source, stage, target in jobs:
        if not target.exists():
            pending.setdefault(target, (source, stage))
    pending = list(pending.items())
    for first in range(0, len(pending), 64):
        batch = pending[first:first + 64]
        paths = []
        for target, (source, stage) in batch:
            path = batch_dir / (target.stem + ('.frag' if stage == 'frag' else '.vert'))
            path.write_bytes(source.encode())
            paths.append(path)
        done = subprocess.run([str(SHADER_TOOLS / 'glslc.exe'), '--target-env=vulkan1.0', '-O', '-c',
                               *[p.name for p in paths]], cwd=batch_dir, capture_output=True, text=True)
        if done.returncode:
            # Isolate each failing program, retaining every successful result.
            for (target, (source, stage)), path in zip(batch, paths):
                _, binary, error = o.glslc_one((0, source, stage))
                if error:
                    for r, _, _, dest in jobs:
                        if dest == target:
                            r['error'] = 'glslc: ' + error
                else:
                    target.write_bytes(binary)
        else:
            for (target, _), path in zip(batch, paths):
                generated = batch_dir / (path.name + '.spv')
                if not generated.exists():
                    raise RuntimeError('glslc batch output missing: ' + str(generated))
                generated.replace(target)
        print('compiled', min(first + 64, len(pending)), '/', len(pending), 'uncached modules', flush=True)
    validated = set()
    for i, (r, _, _, target) in enumerate(jobs):
        if 'error' in r:
            continue
        if target not in validated:
            validation = subprocess.run([str(SHADER_TOOLS / 'spirv-val.exe'), '--target-env', 'vulkan1.0', str(target)],
                                        capture_output=True, text=True)
            if validation.returncode:
                r['error'] = 'spirv-val: ' + validation.stderr
            else:
                validated.add(target)
        if i % 1000 == 0:
            print('validated', i, '/', len(jobs), flush=True)
    save(WORK / 'compiled.json', results)


def self_check(data, unique, failures, materials, requests=()):
    """Mirror r10_shaderlib_open/find: bounds, order, checksum and zlib payloads."""
    h = struct.unpack_from('<8s10IQ2I', data)
    magic, version, ns, ss, nm, ms, nr, rs, nq, qs, base, key, total, reserved = h
    assert magic == b'BS10SHL3' and version == 3 and total == len(data)
    def extent(at, size):
        assert 0 <= at <= len(data) and 0 <= size <= len(data) - at
    for at, count, stride in [(ss, ns, 128), (ms, nm, 32), (rs, nr, 16), (qs, nq, 16)]:
        assert at % 8 == 0
        extent(at, count * stride)
    found, previous = {}, (-1, -1)
    interfaces = {}
    for i in range(ns):
        row = struct.unpack_from('<QI16sBBHII22I', data, ss + 128 * i)
        hash_, size, checksum, stage, flags, combined, im, om, *v = row
        assert stage <= 1 and (hash_, size) > previous
        previous = hash_, size
        for at, length in [(v[0], v[1] * 12), (v[2], combined * 4), (v[3], v[4] * 2), (v[5], v[6])]:
            extent(at, length)
        for j in (7, 10, 13, 16):
            at, length, raw_size = v[j:j+3]
            extent(at, length)
            payload = zlib.decompress(data[at:at+length]) if length else b''
            assert len(payload) == raw_size
            if j == 7:
                assert payload[:4] == b'\x03\x02#\x07'
            if j == 13:
                assert payload.startswith(b'#version')
            if j == 16:
                assert payload[:4] == b'BSIF'
                interfaces[i] = payload
        found[hash_, size, checksum] = i
    last = None
    actual_materials = set()
    for i in range(nm):
        name, *v = struct.unpack_from('<Q6I', data, ms + 32 * i)
        identity = name, *v[:4]
        assert v[5] < ns and (last is None or last < identity)
        last = identity
        actual_materials.add((name, tuple(v[:4]), v[4], v[5]))
    for count, at in [(nr, rs), (nq, qs)]:
        previous = -1
        for i in range(count):
            k, index, stamp = struct.unpack_from('<QII', data, at + 16*i)
            assert index < ns and previous < k
            previous = k
    actual_requests = {struct.unpack_from('<QII', data, qs + 16*i)[0]:
                       struct.unpack_from('<QII', data, qs + 16*i)[1] for i in range(nq)}
    failed = {r['sha256'] for r in failures}
    translated = set()
    indices = {}
    for digest, code in unique.items():
        identity = o.fnv1a64(code), len(code), code[4:20]
        if identity in found:
            assert digest not in failed
            translated.add(digest)
            indices[digest] = found[identity]
            assert interfaces[indices[digest]] == o.interface(code)
        else:
            assert digest in failed
    assert translated | failed == set(unique) and not translated & failed
    assert len(found) == len(translated)
    expected = {(o.name_key(n), g, t, indices[d]) for n, g, t, d in materials if d in translated}
    assert actual_materials == expected
    assert actual_requests == {k: indices[d] for k, d in requests}
    return {'requests_found': len(actual_requests), 'translated': len(translated), 'failed': len(failed), 'materials': nm, 'all_containers_accounted': True,
            'loader_header_ranges_order': True, 'payloads_inflated': True, 'interfaces_match': True}


def translate_requests():
    """Run D3DX, DXVK and glslc under the build lock, separately from PCS cache."""
    global WORK
    parent_exe = WORK / 'bs_shaderc.exe'
    WORK = REQUEST_WORK
    o.WORK = WORK
    WORK.mkdir(parents=True, exist_ok=True)
    exe = WORK / 'bs_shaderc.exe'
    if not exe.exists() or sha(exe.read_bytes()) != sha(parent_exe.read_bytes()):
        shutil.copyfile(parent_exe, exe)
    requests, programs, dll_hash = req.collect(REQUESTS, WORK)
    required = {int(line, 16) for line in REQUIRED_REQUESTS.read_text().splitlines() if line.strip()}
    missing = required - {key for key, _ in requests}
    if missing:
        raise ValueError('missing required requests: ' + ', '.join('%016x' % key for key in sorted(missing)))
    ordered = sorted(programs)
    with (WORK / 'input.bin').open('wb') as f:
        for digest in ordered:
            code = programs[digest]
            chunks(code)
            f.write(struct.pack('<II', 0, len(code)) + code + b'\0' * (-len(code) % 4))
    save(WORK / 'requests.json', {'requests': requests, 'ordered': ordered, 'd3dx_sha256': dll_hash})
    translate()


def append_requests(base, extra, requests, programs):
    """Keep the original shader rows and data byte-identical; append sorted replacement tables."""
    bh = list(struct.unpack_from('<8s10IQ2I', base))
    eh = struct.unpack_from('<8s10IQ2I', extra)
    assert bh[6] == bh[8] == eh[4] == eh[6] == eh[8] == 0
    old_rows = [base[bh[3]+i*128:bh[3]+(i+1)*128] for i in range(bh[2])]
    extra_rows = [bytearray(extra[eh[3]+i*128:eh[3]+(i+1)*128]) for i in range(eh[2])]
    identity = lambda row: struct.unpack_from('<QI', row)
    old_by_id = {identity(r): r for r in old_rows}
    extra_base = len(base)
    assert extra_base % 16 == 0
    for row in extra_rows:
        # Payload references, including zero-sized binding lists, are absolute offsets.
        for pos in (40, 48, 52, 60, 68, 80, 92, 104):
            offset, = struct.unpack_from('<I', row, pos)
            if offset:
                struct.pack_into('<I', row, pos, offset + extra_base)
        ident = identity(row)
        if ident in old_by_id and row[12:28] != old_by_id[ident][12:28]:
            raise ValueError('DXBC hash/size collision')
    merged = sorted(old_rows + [bytes(r) for r in extra_rows if identity(r) not in old_by_id], key=identity)
    indices = {identity(r): i for i, r in enumerate(merged)}
    if len(indices) != len(merged):
        raise ValueError('duplicate shader identity')
    old_indices = [indices[identity(r)] for r in old_rows]
    materials = bytearray(base[bh[5]:bh[5]+bh[4]*32])
    for i in range(bh[4]):
        old_index, = struct.unpack_from('<I', materials, i*32+28)
        struct.pack_into('<I', materials, i*32+28, old_indices[old_index])
    request_table = bytearray()
    for key, digest in sorted(requests):
        code = programs[digest]
        request_table += struct.pack('<QII', key, indices[(o.fnv1a64(code), len(code))], 0)
    data = bytearray(base + extra)
    data += b'\0' * (-len(data) % 8)
    bh[3] = len(data); data += b''.join(merged)
    bh[5] = len(data); data += materials
    bh[7] = bh[9] = len(data); data += request_table
    bh[2], bh[8], bh[12] = len(merged), len(requests), len(data)
    bh[11] = int(sha(data)[0:16], 16)
    struct.pack_into('<8s10IQ2I', data, 0, *bh)
    assert all(merged[old_indices[i]] == row for i, row in enumerate(old_rows))
    return bytes(data), bh[11], len(old_rows)


def build(reuse=False):
    WORK.mkdir(parents=True, exist_ok=True)
    materials, unique, sources = inputs()
    opcodes = opcode_inventory(unique)
    ordered = sorted(unique)
    with (WORK / 'input.bin').open('wb') as f:
        for digest in ordered:
            code = unique[digest]
            f.write(struct.pack('<II', 0, len(code)) + code + b'\0' * (-len(code) % 4))
    print('parsed', len(materials), 'records;', len(unique), 'unique containers', flush=True)
    if not reuse:
        subprocess.run([sys.executable, '-X', 'utf8', str(ROOT / 'tools/build_lock.py'), 'run', '--name', 'W14', '--',
                        sys.executable, '-X', 'utf8', '-B', str(Path(__file__).resolve()), '_translate'], check=True)
    else:
        native_key = sha((WORK / 'bs_shaderc.exe').read_bytes()) + sha((WORK / 'input.bin').read_bytes())
        if (WORK / 'translator-input.txt').read_text() != native_key:
            raise ValueError('stale PCS translator cache: use build instead of pack')
    rows, failures = [], []
    compiled = json.loads((WORK / 'compiled.json').read_text(encoding='utf-8'))
    assert len(compiled) == len(ordered)
    for digest, r in zip(ordered, compiled):
        code = unique[digest]
        assert r['hash'] == '%016x' % o.fnv1a64(code) and r['size'] == len(code) and r['checksum'] == code[4:20].hex()
        if 'error' in r:
            failures.append({'sha256': digest, 'hash': r['hash'], 'size': len(code), 'stage': r['type'],
                             'reason': r['error'], 'opcodes_present': opcodes[digest]})
            continue
        r['sha'], r['interface'] = digest, o.interface(code)
        r['es'] = o.es_fixup(re.sub(r'/\*@Q\d+@\*/', '', r['es']), r['type'] == 0)
        r['spirv'] = (WORK / r['spirv_file']).read_bytes()
        r['spirv_noclip'] = (WORK / r['spirv_noclip_file']).read_bytes() if 'spirv_noclip_file' in r else b''
        rows.append(r)
    successful = {r['sha'] for r in rows}
    library, key, sizes = o.pack(rows, [m for m in materials if m[3] in successful], [], [], json.dumps(sources, sort_keys=True).encode())
    # Never include request sources in tracked files or the library.
    subprocess.run([sys.executable, '-X', 'utf8', str(ROOT / 'tools/build_lock.py'), 'run', '--name', 'R10-requests', '--',
                    sys.executable, '-X', 'utf8', '-B', str(Path(__file__).resolve()), '_requests'], check=True)
    meta = json.loads((REQUEST_WORK / 'requests.json').read_text())
    requests, programs, dll_hash = req.collect(REQUESTS, REQUEST_WORK, compile_missing=False)
    assert meta['requests'] == [list(r) for r in requests] and meta['d3dx_sha256'] == dll_hash
    request_compiled = json.loads((REQUEST_WORK / 'compiled.json').read_text(encoding='utf-8'))
    assert len(request_compiled) == len(meta['ordered'])
    request_rows = []
    for digest, r in zip(meta['ordered'], request_compiled):
        code = programs[digest]
        assert r['hash'] == '%016x' % o.fnv1a64(code) and r['size'] == len(code) and r['checksum'] == code[4:20].hex()
        if 'error' in r:
            raise ValueError('request translation failed %s: %s' % (digest, r['error']))
        r['sha'], r['interface'] = digest, o.interface(code)
        r['es'] = o.es_fixup(re.sub(r'/\*@Q\d+@\*/', '', r['es']), r['type'] == 0)
        r['spirv'] = (REQUEST_WORK / r['spirv_file']).read_bytes()
        r['spirv_noclip'] = (REQUEST_WORK / r['spirv_noclip_file']).read_bytes() if 'spirv_noclip_file' in r else b''
        request_rows.append(r)
    # Fallback clip interfaces must match the original library's global maximum.
    clip = lambda rr: max((int(o.ES_CLIP_ARRAY.search(r['es'])[1]) for r in rr if r['type'] == 1 and r['clip_distance']), default=0)
    if clip(request_rows) > clip(rows):
        raise ValueError('request clip count exceeds PCS library; byte-identical rows cannot be preserved')
    extra, _, _ = o.pack(request_rows, [], [], [], b'', clip_count_override=clip(rows))
    library, key, preserved = append_requests(library, extra, requests, programs)
    sizes['requests'] = len(requests)
    sizes['shaders'] = preserved + sum(1 for digest in programs if digest not in unique)
    verdict = self_check(library, {**unique, **programs}, failures, materials, requests)
    verdict['pcs_rows_byte_identical'] = preserved
    OUT.write_bytes(library)
    save(WORK.parent / 'bs_shaderlib10.failures.json', failures)
    tools = {}
    for name in ['glslc', 'spirv-val']:
        exe = SHADER_TOOLS / (name + '.exe')
        done = subprocess.run([str(exe), '--version'], capture_output=True, text=True, check=True)
        tools[name] = {'version': done.stdout.strip(), 'sha256': sha(exe.read_bytes())}
    tools['bs_shaderc'] = {'sha256': sha((WORK / 'bs_shaderc.exe').read_bytes()), 'origin': 'tools/shaderlib10/build_host.py',
                           'pipeline': 'DXVK 2.4.1 + SPIRV-Cross (BS1 host build)',
                           'source_sha256': sha((ROOT / 'tools/shaderlib10/bs_shaderc.cpp').read_bytes())}
    tools['bs_shaderc']['dxvk_revision'] = '0cf05780abd7250c2cd713b7749cf32180157cf5'
    tools['bs_shaderc']['spirv_cross_revision'] = '57e4efcc84112abcd426dc5ec248b5339bee04f2'
    receipt = {'sha256': sha(library), 'bytes': len(library), 'version': 3, 'key': '%016x' % key,
               'pcs10_records': len(materials), 'unique_dxbc': len(unique), 'translated': len(rows), 'failed': len(failures),
               'failures_by_reason': dict(collections.Counter(r['reason'] for r in failures)),
               'sources': sources, 'translator_versions': tools, 'tables': sizes, 'self_check': verdict,
               'request_keys': ['%016x' % k for k, _ in requests], 'request_d3dx_sha256': dll_hash,
               'generator_sha256': sha(Path(__file__).read_bytes()), 'helpers_sha256': sha(Path(o.__file__).read_bytes()),
               'translator': json.loads((WORK / 'translator-summary.json').read_text()),
               'spirv_validation': 'spirv-val --target-env vulkan1.0; every included module and noclip variant'}
    save(OUT.with_suffix('.json'), receipt)
    print(json.dumps({k: receipt[k] for k in ['bytes', 'pcs10_records', 'unique_dxbc', 'translated', 'failed', 'self_check']}, indent=2))


def validate():
    materials, unique, sources = inputs()
    receipt = json.loads(OUT.with_suffix('.json').read_text())
    data = OUT.read_bytes()
    assert receipt['sha256'] == sha(data) and receipt['sources'] == sources
    failures = json.loads((WORK.parent / 'bs_shaderlib10.failures.json').read_text())
    requests, programs, _ = req.collect(REQUESTS, REQUEST_WORK, compile_missing=False)
    required = {int(line, 16) for line in REQUIRED_REQUESTS.read_text().splitlines() if line.strip()}
    assert required <= {key for key, _ in requests}
    print(json.dumps(self_check(data, {**unique, **programs}, failures, materials, requests), indent=2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('command', choices=['build', 'pack', 'validate', '_translate', '_requests'])
    args = parser.parse_args()
    {'build': build, 'pack': lambda: build(reuse=True), 'validate': validate, '_translate': translate, '_requests': translate_requests}[args.command]()
