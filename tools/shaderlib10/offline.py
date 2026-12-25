"""Offline translation/packing helpers copied from the BS1 port (2026-12-03)."""

import hashlib, re, struct, subprocess, tempfile, zlib

from pathlib import Path

MAGIC = b"BS10SHL3"
VERSION = 3

def fnv1a64(data, h=1469598103934665603):
    for b in data:
        h = ((h ^ b) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h

def name_key(name):
    """FNV-1a 64 of an engine cache name in lower case (r10_shaderlib.c r10_name_key; FString compares ignore case)."""
    return fnv1a64(name.lower().encode("latin-1"))

def dxbc_chunks(blob):
    if blob[:4] != b"DXBC":
        raise ValueError("not a DXBC container")
    count, = struct.unpack_from("<I", blob, 28)
    chunks = {}
    for i in range(count):
        at, = struct.unpack_from("<I", blob, 32 + 4 * i)
        fourcc, size = blob[at:at + 4], struct.unpack_from("<I", blob, at + 4)[0]
        chunks.setdefault(fourcc, blob[at + 8:at + 8 + size])
    return chunks

INTERFACE_CHUNKS = (b"RDEF", b"ISGN", b"OSGN")

def interface(blob):
    """What the engine reads of a program through D3D10ReflectShader and CreateInputLayout, without the code: the
    version token of SHDR, then the RDEF, ISGN and OSGN chunks unchanged in a container of the DXBC layout with the
    magic BSIF (r10_shaderlib.h)."""
    chunks = dxbc_chunks(blob)
    code = chunks.get(b"SHDR") or chunks.get(b"SHEX")
    version = struct.unpack_from("<I", code, 0)[0] if code else 0
    kept = [(c, chunks[c]) for c in INTERFACE_CHUNKS if c in chunks]
    out = bytearray(b"BSIF" + struct.pack("<I", version) + b"\0" * 20 + struct.pack("<I", len(kept)))
    out += b"\0" * (4 * len(kept))
    for i, (fourcc, data) in enumerate(kept):
        struct.pack_into("<I", out, 32 + 4 * i, len(out))
        out += fourcc + struct.pack("<I", len(data)) + data + b"\0" * (-len(data) % 4)
    return bytes(out)

def program_type(blob):
    count, = struct.unpack_from("<I", blob, 28)
    for i in range(count):
        at, = struct.unpack_from("<I", blob, 32 + 4 * i)
        if blob[at:at + 4] in (b"SHEX", b"SHDR"):
            return struct.unpack_from("<I", blob, at + 8)[0] >> 16
    raise ValueError("DXBC without SHEX/SHDR")

def glslc_one(args):
    index, text, stage = args
    with tempfile.TemporaryDirectory(dir=WORK) as tmp:
        source = Path(tmp) / ("s." + stage)
        source.write_text(text, encoding="utf-8", newline="\n")
        out = Path(tmp) / "s.spv"
        done = subprocess.run([str(SHADER_TOOLS / "glslc.exe"), "--target-env=vulkan1.0", "-O", "-fshader-stage=" + stage,
                               str(source), "-o", str(out)], capture_output=True, text=True)
        if done.returncode:
            return index, None, done.stderr[-3000:]
        return index, out.read_bytes(), None

VARYING = re.compile(r"^layout\(location = (\d+)\) (invariant )?(/\*@Q\d+@\*/)?(in|out) (float|vec2|vec3|vec4|int|ivec2|ivec3|ivec4|uint|uvec2|uvec3|uvec4) (\w+);$")

WIDE = {"float": ("vec4", "x"), "vec2": ("vec4", "xy"), "vec3": ("vec4", "xyz"), "vec4": ("vec4", ""),
        "int": ("ivec4", "x"), "ivec2": ("ivec4", "xy"), "ivec3": ("ivec4", "xyz"), "ivec4": ("ivec4", ""),
        "uint": ("uvec4", "x"), "uvec2": ("uvec4", "xy"), "uvec3": ("uvec4", "xyz"), "uvec4": ("uvec4", "")}

def es_fixup(text, pixel):
    """OpenGL ES links a vertex output and a fragment input only when their types match exactly and
    neither or both are invariant; DXVK declares each register with the components its stage uses.
    Every varying becomes a four-component variable (a #define keeps SPIRV-Cross' name for the
    components), invariance moves to gl_Position, and `index = 0` (no dual-source blending) goes."""
    out = []
    for line in text.split("\n"):
        m = VARYING.match(line)
        if m and ((pixel and m.group(4) == "in") or (not pixel and m.group(4) == "out")):
            location, direction, kind, name = m.group(1), m.group(4), m.group(5), m.group(6)
            wide, swizzle = WIDE[kind]
            flat = "flat " if wide != "vec4" else ""
            if swizzle:
                out.append("layout(location = %s) %s%s %s bs_%s;" % (location, flat, direction, wide, name))
                out.append("#define %s bs_%s.%s" % (name, name, swizzle))
            else:
                out.append("layout(location = %s) %s%s %s %s;" % (location, flat, direction, wide, name))
            continue
        if line.startswith("layout(location = ") and ", index = 0)" in line:
            line = line.replace(", index = 0)", ")")
        out.append(line)
        if not pixel and line.startswith("#version"):
            pass
    text = "\n".join(out)
    if not pixel:
        # After the extension lines: GLSL ES wants #extension before any declaration.
        lines = text.split("\n")
        at = max(i for i, l in enumerate(lines) if l.startswith("#version") or l.startswith("#extension")) + 1
        lines.insert(at, "invariant gl_Position;")
        text = "\n".join(lines)
    return text

ES_CB0 = re.compile(r"layout\(binding = (?:0|16), std140\) uniform (bs_(?:vs|ps)_cb0)\s*"
                    r"\{\s*vec4 m\[(\d+)\];\s*\}\s*cb0;")

ES_CLIP_ARRAY = re.compile(r"^out float gl_ClipDistance\[(\d+)\];$", re.MULTILINE)

ES_CLIP_RESERVED = re.compile(r"\b(bs_unclipped_main|bs_clip_test|bs_clip_distances(?:_hi)?|bs_link_reg\d+)\b")

ES_LINK_REGISTER = re.compile(r"^layout\(location = (\d+)\) ((?:\w+ )*?)(in|out) ((?:\w+ )+)(\w+);$", re.MULTILINE)

def es_cb0_variant(text):
    block = ES_CB0.search(text)
    if not block:
        return text, 0

    name, size = block.group(1), int(block.group(2)) * 16
    body = text[block.end():]
    chars = list(body)
    for access in re.finditer(r"cb0\.m\[", body):
        depth = 1
        end = access.end()
        while end < len(body) and depth:
            depth += (body[end] == "[") - (body[end] == "]")
            end += 1
        if depth:
            raise ValueError("Unterminated GLSL constant-buffer index")
        chars[access.start():access.end()] = "bs_c0("
        chars[end - 1] = ")"
    declaration = (f"#ifdef BS_CB0_TEXTURE\n"
                   f"layout(binding = BS_CB0_UNIT) uniform highp usamplerBuffer {name}_data;\n"
                   f"highp vec4 bs_c0(int i) {{ return uintBitsToFloat(texelFetch({name}_data, i)); }}\n"
                   f"#else\n{block.group()}\n#define bs_c0(i) cb0.m[i]\n#endif\n")
    return text[:block.start()] + declaration + "".join(chars), size

def es_link_by_name(body, direction):
    """Some ES drivers overlap an implicit varying with an explicitly located register.
    Match every interstage register by name in the fallback, keeping attributes and color outputs explicit."""
    def link(m):
        location, qualifiers, io, kind, original = m.groups()
        if io != direction:
            return m[0]
        name = f"bs_link_reg{location}"
        return f"{qualifiers}{io} {kind}{name};\n#define {original} {name}"
    return ES_LINK_REGISTER.sub(link, body)

def es_clip_fallback(text, declared, clip_count):
    """Every clip-writing VS in the pack shares one smooth FS interface."""
    if not 1 <= declared <= clip_count <= 8:
        raise ValueError(f"Invalid clip distance count {declared} (library {clip_count})")
    body = text.split("\n", 1)[1]  # compile_game_shader supplies the version
    body = es_link_by_name(body, "out")
    body = re.sub(r"^#extension GL_EXT_clip_cull_distance[^\n]*\n", "", body, flags=re.MULTILINE)
    outputs, inputs, checks, lanes = [], [], [], []
    for first, name in ((0, "bs_clip_distances"), (4, "bs_clip_distances_hi")):
        width = min(4, clip_count - first)
        if width <= 0:
            break
        kind = "float" if width == 1 else f"vec{width}"
        outputs.append(f"out highp {kind} {name};")
        inputs.append(f"in highp {kind} {name};")
        checks.append(f"{name} < 0.0" if width == 1 else f"any(lessThan({name}, {kind}(0.0)))")
        lanes.extend([name] if width == 1 else [f"{name}[{i}]" for i in range(width)])
    body = ES_CLIP_ARRAY.sub("\n".join(outputs), body)
    writes = set()

    def redirect(match):
        index = int(match[1])
        if index >= declared:
            raise ValueError(f"Clip write {index} outside declaration [{declared}]")
        writes.add(index)
        return lanes[index]

    body = re.sub(r"\bgl_ClipDistance\[(\d+)\](?=\s*=)", redirect, body)
    if not writes or "gl_ClipDistance" in body:
        raise ValueError("Unrecognized SPIRV-Cross clip distance write")
    missing = [f"    {lane} = 0.0;" for i, lane in enumerate(lanes) if i not in writes]
    if missing:  # a shorter or sparse VS must never clip on an unassigned plane
        body, n = re.subn(r"(\bvoid main\(\)\s*\{)", r"\1\n" + "\n".join(missing), body)
        if n != 1:
            raise ValueError("Missing GLSL main for clip distance initialization")
    helper = "\n".join(inputs + ["void bs_clip_test() { if (" + " || ".join(checks) + ") discard; }"])
    # Keep the ordinary GLSL prefix byte-identical. r10_gles.c selects the pieces at stage compilation.
    return "\n#if 0 // BS_CLIP_FALLBACK\n" + helper + "\n// BS_CLIP_VERTEX\n" + body + "\n#endif\n"

def es_device_variants(text, clip_count=None, pixel=False):
    """Prepare the clip and constant-buffer variants without rewriting GLSL on the phone."""
    collision = ES_CLIP_RESERVED.search(text)
    if collision:
        raise ValueError("Reserved clip fallback identifier: " + collision[0])
    text, size = es_cb0_variant(text)
    lines = []
    fallback = ""
    for line in text.split("\n"):
        statement = line.lstrip()
        if statement.startswith("out float gl_ClipDistance["):
            declared = int(ES_CLIP_ARRAY.fullmatch(statement)[1])
            fallback = es_clip_fallback(text, declared, declared if clip_count is None else clip_count)
            continue  # Adreno rejects the redeclaration of the built-in.
        if statement.startswith(("#extension GL_EXT_clip_cull_distance", "gl_ClipDistance[")):
            lines.extend(("#ifdef BS_CLIP_DISTANCE", line, "#endif"))
        else:
            lines.append(line)
    original = "\n".join(lines)
    if pixel:
        body = original.partition("\n")[2]
        fragment = es_link_by_name(body, "in")
        if fragment != body:
            fallback = "\n#if 0 // BS_CLIP_FRAGMENT\n" + fragment + "\n#endif\n"
    return original + fallback, size

def vk_fixup(text, pixel):
    """Vulkan 1.1 without maintenance4 forbids a vertex output with more components than the fragment
    input it feeds (VUID-RuntimeSpirv-maintenance4-06817; the Adreno driver then rasterizes nothing),
    and DXVK declares each register with the components its stage uses.  As for OpenGL ES, every
    varying becomes a vec4 and a #define keeps SPIRV-Cross' name for the components."""
    out = []
    for line in text.split("\n"):
        m = VK_VARYING.match(line)
        if m and ((pixel and m.group(3) == "in") or (not pixel and m.group(3) == "out")):
            location, invariant, direction, kind, name = m.groups()
            wide, swizzle = WIDE[kind]
            if swizzle:
                out.append("layout(location = %s) %s%s %s bs_%s;" % (location, invariant or "", direction, wide, name))
                out.append("#define %s bs_%s.%s" % (name, name, swizzle))
                continue
        out.append(line)
    return "\n".join(out)

def strip_clip(text):
    """The same shader without SV_ClipDistance (drivers without clip distances): the clip plane
    output is dropped, everything else is unchanged."""
    out = []
    for line in text.split("\n"):
        s = line.strip()
        if s.startswith("#extension GL_EXT_clip_cull_distance") or s.startswith("out float gl_ClipDistance["):
            continue
        if s.startswith("gl_ClipDistance["):
            continue
        out.append(line)
    return "\n".join(out)

HEADER_SIZE, SHADER_SIZE, MATERIAL_SIZE, KEY_SIZE = 64, 128, 32, 16

def pack(rows, materials, records, requests, key_inputs, *, version=VERSION, clip_count_override=None):
    """Layout of android/render10/r10_shaderlib.h: Header, Shader[] sorted by (DXBC hash, size), Material[] sorted
    by (name key, GUID), Record[] and Request[] sorted by key, then the data area (offsets from the start).

    rows: translated programs, each with "sha" (SHA-256 of its DXBC) and "interface"; materials: (name, GUID words,
    time stamp, sha); records: (record key, sha, time stamp); requests: (request key, sha)."""
    if version not in (2, VERSION):
        raise ValueError(f"Unsupported shader library version {version}")
    rows = sorted(rows, key=lambda r: (int(r["hash"], 16), r["size"]))
    index = {r["sha"]: i for i, r in enumerate(rows)}
    material_rows = sorted({(name_key(n), words, ts, index[s]) for n, words, ts, s in materials})
    by_identity = {}
    for key, words, ts, shader in material_rows:
        if by_identity.setdefault((key, words), (ts, shader)) != (ts, shader):
            raise ValueError("two programs for one cache identity %016x" % key)
    record_rows = sorted({(k, index[s], ts) for k, s, ts in records})
    request_rows = sorted({(k, index[s]) for k, s in requests})
    for table in (record_rows, request_rows):
        keys = [row[0] for row in table]
        if len(keys) != len(set(keys)):
            raise ValueError("a key names two programs")
    data_base = HEADER_SIZE + len(rows) * SHADER_SIZE + len(material_rows) * MATERIAL_SIZE
    data_base += (len(record_rows) + len(request_rows)) * KEY_SIZE
    data_base += -data_base % 16
    blob = bytearray()

    stored = {}

    def put(data):
        digest = hashlib.sha256(data).digest()
        if digest in stored:
            return stored[digest]
        while len(blob) % 4:
            blob.append(0)
        at = data_base + len(blob)
        blob.extend(data)
        stored[digest] = at
        return at

    def packed(data):
        if not data:
            return 0, 0, 0
        z = zlib.compress(data, 9)
        return put(z), len(z), len(data)

    clip_count = max((int(ES_CLIP_ARRAY.search(r["es"])[1]) for r in rows
                      if version >= 3 and r["type"] == 1 and r["clip_distance"]), default=0)
    if clip_count_override is not None:
        if clip_count_override < clip_count:
            raise ValueError('clip override is below required count')
        clip_count = clip_count_override
    shader_table = bytearray()
    for r in rows:
        if r["type"] not in (0, 1):
            raise ValueError("program %s is neither a pixel nor a vertex shader" % r["hash"])
        bindings = b"".join(struct.pack("<III", *b) for b in r["bindings"])
        combined = b"".join(struct.pack("<Bbbx", *c) for c in r["combined"])
        ubos = b"".join(struct.pack("<BB", *u) for u in r["ubos"])
        icb = bytes.fromhex(r["icb"])
        b_off = put(bindings)
        c_off = put(combined)
        u_off = put(ubos)
        i_off = put(icb) if icb else 0
        s_off, s_size, s_raw = packed(r["spirv"])
        n_off, n_size, n_raw = packed(r.get("spirv_noclip") or b"")
        es, es_cb0_bytes = es_device_variants(r["es"], clip_count, r["type"] == 0) if version >= 3 else (r["es"], 0)
        e_off, e_size, e_raw = packed(es.encode())
        f_off, f_size, f_raw = packed(r["interface"])
        flags = (1 if r["push_constants"] else 0) | (2 if r["clip_distance"] else 0)
        if version >= 3 and r["type"] == 1 and "gl_VertexID" in es:
            flags |= 4
        shader_table += struct.pack("<QI16sBBHII22I",
                                    int(r["hash"], 16), r["size"], bytes.fromhex(r["checksum"]), r["type"], flags,
                                    len(r["combined"]), r["input_mask"], r["output_mask"],
                                    b_off, len(r["bindings"]), c_off, u_off, len(r["ubos"]), i_off, len(icb),
                                    s_off, s_size, s_raw, n_off, n_size, n_raw, e_off, e_size, e_raw,
                                    f_off, f_size, f_raw, es_cb0_bytes, 0, 0)
    assert len(shader_table) == len(rows) * SHADER_SIZE, len(shader_table)
    material_table = b"".join(struct.pack("<Q4III", key, *words, ts, shader) for key, words, ts, shader in material_rows)
    record_table = b"".join(struct.pack("<QII", key, shader, ts) for key, shader, ts in record_rows)
    request_table = b"".join(struct.pack("<QII", key, shader, 0) for key, shader in request_rows)
    while len(blob) % 16:
        blob.append(0)
    tables = bytes(shader_table) + material_table + record_table + request_table
    library_key = int(hashlib.sha256(key_inputs + tables + bytes(blob)).hexdigest()[:16], 16)
    total = data_base + len(blob)
    at_materials = HEADER_SIZE + len(shader_table)
    at_records = at_materials + len(material_table)
    at_requests = at_records + len(record_table)
    magic = MAGIC if version == VERSION else b"BS10SHL2"
    header = struct.pack("<8sIIIIIIIIIIQII", magic, version, len(rows), HEADER_SIZE, len(material_rows), at_materials,
                         len(record_rows), at_records, len(request_rows), at_requests, data_base, library_key, total, 0)
    assert len(header) == HEADER_SIZE, len(header)
    out = header + tables
    out += b"\0" * (data_base - len(out))
    sizes = {"materials": len(material_rows), "records": len(record_rows), "requests": len(request_rows),
             "interface_bytes": sum(len(r["interface"]) for r in rows)}
    return out + bytes(blob), library_key, sizes

VK_VARYING = re.compile(r"^layout\(location = (\d+)\) (invariant )?(in|out) (float|vec2|vec3|vec4) (\w+);$")
