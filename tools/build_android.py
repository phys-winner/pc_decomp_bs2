"""Compile statically lifted BioShock code and the Win32 host for ARM64."""
import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
import hashlib
import json
import lzma
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import zlib

ROOT = Path(__file__).resolve().parents[1]
BASE_PORT = ROOT   # third-party sources are the Git submodules in reference/

def input_key(path):
    """Repository inputs use relative names; anything outside the repository keeps its absolute name."""
    try: return path.relative_to(ROOT).as_posix()
    except ValueError: return path.resolve().as_posix()

def dependency_input(relative):
    path = Path(relative)
    return (BASE_PORT if path.parts and path.parts[0] == "reference" else ROOT) / path

SDK = Path(os.environ.get("ANDROID_SDK_ROOT", Path.home() / "AppData/Local/Android/Sdk"))
LAUNCHER = next((path.resolve() for path in (Path(os.environ["PORT_LAUNCHER"]) if os.environ.get("PORT_LAUNCHER") else None,
                                              ROOT / "launcher")
                 if path is not None and (path / "tools/launcher.py").is_file()), None)
LAUNCHER_HEADERS = ("panvk_identity.h", "replacements/crash_marker.h", "replacements/crc32_ieee.h",
                    "replacements/renderer_failure.h", "replacements/vulkan_driver.h")
# BioShock renders with its Direct3D 10 renderer on android/render10; the Direct3D 9 renderers (the port's
# GLES layer, the DXVK adapter, MojoShader) are in the BioShock 1 port.


def sha(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


DEFAULT_PGO = ROOT / "config/pgo/bs2-pixel-mixed.profdata.xz"


def default_pgo_profile(compressed=DEFAULT_PGO, cache=None):
    """Unpack the committed release profile (xz) once into the build cache, keyed by its hash."""
    if not compressed.is_file():
        return None
    digest = sha(compressed)
    cache = cache or ROOT / "build/android/pgo"
    unpacked = cache / f"{compressed.name.removesuffix('.xz')}.{digest[:16]}"
    if not unpacked.is_file():
        cache.mkdir(parents=True, exist_ok=True)
        partial = unpacked.with_name(unpacked.name + ".part")
        with lzma.open(compressed) as source, partial.open("wb") as target:
            shutil.copyfileobj(source, target, 1 << 20)
        os.replace(partial, unpacked)
    return unpacked


def resolve_pgo(args, default=default_pgo_profile):
    """Release builds use the committed profile unless --pgo-gen, --pgo-use or --no-pgo says otherwise."""
    if args.no_pgo:
        return None
    if args.pgo_gen or args.pgo_use is not None:
        return args.pgo_use
    return default()


def profile_cache_input(profile):
    """Hash PGO contents once per build, before any objects can be reused."""
    if profile is None:
        return b""
    try:
        return b"\0pgo-sha256\0" + bytes.fromhex(sha(profile))
    except OSError as error:
        raise ValueError(f"Cannot read PGO profile {profile}: {error}") from error


def object_cache_key(base_digest, source_bytes, flags, extra=b"", profile_input=b""):
    """Keep the historical key byte-for-byte when no profile is used."""
    return hashlib.sha256(base_digest + source_bytes + json.dumps(flags).encode()
                          + extra + profile_input).hexdigest()


def lifted_headers(source, generated):
    """Quoted generated includes only; runtime headers are tracked separately.

    Supplemental lifts add a header for their new source. Unrelated original
    bodies must not be recompiled just because that new header exists.
    """
    found, pending, visited = set(), [source], set()
    while pending:
        current = pending.pop()
        if current in visited:
            continue
        visited.add(current)
        for name in re.findall(r'^\s*#\s*include\s*"([^"\n]+)"', current.read_text(), re.M):
            header = next((candidate for folder in (current.parent, ROOT / "android/runtime", ROOT / "android/host", generated)
                           if (candidate := folder / name).is_file()), None)
            if header is None:
                raise ValueError(f"Missing quoted lifted include {name}: {current}")
            if header.is_relative_to(generated):
                found.add(header)
                pending.append(header)
    return sorted(found)


def launcher_native_inputs():
    return {name: sha(LAUNCHER / "native" / name) for name in LAUNCHER_HEADERS}


def x87_analysis_input(generated, lifted):
    """Identity of the CFG policy, checked table metadata, images and sources."""
    sys.path.insert(0, str(ROOT / "tools"))
    import x87_locals
    inputs = hashlib.sha256((ROOT / "tools/x87_locals.py").read_bytes())
    inputs.update((ROOT / "config/modules.json").read_bytes())
    inputs.update(b"bounded-tables=" + str(int(x87_locals.bounded_tables_enabled())).encode())
    for image in sorted((generated / "input").glob("*")):
        if image.is_file():
            inputs.update(image.name.encode())
            inputs.update(bytes.fromhex(sha(image)))
    for source in lifted:
        inputs.update(source.relative_to(ROOT).as_posix().encode())
        inputs.update(hashlib.sha256(source.read_bytes()).digest())
    return inputs.hexdigest()


def x87_sources(generated, lifted, folder):
    """Generated sources with their x87 stack in C locals (tools/x87_locals.py).

    The plan is recomputed whenever a generated source or the tool changes;
    each rewritten source is compiled from `folder` (the original file stays
    untouched). Returns {original: rewritten copy} plus the plan's receipt.
    The object cache hashes these rewritten bytes, including on legacy reuse.
    """
    sys.path.insert(0, str(ROOT / "tools"))
    import x87_locals
    inputs = x87_analysis_input(generated, lifted)
    stamp = x87_locals.OUT_DIR / "x87.stamp"
    # Standalone analysis can replace the plan without updating this stamp.
    # Authenticate both the requested inputs and the actual cached bytes.
    if (not x87_locals.X87_JSON.is_file() or not stamp.is_file()
            or stamp.read_text().split() != [inputs, sha(x87_locals.X87_JSON)]):
        x87_locals.analyse()
        stamp.write_text(inputs + "\n" + sha(x87_locals.X87_JSON) + "\n")
    plan = x87_locals.Plan(x87_locals.X87_JSON)
    mapping = {}
    for source in lifted:
        if source == generated / "dispatch.c":
            continue
        text = source.read_bytes()
        rewritten = x87_locals.apply_x87(text, plan)
        if rewritten == text:
            continue
        target = folder / source.relative_to(generated)
        target.parent.mkdir(parents=True, exist_ok=True)
        if not target.is_file() or target.read_bytes() != rewritten:
            target.write_bytes(rewritten)
        mapping[source] = target
    return mapping, {"plan_sha256": sha(x87_locals.X87_JSON), "inputs_sha256": inputs,
                     "bounded_tables": x87_locals.bounded_tables_enabled(),
                     "tool_sha256": sha(ROOT / "tools/x87_locals.py"), "sources": len(mapping),
                     "bodies": dict(sorted(plan.stats.items()))}


VK_SHADERS = ROOT / "build/render10/r10_vk_shaders.h"
SHADER_TOOLS = Path(os.environ.get("ANDROID_NDK_HOME", SDK / "ndk/30.0.16248370")) / "shader-tools/windows-x86_64"


FSR1_HEADER = BASE_PORT / "reference/fsr1/ffx-fsr/ffx_fsr1.h"

# The helpers of AMD's ffx_a.h that the float EASU/RCAS kernels of ffx_fsr1.h use.
FSR1_PREAMBLE = r"""#define AP1 bool
#define AF1 float
#define AF2 vec2
#define AF3 vec3
#define AF4 vec4
#define AU1 uint
#define AU2 uvec2
#define AU4 uvec4
#define ASU2 ivec2
#define AF1_(x) float(x)
#define AF2_(x) vec2(x)
#define AF3_(x) vec3(x)
#define AF4_(x) vec4(x)
#define AF1_AU1(x) uintBitsToFloat(AU1(x))
#define AF2_AU2(x) uintBitsToFloat(AU2(x))
float ASatF1(float x) { return clamp(x, 0.0, 1.0); }
float ARcpF1(float x) { return 1.0 / x; }
float AMax3F1(float x, float y, float z) { return max(x, max(y, z)); }
vec3 AMax3F3(vec3 x, vec3 y, vec3 z) { return max(x, max(y, z)); }
float AMin3F1(float x, float y, float z) { return min(x, min(y, z)); }
vec3 AMin3F3(vec3 x, vec3 y, vec3 z) { return min(x, min(y, z)); }
float APrxLoRcpF1(float a) { return uintBitsToFloat(uint(0x7ef07ebb) - floatBitsToUint(a)); }
float APrxLoRsqF1(float a) { return uintBitsToFloat(uint(0x5f347d74) - (floatBitsToUint(a) >> uint(1))); }
float APrxMedRcpF1(float a) { float b = uintBitsToFloat(uint(0x7ef19fff) - floatBitsToUint(a)); return b * (-b * a + 2.0); }
"""


# The half helpers of ffx_a.h for FSR_EASU_H (explicit 16-bit types: Vulkan shaderFloat16 + shaderInt16).
FSR1_HALF_PREAMBLE = r"""#extension GL_EXT_shader_explicit_arithmetic_types_float16 : require
#extension GL_EXT_shader_explicit_arithmetic_types_int16 : require
#define AH1 float16_t
#define AH2 f16vec2
#define AH3 f16vec3
#define AH4 f16vec4
#define AH1_(x) float16_t(x)
#define AH2_(x) f16vec2(x)
#define AH3_(x) f16vec3(x)
#define AH4_(x) f16vec4(x)
float16_t ARcpH1(float16_t x) { return float16_t(1.0) / x; }
f16vec2 ARcpH2(f16vec2 x) { return f16vec2(1.0) / x; }
f16vec2 ASatH2(f16vec2 x) { return clamp(x, f16vec2(0.0), f16vec2(1.0)); }
float16_t APrxLoRcpH1(float16_t a) { return uint16BitsToFloat16(uint16_t(0x7784) - float16BitsToUint16(a)); }
float16_t APrxLoRsqH1(float16_t a) { return uint16BitsToFloat16(uint16_t(0x59a3) - (float16BitsToUint16(a) >> uint16_t(1))); }
"""


def fsr1_easu_half():
    """FSR_EASU_H of ffx_fsr1.h (positions in fp32, the filter in fp16) for the Vulkan backend."""
    source = FSR1_HEADER.read_text(encoding="utf-8")
    start = source.index("#if defined(A_GPU)&&defined(A_HALF)&&defined(FSR_EASU_H)")
    block = source[start:]
    block = block[len("#if defined(A_GPU)&&defined(A_HALF)&&defined(FSR_EASU_H)"):block.index("\n#endif", block.index("void FsrEasuH("))]
    head = ("#version 450\n" + FSR1_HALF_PREAMBLE.split("\n", 2)[0] + "\n" + FSR1_HALF_PREAMBLE.split("\n", 2)[1] + "\n"
            "layout(push_constant) uniform Fsr { uvec4 con0, con1, con2, con3; } pc;\n"
            "layout(set = 0, binding = 0) uniform sampler2D src;\nlayout(location = 0) out vec4 color;\n")
    return (head + FSR1_PREAMBLE + FSR1_HALF_PREAMBLE.split("\n", 2)[2] +
            "AH4 FsrEasuRH(AF2 p) { return AH4(textureGather(src, p, 0)); }\n"
            "AH4 FsrEasuGH(AF2 p) { return AH4(textureGather(src, p, 1)); }\n"
            "AH4 FsrEasuBH(AF2 p) { return AH4(textureGather(src, p, 2)); }\n" + block +
            "\nvoid main() {\n    AH3 c;\n    FsrEasuH(c, AU2(gl_FragCoord.xy), pc.con0, pc.con1, pc.con2, pc.con3);\n"
            "    color = vec4(vec3(c), 1.0);\n}\n")


# Measured slower than textureGather on Adreno 618 (16.2 vs 10.0 ms at 2400x1080), kept for other GPUs.
# EASU's input callbacks as four texel fetches per 2x2 footprint, shared by the R, G and B callbacks of the
# same position (FsrEasuF asks R, G and B of each footprint in a row): 16 reads per pixel instead of 12 gathers
# of 4.  The footprint is clamped to the scene's region (its last texel in con3.zw), so the upscale never reads
# the back buffer beyond the scene.
EASU_FETCH = r"""ivec2 easu_base = ivec2(-65536);
vec4 easu_t00, easu_t10, easu_t01, easu_t11;
void easu_fetch(vec2 p) {
    ivec2 last = ivec2(CON3.zw);
    ivec2 b = ivec2(floor(p * vec2(textureSize(src, 0)) - 0.5));
    if (b == easu_base) return;
    easu_base = b;
    ivec2 b0 = clamp(b, ivec2(0), last), b1 = clamp(b + ivec2(1), ivec2(0), last);
    easu_t00 = texelFetch(src, b0, 0);
    easu_t10 = texelFetch(src, ivec2(b1.x, b0.y), 0);
    easu_t01 = texelFetch(src, ivec2(b0.x, b1.y), 0);
    easu_t11 = texelFetch(src, b1, 0);
}
/* textureGather order: (i0,j1), (i1,j1), (i1,j0), (i0,j0) */
AF4 FsrEasuRF(AF2 p) { easu_fetch(p); return AF4(easu_t01.r, easu_t11.r, easu_t10.r, easu_t00.r); }
AF4 FsrEasuGF(AF2 p) { easu_fetch(p); return AF4(easu_t01.g, easu_t11.g, easu_t10.g, easu_t00.g); }
AF4 FsrEasuBF(AF2 p) { easu_fetch(p); return AF4(easu_t01.b, easu_t11.b, easu_t10.b, easu_t00.b); }
"""


def fsr1_shaders():
    """GLSL of AMD FSR1 (MIT, reference/fsr1) for the native renderer: EASU and RCAS fragment shaders as
    (vulkan_easu, vulkan_rcas, es_easu, es_rcas).  The source image is binding 0; the constants of
    FsrEasuCon/FsrRcasCon are push constants on Vulkan and uniforms on OpenGL ES."""
    source = FSR1_HEADER.read_text(encoding="utf-8")
    easu = source.split("#if defined(A_GPU)&&defined(FSR_EASU_F)")[1].split("#endif")[0]
    rcas = source.split("#if defined(A_GPU)&&defined(FSR_RCAS_F)")[1].split("/" * 128)[0].rsplit("#endif", 1)[0]
    heads = {
        "vk": ("#version 450\nlayout(push_constant) uniform Fsr { uvec4 con0, con1, con2, con3; } pc;\n"
               "layout(set = 0, binding = 0) uniform sampler2D src;\nlayout(location = 0) out vec4 color;\n"),
        "es": ("#version 320 es\nprecision highp float;\nprecision highp int;\nprecision highp sampler2D;\n"
               "uniform uvec4 con0, con1, con2, con3;\nuniform sampler2D src;\nlayout(location = 0) out vec4 color;\n"),
    }
    cons = {"vk": "pc.con0, pc.con1, pc.con2, pc.con3", "es": "con0, con1, con2, con3"}
    out = {}
    for api, head in heads.items():
        out[(api, "easu")] = (head + FSR1_PREAMBLE +
            "AF4 FsrEasuRF(AF2 p) { return textureGather(src, p, 0); }\n"
            "AF4 FsrEasuGF(AF2 p) { return textureGather(src, p, 1); }\n"
            "AF4 FsrEasuBF(AF2 p) { return textureGather(src, p, 2); }\n" + easu +
            "\nvoid main() {\n    AF3 c;\n    FsrEasuF(c, AU2(gl_FragCoord.xy), %s);\n    color = AF4(c, 1.0);\n}\n" % cons[api])
        out[(api, "rcas")] = (head + FSR1_PREAMBLE + "#define FSR_RCAS_LIMIT (0.25-(1.0/16.0))\n" +
            "AF4 FsrRcasLoadF(ASU2 p) { return texelFetch(src, p, 0); }\n"
            "void FsrRcasInputF(inout AF1 r, inout AF1 g, inout AF1 b) {}\n" + rcas +
            "\nvoid main() {\n    AF1 r, g, b;\n    FsrRcasF(r, g, b, AU2(gl_FragCoord.xy), %s);\n    color = AF4(r, g, b, 1.0);\n}\n"
            % ("pc.con0" if api == "vk" else "con0"))
    return out[("vk", "easu")], out[("vk", "rcas")], out[("es", "easu")], out[("es", "rcas")]


SGSR1_SOURCE = ROOT / "android/render10/sgsr1/sgsr1_shader_mobile_edge_direction.frag"
SGSR1_SHA256 = "0863ca68eaf10909ae5cf8455fb077497f80437580aa8e291aaca7529061934d"


def sgsr1_shaders():
    """Qualcomm's Snapdragon GSR 1 (BSD-3-Clause, android/render10/sgsr1, upstream d926f074), the edge direction
    variant, for the native renderer: (Vulkan GLSL, GLSL ES).  Its bindings are replaced and its mediump arithmetic
    keeps inside the range of 16-bit floats; the algorithm and its constants stay the original's."""
    data = SGSR1_SOURCE.read_bytes()
    if hashlib.sha256(data).hexdigest() != SGSR1_SHA256:
        raise ValueError("SGSR1 source is not the pinned file: %s" % SGSR1_SOURCE)
    text = data.decode("ascii").replace("\r\n", "\n")
    body = "float fastLanczos2(float x)" + text.split("float fastLanczos2(float x)")[1]
    for old, new, count in (
            ("void main()", "void sgsr()", 1),
            ("highp vec2(", "vec2(", 3),      # no precision qualifier on a constructor after ES 3.0
            # (10.14 / sum)^2 passes the 65504 of a 16-bit float at the weakest edges, and 0 * infinity is no number:
            # the factor goes into the square, c^2 * std^2 = (c * std)^2.
            ("float std = (sumMean*sumMean);", "float std = sumMean;", 1),
            ("clamp(((c*c)*std),0.0,1.0)", "clamp((c*std)*(c*std),0.0,1.0)", 1)):
        if body.count(old) != count:
            raise ValueError("SGSR1 source changed: " + old)
        body = body.replace(old, new)
    constants = "".join(re.search(r"^#define %s .*$" % name, text, re.M)[0].rstrip() + "\n"
                        for name in ("OperationMode", "EdgeThreshold", "EdgeSharpness"))
    head = ("#version 320 es\n/* Copyright (c) 2025, Qualcomm Innovation Center, Inc. All rights reserved.\n"
            " * SPDX-License-Identifier: BSD-3-Clause */\nprecision mediump float;\nprecision highp int;\n%s"
            "layout(location = 0) out vec4 out_Target0;\nhighp vec4 in_TEXCOORD0;\n#define UseEdgeDirection\n" + constants)
    tail = "\nvoid main() {\n    in_TEXCOORD0 = vec4(gl_FragCoord.xy * OutputInfo.xy, 0.0, 0.0);\n    sgsr();\n}\n"
    vk = ("layout(push_constant) uniform Sgsr { highp vec4 ViewportInfo[1]; highp vec4 OutputInfo; };\n"
          "layout(set = 0, binding = 0) uniform mediump sampler2D ps0;\n")
    es = "uniform highp vec4 ViewportInfo[1];\nuniform highp vec4 OutputInfo;\nuniform mediump sampler2D ps0;\n"
    return head % vk + body + tail, head % es + body + tail


def c_string(text):
    """A C string literal of `text`, one source line per line."""
    return "\n".join('"%s\\n"' % line.replace("\\", "\\\\").replace('"', '\\"') for line in text.split("\n"))


def vulkan_port_shaders():
    """SPIR-V of android/render10/shaders (glslc of the NDK) as C arrays for r10_vulkan.c, and the
    FSR1 and SGSR1 passes of both native backends (SPIR-V for Vulkan, GLSL ES text for r10_gles.c)."""
    sources = [("present.vert", "r10_present_vert"), ("present.frag", "r10_present_frag"), ("debug.frag", "r10_debug_frag"),
               ("tonemap.frag", "r10_tonemap_frag"), ("present_hdr.frag", "r10_present_hdr_frag"),
               ("fsr.vert", "r10_fsr_vert")]
    folder = ROOT / "android/render10/shaders"
    digest = hashlib.sha256()
    for name, _ in sources:
        digest.update((folder / name).read_bytes())
    digest.update(FSR1_HEADER.read_bytes())
    digest.update(FSR1_PREAMBLE.encode())
    digest.update(FSR1_HALF_PREAMBLE.encode())
    digest.update(EASU_FETCH.encode())
    vk_sgsr1, es_sgsr1 = sgsr1_shaders()
    digest.update((vk_sgsr1 + es_sgsr1).encode())
    digest.update(b"vulkan1.0 with optional vulkan1.1 FP16; tonemap HDR variants")
    glslc = SHADER_TOOLS / "glslc.exe"
    digest.update(bytes.fromhex(sha(glslc)))
    stamp = "/* inputs " + digest.hexdigest() + " */"
    if VK_SHADERS.is_file() and VK_SHADERS.read_text().startswith(stamp):
        return VK_SHADERS
    rows = [stamp, "/* Generated by tools/build_android.py from android/render10/shaders, AMD FSR1 (MIT, "
            "reference/fsr1) and Qualcomm SGSR1 (BSD-3-Clause, android/render10/sgsr1); glslc of the NDK. */", "#pragma once", "#include <stdint.h>"]
    vk_easu, vk_rcas, es_easu, es_rcas = fsr1_shaders()
    work = ROOT / "build/render10/fsr1"
    work.mkdir(parents=True, exist_ok=True)
    (work / "fsr_easu.frag").write_text(vk_easu, encoding="utf-8")
    (work / "fsr_rcas.frag").write_text(vk_rcas, encoding="utf-8")
    (work / "fsr_easu_half.frag").write_text(fsr1_easu_half(), encoding="utf-8")
    (work / "sgsr1.frag").write_text(vk_sgsr1, encoding="utf-8")
    tonemap = folder / "tonemap.frag"
    defines = {"r10_tonemap_hdr_frag": ["-DHDR"], "r10_tonemap_hdr_plain_frag": ["-DHDR", "-DPLAIN"]}
    jobs = [(folder / name, symbol) for name, symbol in sources] + [(tonemap, symbol) for symbol in defines] + [(work / "fsr_easu.frag", "r10_fsr_easu_frag"),
                                                                    (work / "fsr_rcas.frag", "r10_fsr_rcas_frag"),
                                                                    (work / "fsr_easu_half.frag", "r10_fsr_easu_half_frag"),
                                                                    (work / "sgsr1.frag", "r10_sgsr1_frag")]
    for path, symbol in jobs:
        target = "1.1" if symbol == "r10_fsr_easu_half_frag" else "1.0"
        done = subprocess.run([str(glslc), "--target-env=vulkan" + target, "-O", "-mfmt=num", *defines.get(symbol, []),
                               str(path), "-o", "-"], capture_output=True, text=True)
        if done.returncode:
            raise RuntimeError("glslc %s:\n%s" % (path.name, done.stderr[-4000:]))
        rows.append("static const uint32_t %s[] = {%s};" % (symbol, done.stdout.strip().rstrip(",")))
    rows.append("static const char r10_fsr_easu_es[] =\n%s;" % c_string(es_easu))
    rows.append("static const char r10_fsr_rcas_es[] =\n%s;" % c_string(es_rcas))
    rows.append("static const char r10_sgsr1_es[] =\n%s;" % c_string(es_sgsr1))
    VK_SHADERS.parent.mkdir(parents=True, exist_ok=True)
    VK_SHADERS.write_text("\n".join(rows) + "\n")
    return VK_SHADERS


def native_dependencies(prepare=False):
    """The native libraries beside libbioshock2.so: OpenAL Soft (audio), adrenotools with Mesa Turnip
    and Mesa PanVK (the custom Vulkan drivers of the native renderer).  No DXVK."""
    # Retain verified read-only payloads; do not rebuild or write into the BS1 port.
    pinned, runtime = {}, {}

    def pin(path, expected):
        if not path.is_file() or sha(path) != expected:
            raise ValueError(f"Native dependency hash mismatch or missing file: {path}")
        pinned[path] = expected

    def library(path, expected):
        pin(path, expected)
        data = path.read_bytes()[:20]
        if data[:6] != b"\x7fELF\x02\x01" or int.from_bytes(data[18:20], "little") != 183:
            raise ValueError(f"Native runtime must be little-endian AArch64 ELF64: {path}")
        if path.name in runtime and sha(runtime[path.name]) != expected:
            raise ValueError(f"Conflicting native runtime libraries: {path.name}")
        runtime[path.name] = path

    audio_manifest = BASE_PORT / "dependencies-audio.json"
    audio = json.loads((BASE_PORT / "build/native-audio/build-receipt.json").read_text())
    pin(audio_manifest, audio["manifest_sha256"])
    pin(BASE_PORT / "tools/build_native_audio.py", audio["tool_sha256"])
    for name, expected in audio["runtime"].items():
        library(BASE_PORT / "build/native-audio/runtime" / name, expected)
    licenses = []
    for name, expected in audio["licenses"].items():
        path = BASE_PORT / "build/native-audio/licenses" / name
        pin(path, expected)
        licenses.append(path)
    turnip = json.loads((BASE_PORT / "build/turnip-runtime/build-receipt.json").read_text())
    pin(BASE_PORT / "tools/build_turnip.py", turnip["build_tool_sha256"])
    pin(BASE_PORT / "dependencies-turnip.json", turnip["input_pins_sha256"])
    for item in turnip["outputs"]:
        library(BASE_PORT / item["path"], item["sha256"])
    for item in turnip["licenses"]:
        path = BASE_PORT / item["path"]
        pin(path, item["sha256"])
        licenses.append(path)
    panvk = json.loads((BASE_PORT / "build/panvk-runtime/build-receipt.json").read_text())
    pin(BASE_PORT / "dependencies-panvk.json", panvk["manifest_sha256"])
    pin(BASE_PORT / "tools/build_panvk_runtime.py", panvk["tool_sha256"])
    for item in panvk["outputs"]:
        path = BASE_PORT / item["path"]
        if path.suffix == ".so":
            library(path, item["sha256"])
        else:
            pin(path, item["sha256"])
            licenses.append(path)
    patched = json.loads((ROOT / "dependencies-panvk.json").read_text(encoding="utf-8"))["variant"]
    pin(runtime[patched["target"]], patched["sha256"])      # the driver with the occlusion patch
    if set(runtime) != {"libopenal.so", "libc++_shared.so", "libadrenotools.so", "libhook_impl.so", "libmain_hook.so",
                        "libfile_redirect_hook.so", "libgsl_alloc_hook.so", "libut3_turnip.so",
                        "libvulkan_panfrost.so"}:
        raise ValueError("Native bundle lacks the audio runtime or a custom Vulkan driver: %s" % sorted(runtime))
    # Build-time translators of the shader library (the APK holds their output, not their code).
    for path in (BASE_PORT / "reference/dxvk/LICENSE", BASE_PORT / "reference/spirv-cross/LICENSE"):
        pinned[path] = sha(path)
    licenses.append(BASE_PORT / "reference/fsr1/license.txt")
    licenses.append(SGSR1_SOURCE.with_name("SGSR1-BSD-3-Clause.txt"))
    shaders = vulkan_port_shaders()
    pinned[shaders] = sha(shaders)
    return runtime, pinned, licenses


EXCLUDED_MODULES = {"d3dx9_33.dll"}   # the Direct3D 10 path never runs D3DX9; its imports bind to host shims

def link_shipping_library(command, out):
    """Pack relocations while preserving the ordinary link's executable code."""
    if __package__:
        from .elf_identity import _Elf
    else:
        from elf_identity import _Elf

    with tempfile.TemporaryDirectory(dir=out.parent) as temporary:
        folder = Path(temporary)
        plain = folder / "plain.so"
        packed = folder / "packed.so"
        subprocess.run([*command, "-o", str(plain)], cwd=ROOT, check=True)
        original = _Elf(plain.read_bytes())
        # APS2 shrinks .rela.dyn and removes one .dynamic tag. Keep the following
        # sections at their old page offsets so LLD places Cortex-A53 erratum
        # stubs at the same instructions and resolves GOT references identically.
        followers = ((".rela.plt", ".rela.dyn"), (".got", ".dynamic"))
        selected = plain
        if all(name in original.sections for pair in followers for name in pair):
            script = folder / "layout.ld"
            script.write_text("".join(
                f"SECTIONS {{ {name} (. + (({original.sections[name][3] % 16384} - .) & 0x3fff))"
                f" : {{ *({name}) }} }} INSERT AFTER {previous};\n"
                for name, previous in followers), encoding="ascii")
            subprocess.run([*command, "-Wl,--pack-dyn-relocs=android", "-Xlinker", "-T",
                            "-Xlinker", str(script), "-o", str(packed)], cwd=ROOT, check=True)
            candidate = _Elf(packed.read_bytes())

            def executable_sections(elf):
                return {name: (h[3] % 16384, elf.content(name)) for name, h in elf.sections.items()
                        if h[2] & 4}  # SHF_EXECINSTR

            if (len(candidate.data) < len(original.data) and
                    executable_sections(candidate) == executable_sections(original)):
                selected = packed
        selected.replace(out)
        return selected == packed


def filtered_generation(generated, out):
    """modules.inc and dispatch.c without EXCLUDED_MODULES (their lifted code is not compiled)."""
    out.mkdir(parents=True, exist_ok=True)
    specs = {row["file"]: row for row in json.loads((ROOT / "config/modules.json").read_text())["modules"]}
    excluded = [specs[name] for name in EXCLUDED_MODULES if name in specs]
    lines = [line for line in (generated / "modules.inc").read_text().splitlines()
             if not any(line.strip().startswith('{"%s"' % spec["file"]) for spec in excluded)]
    modules = "\n".join(lines) + "\n"
    ranges = []
    for spec in excluded:
        base = int(spec["base"], 16)
        data = (generated / "input" / spec["file"]).read_bytes()
        lfanew = int.from_bytes(data[0x3C:0x40], "little")
        size = int.from_bytes(data[lfanew + 0x50:lfanew + 0x54], "little")
        ranges.append((base, base + size, spec["name"]))
    rows, count = [], 0
    for line in (generated / "dispatch.c").read_text().splitlines():
        s = line.strip()
        if s.startswith("#include") and any('"%s/' % name in s for _, _, name in ranges):
            continue
        if s.startswith("{0x") and s.endswith("},"):
            va = int(s[1:s.index("u,")], 16)
            if any(lo <= va < hi for lo, hi, _ in ranges):
                continue
            count += 1
        if s.startswith("const uint32_t recomp_dispatch_count"):
            line = "const uint32_t recomp_dispatch_count = %d;" % count
        rows.append(line)
    dispatch = "\n".join(rows) + "\n"
    for name, text in (("modules.inc", modules), ("dispatch.c", dispatch)):
        target = out / name
        if not target.is_file() or target.read_text() != text:
            target.write_text(text)
    return out / "modules.inc", out / "dispatch.c", count


# Call-site seams of the lifted Direct3D 10 renderer, applied to a copy of the generated source (as the
# x87 rewrite does): (address, original emission, replacement).
# BS2 diagnostic seam: original call/flags are retained; only host logging is added.
_AUDIO_INIT_CALL = "    RECOMP_ICALL(eax); /* 0x1096B32F: call eax */\n    RECOMP_FLAGS_IN();"
SEAMS = [(0x1096B32F, _AUDIO_INIT_CALL,
          '    { extern void void_bs2_audio_init_probe(uint32_t, int); void_bs2_audio_init_probe(eax, 0); }\n' +
          _AUDIO_INIT_CALL +
          '\n    { extern void void_bs2_audio_init_probe(uint32_t, int); void_bs2_audio_init_probe(eax, 1); }')]
# BS2 UFlashMovie setup (open and resize). Only the flagged wide H/W > .58
# path reaches EFA6; jump to its own ordinary-wide path before changing any
# state. This executes the guest setters, mouse mapping and SetRes together.
_flash_setup_first = '    esp = esp - 0x14u; /* 0x10A1EDB0: sub esp, 0x14 */'
_flash_narrow = '    /* test MEM8(esi + 0x74), LO8(ebx) */ /* 0x10A1EE3F: test byte ptr [esi + 0x74], bl */'
_flash_special = '    eax = MEM32(edi); /* 0x10A1EFA6: mov eax, dword ptr [edi] */'
_flash_complete = '    ecx = MEM32(esi + 0x120); /* 0x10A1F075: mov ecx, dword ptr [esi + 0x120] */'
SEAMS += [
    (0x10A1EDB0, _flash_setup_first, '    int _bs2_flash_branch = 0;\n'
     '    { extern void void_bs2_pause_trace_flash_begin(uint32_t); void_bs2_pause_trace_flash_begin(ecx); }\n' + _flash_setup_first),
    (0x10A1EE3F, _flash_narrow, '    _bs2_flash_branch = 3;\n' + _flash_narrow),
    (0x10A1EFA6, _flash_special,
     '    { extern int void_bs2_flash_fill_enabled(void);\n'
     '      if (void_bs2_flash_fill_enabled()) { _bs2_flash_branch = 2; goto L_10A1EFFE; }\n'
     '      _bs2_flash_branch = 1; }\n' + _flash_special),
    (0x10A1F075, _flash_complete,
     '    { extern void void_bs2_flash_uniform(uint32_t); void_bs2_flash_uniform(esi); }\n'
     '    { extern void void_bs2_flash_setup_log(uint32_t, float, float, int);\n'
     '      void_bs2_flash_setup_log(esi, MEMF(esp + 0xC), MEMF(esp + 0x24), _bs2_flash_branch); }\n' + _flash_complete),
]
# After SetRes: the HUD's corner groups go to the screen edges (bioshock_flash_aspect.c).
_flash_resolved = '    esp = esp + 0x1Cu; /* 0x10A1F0C0: add esp, 0x1c */'
SEAMS.append((0x10A1F0C0, _flash_resolved, _flash_resolved + '\n    { extern void void_bs2_flash_edges(uint32_t); RECOMP_REGS_OUT(); void_bs2_flash_edges(esi); RECOMP_REGS_IN(); }'))
# gameswf loading root: Advance is on the Flash Progress runnable under its
# movie lock. Drop liveness before CleanupMovie and the root's release.
_tip_frame = '    ecx = MEM32(0x11839F74); /* 0x10C0EF40: mov ecx, dword ptr [0x11839f74] */'
_tip_destroy = '    eax = MEM32(0x11839F74); /* 0x10C0EB3E: mov eax, dword ptr [0x11839f74] */'
SEAMS += [
    (0x10C0EF40, _tip_frame, '    { extern void void_bs2_loading_tip_frame(uint32_t); RECOMP_REGS_OUT(); void_bs2_loading_tip_frame(MEM32(0x11839F74)); RECOMP_REGS_IN(); }\n' + _tip_frame),
    (0x10C0EB3E, _tip_destroy, '    { extern void void_bs2_loading_tip_destroy(void); void_bs2_loading_tip_destroy(); }\n' + _tip_destroy),
]
# Pause QA milestones; calls do not mutate guest registers or flags.
def _pause_mark(n):
    return '    { extern void void_bs2_pause_trace_mark(unsigned); void_bs2_pause_trace_mark(%d); }\n' % n
for _pc, _old, _before, _after in [
    (0x10A1F0BE, '    RECOMP_ICALL(ecx); /* 0x10A1F0BE: call ecx */', 0, 14),
    (0x10A33F00, '    PUSH32(esp, ebp); /* 0x10A33F00: push ebp */', 2, 0),
    (0x10AAF16E, '    RECOMP_CALL(sub_10B85190); /* 0x10AAF16E: call 0x10b85190 */', 3, 0),
    (0x10AAF1AC, '    PUSH32(esp, 0); /* 0x10AAF1AC: push 0 */', 4, 0),
    (0x10AAF1BA, '    MEM32(eax + 0x38) = 1; /* 0x10AAF1BA: mov dword ptr [eax + 0x38], 1 */', 5, 0),
    (0x10AAF1F7, '    PUSH32(esp, 0); /* 0x10AAF1F7: push 0 */', 6, 0),
    (0x10A34358, '    RECOMP_ICALL(eax); /* 0x10A34358: call eax */', 7, 8),
    (0x10BF5436, '    RECOMP_ICALL(MEM32(0x114469F4)); /* 0x10BF5436: call dword ptr [0x114469f4] */', 9, 10),
    (0x10BF4BCA, '    RECOMP_ICALL(ebx); /* 0x10BF4BCA: call ebx */', 0, 11),
    (0x10BF518C, '    RECOMP_ICALL(ebx); /* 0x10BF518C: call ebx */', 0, 11),
]:
    SEAMS.append((_pc, _old, (_pause_mark(_before) if _before else '') + _old +
                  ('\n' + _pause_mark(_after).rstrip() if _after else '')))

# BS2 content worker: the taken edge means the protected async list was empty.
# Sleep only after LeaveCriticalSection and publish/restore local guest registers
# across the machine handoff. Guest flags remain in the lifted C locals.
_bs2_idle_branch = '    if (CMP_NE(_flag_a, _flag_b)) goto L_10B88942; /* 0x10B88925: jne 0x10b88942 */'
SEAMS.append((0x10B88925, _bs2_idle_branch,
    '    if (CMP_NE(_flag_a, _flag_b)) {\n'
    '        extern void void_bs2_content_idle(uint32_t);\n'
    '        RECOMP_REGS_OUT(); void_bs2_content_idle(esi); RECOMP_REGS_IN();\n'
    '        goto L_10B88942;\n'
    '    } /* 0x10B88925: jne 0x10b88942 */'))
# The same loop also spins without a sleep while its content manager is absent
# or marked busy (manager+5C); no lock is held on either edge.
for _pc, _idle_old in [
    (0x10B888ED, '    if (CMP_EQ(_flag_a, _flag_b)) goto L_10B88942; /* 0x10B888ED: je 0x10b88942 */'),
    (0x10B888F2, '    if (CMP_NE(_flag_a, _flag_b)) goto L_10B88942; /* 0x10B888F2: jne 0x10b88942 */'),
]:
    SEAMS.append((_pc, _idle_old, _idle_old.replace('goto L_10B88942;',
        '{ extern void void_bs2_content_idle(uint32_t); RECOMP_REGS_OUT(); '
        'void_bs2_content_idle(esi); RECOMP_REGS_IN(); goto L_10B88942; }')))
# Content streamer sleeps 100 ms just before it checks a suspend request.
# Keep the same deadline unless that request actually arrives while sleeping.
_bs2_stream_sleep = '    RECOMP_CALL(sub_10D0D6D0); /* 0x10B888DC: call 0x10d0d6d0 */'
SEAMS.append((0x10B888DC, _bs2_stream_sleep,
    '    { extern int void_bs2_stream_suspend_sleep(uint32_t);\n'
    '      RECOMP_FLAGS_OUT(); RECOMP_REGS_OUT();\n'
    '      int _handled = void_bs2_stream_suspend_sleep(esi);\n'
    '      RECOMP_REGS_IN(); RECOMP_FLAGS_IN();\n'
    '      if (!_handled) { ' + _bs2_stream_sleep.strip() + ' }\n'
    '    }'))
# Independent File Streaming worker idle/suspend sleep (not its Sleep(0) path).
_file_stream_sleep = '    RECOMP_CALL(sub_10D0D6D0); /* 0x10D13910: call 0x10d0d6d0 */'
SEAMS.append((0x10D13910, _file_stream_sleep,
    '    { extern int void_bs2_file_stream_suspend_sleep(uint32_t, uint32_t);\n'
    '      RECOMP_FLAGS_OUT(); RECOMP_REGS_OUT();\n'
    '      int _handled = void_bs2_file_stream_suspend_sleep(esi, MEM32(esp));\n'
    '      RECOMP_REGS_IN(); RECOMP_FLAGS_IN();\n'
    '      if (!_handled) { ' + _file_stream_sleep.strip() + ' }\n'
    '    }'))
# Suspended File Streaming loop's 0.1-ms sleep truncates to Sleep(0).
_file_stream_paused = '    RECOMP_CALL(sub_10D0D6D0); /* 0x10D1394F: call 0x10d0d6d0 */'
SEAMS.append((0x10D1394F, _file_stream_paused,
    '    { extern int void_bs2_file_stream_paused_yield(uint32_t, uint32_t);\n'
    '      RECOMP_FLAGS_OUT(); RECOMP_REGS_OUT();\n'
    '      int _handled = void_bs2_file_stream_paused_yield(esi, MEM32(esp));\n'
    '      RECOMP_REGS_IN(); RECOMP_FLAGS_IN();\n'
    '      if (!_handled) { ' + _file_stream_paused.strip() + ' }\n'
    '    }'))
# FMOD's geometry thread: Sleep(1) when its list was empty (bioshock_stream_suspend.c, BIOSHOCK_QUIET_POLLS).
_fmod_idle = '    RECOMP_CALL(sub_10F6ECBC); /* 0x10F8074F: call 0x10f6ecbc */'
SEAMS.append((0x10F8074F, _fmod_idle,
    '    { extern int void_bs2_fmod_idle(uint32_t);\n'
    '      RECOMP_FLAGS_OUT(); RECOMP_REGS_OUT();\n'
    '      int _handled = void_bs2_fmod_idle(edi);\n'
    '      RECOMP_REGS_IN(); RECOMP_FLAGS_IN();\n'
    '      if (!_handled) { ' + _fmod_idle.strip() + ' }\n'
    '    }'))
# PlayMovie's fixed 0.2 s sleep on every pause and map open (bioshock_stream_suspend.c).
_menu_sleep = '    RECOMP_CALL(sub_10D0D6D0); /* 0x10A3ADD2: call 0x10d0d6d0 */'
SEAMS.append((0x10A3ADD2, _menu_sleep,
    '    { extern int void_bs2_menu_open_sleep(void);\n'
    '      RECOMP_FLAGS_OUT(); RECOMP_REGS_OUT();\n'
    '      int _handled = void_bs2_menu_open_sleep();\n'
    '      RECOMP_REGS_IN(); RECOMP_FLAGS_IN();\n'
    '      if (!_handled) { ' + _menu_sleep.strip() + ' }\n'
    '    }'))
# Havok's broadphase job busy-waits for the other physics jobs; one guest thread runs at a time, so the loop only kept
# them from finishing (bioshock_physics_spin.c). No other loop of the lifted code only re-reads memory.
for _pc, _loop, _reg, _lowest in ((0x112709BC, 0x112709B0, 'ebx', 1), (0x111C68A9, 0x111C68A3, 'ebp', 2)):
    _spin = '    if (CMP_NE(_flag_a, _flag_b)) goto L_%08X; /* 0x%08X: jne 0x%x */' % (_loop, _pc, _loop)
    SEAMS.append((_pc, _spin, _spin.replace('goto L_%08X;' % _loop,
        '{ extern void void_bs2_physics_spin(uint32_t, uint32_t); RECOMP_REGS_OUT(); '
        'void_bs2_physics_spin(%s, %du); RECOMP_REGS_IN(); goto L_%08X; }' % (_reg, _lowest, _loop))))
# Flash movie Advance (0) / Display (1): time for the "[hitch]" lines (perf.c, void_perf_flash).
for _pc, _draw in ((0x10A1F6DB, 0), (0x10A1F11B, 1)):
    _call = '    RECOMP_ICALL(edx); /* 0x%08X: call edx */' % _pc
    _probe = '    { extern void void_perf_flash(int, int); void_perf_flash(%d, %d); }'
    SEAMS.append((_pc, _call, _probe % (_draw, 1) + '\n' + _call + '\n' + _probe % (_draw, 0)))
# Flash sprite advance: an instance whose movie definition is already gone ([[esi+0x88]+8] = 0) skips the rest of this step.
_sprite_def = '    edx = MEM32(ecx); /* 0x10D83467: mov edx, dword ptr [ecx] */'
SEAMS.append((0x10D83467, _sprite_def,
              '    if (!ecx) { extern void void_bs2_flash_orphan(uint32_t); void_bs2_flash_orphan(esi); eax = 0xFFFFFFFFu; MEM32(ebp + (-0x4)) = eax; '
              'if (!edi) goto L_10D83537; goto L_10D8351A; }\n' + _sprite_def))
# Soft sprites (mist, smoke) that the game fades where they meet a wall also fade where they meet the camera; the game
# gives their shader FadeInDistance 0, and a sprite drifting through the camera plane lit the whole screen at once.
SEAMS.append((0x10C9E584, '    _xmm[0].u64[0] = MEM32(eax + 0x1C); _xmm[0].u64[1] = 0; /* 0x10C9E584: movss xmm0, dword ptr [eax + 0x1c] */',
              '    { extern uint32_t void_bs2_sprite_near_fade(uint32_t); _xmm[0].u64[0] = void_bs2_sprite_near_fade(eax); _xmm[0].u64[1] = 0; } /* 0x10C9E584: movss xmm0, dword ptr [eax + 0x1c] */'))
# Flat translucent sheets (leaf litter on the floor) are drawn before the mist that stands over them: bioshock_sheet_sort.c.
_sheet_mode = '    /* cmp MEM32(esp + 0x64), 1 */ /* 0x10BCE842: cmp dword ptr [esp + 0x64], 1 */'
SEAMS.append((0x10BCE842, _sheet_mode,
              '    { extern int void_bs2_sheet_sort(uint32_t, uint32_t); if (void_bs2_sheet_sort(edi, MEM32(esp + 0x64))) MEM32(esp + 0x64) = 2; }\n' + _sheet_mode))
_sheet_box = '    RECOMP_CALL(sub_109463B0); /* 0x10BCE9C7: call 0x109463b0 */'
SEAMS.append((0x10BCE9C7, _sheet_box, _sheet_box + '\n    RECOMP_FLAGS_IN();\n'
              '    { extern int void_bs2_sheet_keep(uint32_t, uint32_t); if (!void_bs2_sheet_keep(edi, esp + 0x24)) { MEM32(esi + 0x4) = 0; goto L_10BCEBF6; } }'))
_sheet_order = '    PUSH32(esp, ebx); /* 0x10A50A50: push ebx */'
SEAMS.append((0x10A50A50, _sheet_order, '    { extern void void_bs2_sheet_order(uint32_t); void_bs2_sheet_order(ecx); }\n' + _sheet_order))
_sheet_root = '    eax = MEM32(esi + 0x4); /* 0x10A50A9A: mov eax, dword ptr [esi + 4] */'  # no splitting nodes: the result is complete here
SEAMS.append((0x10A50A9A, _sheet_root, '    if (!MEM32(esi + 0x4)) { extern void void_bs2_sheet_sorted(uint32_t); void_bs2_sheet_sorted(MEM32(esi + 0x8)); }\n' + _sheet_root))
_sheet_done = '    ebx = 0; /* 0x10A50AAC: xor ebx, ebx */'
SEAMS.append((0x10A50AAC, _sheet_done, '    { extern void void_bs2_sheet_sorted(uint32_t); void_bs2_sheet_sorted(edi); }\n' + _sheet_done))
# FFileManagerGroupWindows::GetSaves (10933700). If an enumerated .bsb cannot be
# opened, the original 1627 return makes 10AAE7D0 discard every other slot too.
# At 109337FA the callee has popped its arguments and no reader or local strings
# exist. 109337A0 reloads the file manager and current name offset. On a second
# failure skip straight to both index increments, leaving the success destructors
# and the final filename-array cleanup on their original paths.
_save_begin = '    MEM32(ebp + (-0x20)) = edi; /* 0x1093378D: mov dword ptr [ebp - 0x20], edi */'
_save_null = '    if (CMP_EQ(_flag_a, _flag_b)) goto L_1093391E; /* 0x109337FA: je 0x1093391e */'
_save_advance = '    eax = MEM32(ebp + (-0x20)); /* 0x109338E4: mov eax, dword ptr [ebp - 0x20] */'
SEAMS += [
    (0x1093378D, _save_begin, _save_begin + '\n    uint32_t save_retry = 0xFFFFFFFFu, save_skipped = 0;'),
    (0x109337FA, _save_null, _save_null.replace('goto L_1093391E;', """{
        extern void void_log(const char *, ...);
        uint32_t slot = MEM32(ebp - 0x20), count = MEM32(ebp - 0x18);
        if (save_retry != slot) {
            save_retry = slot;
            goto L_109337A0;
        }
        ++save_skipped;
        if (save_skipped <= 8 || save_skipped == count)
            void_log("[save-list] cannot open slot %u/%u after retry, skipped=%u", slot + 1, count, save_skipped);
        if (save_skipped == count) goto L_1093391E;
        goto L_109338E4;
    }""")),
    (0x109338E4, _save_advance, 'L_109338E4:\n' + _save_advance),
]

# The "Saving" screen: its thread stops only 3.0 s after the start time it has just stored in [esi + 0x48], and SaveGame
# waits for that thread (bioshock_stream_suspend.c void_bs2_saving_screen_start).
_saving_start = '    PUSH32(esp, ecx); /* 0x10F1E99B: push ecx */'
# The game's Bink thread gives the guest machine back after a shorter run of loop steps (threads.c void_bs2_bink_thread_start).
_bink_thread = '    PUSH32(esp, esi); /* 0x10BF4B12: push esi */'
SEAMS.append((0x10BF4B12, _bink_thread, '    { extern void void_bs2_bink_thread_start(void); void_bs2_bink_thread_start(); }\n' + _bink_thread))
# Its "is the next frame due?" loop has no pause: nap on both "not yet" edges (threads.c void_bs2_bink_idle).
for _pc in (0x10BF4B53, 0x10BF4B5E):
    _bink_wait = '    if (TEST_NZ(_flag_a, _flag_b)) goto L_10BF4C45; /* 0x%08X: jne 0x10bf4c45 */' % _pc
    SEAMS.append((_pc, _bink_wait, _bink_wait.replace('goto L_10BF4C45;',
        '{ extern void void_bs2_bink_idle(void); RECOMP_REGS_OUT(); void_bs2_bink_idle(); RECOMP_REGS_IN(); goto L_10BF4C45; }')))
# Physics rate setting (bioshock_tweaks.c void_bs2_physics_step): entry of the fixed-step loop, ecx = the physics world.
_physics = '    PUSH32(esp, esi); /* 0x10BC24B3: push esi */'
SEAMS.append((0x10BC24B3, _physics, '    { extern void void_bs2_physics_step(uint32_t); void_bs2_physics_step(ecx); }\n' + _physics))
# Worker threads of a physics world (bioshock_tweaks.c void_bs2_havok_threads).
_havok = '    ebx = MEM32(esp + 0xC); /* 0x10BC2AD7: mov ebx, dword ptr [esp + 0xc] */'
SEAMS.append((0x10BC2AD7, _havok, _havok + '\n    { extern int void_bs2_havok_threads(int); ebx = (uint32_t)void_bs2_havok_threads((int)ebx); }'))
# Scrounger fix (bioshock_tweaks.c void_bioshock_reroll_blocked): entry of UInventoryManager::CanReRoll.
_reroll = '    PUSH32(esp, 0xFFFFFFFFu); /* 0x10ED3940: push -1 */'
SEAMS.append((0x10ED3940, _reroll, '    { extern int void_bioshock_reroll_blocked(void); RECOMP_REGS_OUT(); int _no = void_bioshock_reroll_blocked(); '
              'if (_no) return; RECOMP_REGS_IN(); }\n' + _reroll))
# Scene colour copies for refracting materials (bioshock_scene_copy.c).
_scene_copy = '    RECOMP_CALL(sub_10CA0B60); /* 0x10CDC9D5: call 0x10ca0b60 */'
SEAMS.append((0x10CDC9D5, _scene_copy, '    { extern void void_bs2_scene_copy_rect(uint32_t, uint32_t); void_bs2_scene_copy_rect(MEM32(esp), ebx); }\n' + _scene_copy +
              '\n    { extern void void_bs2_scene_copy_rect(uint32_t, uint32_t); void_bs2_scene_copy_rect(0, 0); }'))
# The render thread's movie tick sleeps 5 ms when there is no new movie frame (threads.c void_bs2_bink_tick_sleep).
for _pc, _wait in ((0x10BF4CAE, 1), (0x10BF4CED, 0)):
    _tick = '    RECOMP_CALL(sub_10D0D6D0); /* 0x%08X: call 0x10d0d6d0 */' % _pc
    SEAMS.append((_pc, _tick, '    { extern float void_bs2_bink_tick_sleep(float, int); float *_s = (float *)ADDR(esp); *_s = void_bs2_bink_tick_sleep(*_s, %d); }\n' % _wait + _tick))
# The Flash tessellator works in global variables without a lock: one thread at a time (threads.c void_bs2_tess_begin).
_tess_in = '    PUSH32(esp, ebp); /* 0x10D9DF50: push ebp */'
SEAMS.append((0x10D9DF50, _tess_in, '    { extern void void_bs2_tess_begin(void); RECOMP_REGS_OUT(); void_bs2_tess_begin(); RECOMP_REGS_IN(); }\n' + _tess_in))
_tess_out = '    ebx = POP32_VAL(esp); /* 0x10D9DFB0: pop ebx */'
SEAMS.append((0x10D9DFB0, _tess_out, '    { extern void void_bs2_tess_end(void); void_bs2_tess_end(); }\n' + _tess_out))
# The loading / saving screen draws (its Tick 10F1E600) and ends (stop flag): touch controls hide meanwhile
# (bioshock_stream_suspend.c void_bs2_loading_screen).
_loading_tick = '    PUSH32(esp, ebp); /* 0x10F1E600: push ebp */'
SEAMS.append((0x10F1E600, _loading_tick, '    { extern void void_bs2_loading_screen(int); void_bs2_loading_screen(1); }\n' + _loading_tick))
_loading_end = '    MEM8(esi + 0x2C) = (uint8_t)(0); /* 0x10F1E814: mov byte ptr [esi + 0x2c], 0 */'
SEAMS.append((0x10F1E814, _loading_end, '    { extern void void_bs2_loading_screen(int); void_bs2_loading_screen(0); }\n' + _loading_end))
SEAMS.append((0x10F1E99B, _saving_start,
              '    { extern void void_bs2_saving_screen_start(uint32_t); void_bs2_saving_screen_start(esi); }\n' + _saving_start))
SEAMS += [(0x112a6cd8, '    RECOMP_ICALL(ecx); /* 0x112A6CD8: call ecx */', '    { extern void void_bs2_upload_range_begin(uint32_t, uint32_t, uint32_t);\n      extern void void_bs2_upload_range_end(void);\n      void_bs2_upload_range_begin(esi, MEM32(ebx), edi);\n      RECOMP_ICALL(ecx); /* 0x112A6CD8: call ecx */\n      void_bs2_upload_range_end(); }')]

# The glyph packer of the Flash fonts (BIOSHOCK_ATLAS_PACKER; bioshock_atlas_packer.c): its search loop starts at the point the
# host has found, and the end of a movie's fonts.
_atlas_search = '    ebx = 0; /* 0x10DA49A7: xor ebx, ebx */'
SEAMS.append((0x10DA49A7, _atlas_search, _atlas_search + '\n    { extern uint32_t void_bs2_atlas_start(uint32_t, uint32_t); RECOMP_REGS_OUT(); '
              'ebx = void_bs2_atlas_start(MEM32(ebp + 0x10), MEM32(ebp + 0x14)); }'))
_atlas_end = '    edi = MEM32(0x119B8824); /* 0x10DA54D5: mov edi, dword ptr [0x119b8824] */'
SEAMS.append((0x10DA54D5, _atlas_end, '    { extern void void_bs2_atlas_done(void); void_bs2_atlas_done(); }\n' + _atlas_end))

# The lossless pictures of a Flash movie (BIOSHOCK_SWF_INFLATE; bioshock_swf_inflate.c): the original unpacks them byte by byte.
_swf_first = '    PUSH32(esp, ebp); /* 0x10D73C90: push ebp */'
SEAMS.append((0x10D73C90, _swf_first, '    { extern int void_bs2_swf_picture(void); RECOMP_REGS_OUT(); if (void_bs2_swf_picture()) { RECOMP_REGS_IN(); return; } }\n' + _swf_first))

# Small reads from the game's files (BIOSHOCK_ARCHIVE_READ; bioshock_archive_read.c): bytes that are in the reader's buffer already are copied at the
# entry, everything else runs the original. The seams only pass arguments and jump, so both functions keep their register interface.
_archive_call = ('    PUSH32(esp, ecx); /* 0x10901FC8: push ecx */\n    PUSH32(esp, edx); /* 0x10901FC9: push edx */\n    ecx = esi; /* 0x10901FCA: mov ecx, esi */\n'
                 '    RECOMP_ICALL(eax); /* 0x10901FCC: call eax */\n    RECOMP_FLAGS_IN();\n')
SEAMS.append((0x10901FC8, _archive_call, '    { extern int void_bs2_archive_serialize(uint32_t, uint32_t, uint32_t, uint32_t); if (void_bs2_archive_serialize(eax, esi, edx, ecx)) goto L_10901FCE; }\n' +
              _archive_call + 'L_10901FCE:\n'))
_archive_read = '    PUSH32(esp, edi); /* 0x1093074F: push edi */'
SEAMS.append((0x1093074F, _archive_read, _archive_read + '\n    { extern int void_bs2_archive_read(uint32_t, uint32_t, uint32_t); '
              'if (void_bs2_archive_read(esi, MEM32(ebp + 0x8), MEM32(ebp + 0xC))) goto L_10930905; }'))
for _pc in (0x109307E7, 0x109308A6):        # the two good ends of the original: mode 2 compares here
    _archive_end = '    edi = POP32_VAL(esp); /* 0x%08X: pop edi */' % _pc
    SEAMS.append((_pc, _archive_end, '    { extern void void_bs2_archive_done(uint32_t); void_bs2_archive_done(esi); }\n' + _archive_end))

# Append if absent on a list of words, 16 at a time (BIOSHOCK_LIST_FIND; bioshock_list_find.c): a level load searches the actor list for every actor.
# The seams only pass arguments and jump, so the function keeps its register interface.
_list_loop = '    ecx = MEM32(esi); /* 0x10973733: mov ecx, dword ptr [esi] */'
SEAMS.append((0x10973733, _list_loop, _list_loop + '\n    { extern uint32_t void_bs2_list_find(uint32_t, uint32_t, uint32_t); const uint32_t at = void_bs2_list_find(ecx, ebp, edx); '
              'if (at != 0xFFFFFFFFu) { eax = at; if (at != ebp) goto L_109737B3; goto L_10973743; } }'))
for _pc, _list_end in ((0x10973743, '    ecx = ebp + 0x1; /* 0x10973743: lea ecx, [ebp + 1] */'), (0x109737B3, '    esi = POP32_VAL(esp); /* 0x109737B3: pop esi */')):
    SEAMS.append((_pc, _list_end, '    { extern void void_bs2_list_done(uint32_t); void_bs2_list_done(eax); }\n' + _list_end))

# Object lookup by name (BIOSHOCK_OBJECT_FIND; bioshock_object_find.c): the walk over the chain runs natively up to the first object that passes everything but
# the class test, there the original goes on. The seams only pass arguments and jump, so the function keeps its register interface.
_find_walk = '    if (TEST_Z(_flag_a, _flag_b)) goto L_10CF8CD1; /* 0x10CF8C5A: je 0x10cf8cd1 */'
SEAMS.append((0x10CF8C5A, _find_walk, '    { extern uint32_t void_bs2_find_walk(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t); '
              'esi = void_bs2_find_walk(esi, MEM32(esp + 0x1C), MEM32(esp + 0x20), MEM32(esp + 0x18), MEM32(esp + 0x28), MEM32(esp + 0x2C), MEM32(esp + 0x30), MEM32(esp + 0x14)); '
              'if (esi == 0u) goto L_10CF8CD1; }\n' + _find_walk))
for _pc, _find_end, _found in ((0x10CF8CD1, '    eax = 0; /* 0x10CF8CD1: xor eax, eax */', '0u'), (0x10CF8CD8, '    edi = POP32_VAL(esp); /* 0x10CF8CD8: pop edi */', 'esi')):
    SEAMS.append((_pc, _find_end, '    { extern void void_bs2_find_done(uint32_t); void_bs2_find_done(%s); }\n' % _found + _find_end))

# Combat perf B1 (QA switch BIOSHOCK_SKIN_NATIVE, default off): native NEON CPU-skinning leaves, entered
# before the first instruction; android/host/bioshock_skinning.c void_bs2_skin_leaf.
for _skin_va in (0x10C6A6F0, 0x10C6A9E0):
    _skin_first = f"    PUSH32(esp, ebp); /* 0x{_skin_va:08X}: push ebp */"
    SEAMS += [(_skin_va, _skin_first,
               "    { extern int void_bs2_skin_leaf(uint32_t); if (void_bs2_skin_leaf(0x%08Xu)) "
               "{ RECOMP_FLAGS_IN(); RECOMP_FLAGS_OUT(); return; } }\n" % _skin_va + _skin_first)]

# Bink's MMX YV12 -> 32-bit rows in NEON (QA switch BIOSHOCK_BINK_YUV: 0 lifted, 1 native, 2 verify);
# android/host/bioshock_bink_yuv.c.
_yuv_first = '    PUSH32(esp, ebp); /* 0x18008000: push ebp */'
SEAMS.append((0x18008000, _yuv_first, '    { extern int void_bs2_bink_yuv_row(void); RECOMP_REGS_OUT(); if (void_bs2_bink_yuv_row()) { RECOMP_REGS_IN(); return; } }\n' + _yuv_first))

# Optional external movie voices: the actual HBINK returned by BinkOpen and
# the filled extent of each DirectSound lock, before the driver unlocks it.
_movie_open = '    esp = ebp; /* 0x18012677: mov esp, ebp */'
_movie_unlock = '    PUSH32(esp, edx); /* 0x1800EA66: push edx */'
SEAMS += [
    (0x18012677, _movie_open,
     '    { extern void void_bs2_movie_voice_open(uint32_t, uint32_t, uint32_t); void_bs2_movie_voice_open(eax, MEM32(ebp + 8), MEM32(ebp + 0xC)); }\n' + _movie_open),
    (0x1800EA66, _movie_unlock,
     '    { extern void void_bs2_movie_voice_write(uint32_t, uint32_t, uint32_t); if (ecx == 0x18017220u) void_bs2_movie_voice_write(ebx, edi, edx); }\n' + _movie_unlock),
]

# Walks over all actors / physics bodies / visibility zones: step over the elements without work and prefetch the next
# ones (android/host/bioshock_loop_skip.c, BIOSHOCK_LOOP_SKIP: 0 lifted, 1 on, 2 compare).
_actor_head = '    eax = MEM32(esi + 0x3C); /* 0x10B59320: mov eax, dword ptr [esi + 0x3c] */'
_actor_end = '    /* cmp MEM32(esi + 0x14C), ebp */ /* 0x10B5938C: cmp dword ptr [esi + 0x14c], ebp */'
_body_head = '    /* test eax, eax */ /* 0x10BC2F48: test eax, eax */'
_zone_first = '    PUSH32(esp, ebx); /* 0x10B95544: push ebx */'
_zone_last = '    ebx = POP32_VAL(esp); /* 0x10B95579: pop ebx */'
_list_head = '    eax = MEM32(ebx); /* 0x10B94E40: mov eax, dword ptr [ebx] */'
SEAMS += [
    (0x10B59320, _actor_head, '    { extern uint32_t void_bs2_skip_actors(uint32_t, uint32_t, uint32_t); ebx = void_bs2_skip_actors(esi, ebx, esp + 0x10u);\n'
     '      if ((int32_t)ebx >= (int32_t)MEM32(esi + 0x40)) goto L_10B5938C; }\n' + _actor_head),
    (0x10B5938C, _actor_end, '    { extern void void_bs2_loop_skip_frame(void); void_bs2_loop_skip_frame(); }\n' + _actor_end),
    (0x10BC2F48, _body_head, '    { extern uint32_t void_bs2_skip_bodies(uint32_t, uint32_t); esi += void_bs2_skip_bodies(esp, ebx);\n'
     '      if (!MEM32(esp + 0x14)) goto L_10BC3015; }\n' + _body_head),
    (0x10B95544, _zone_first, '    { extern int void_bs2_zone_reset(uint32_t); if (void_bs2_zone_reset(esi)) goto L_10B9557A; }\n' + _zone_first),
    (0x10B95579, _zone_last, _zone_last + '\n    { extern void void_bs2_zone_reset_check(uint32_t); void_bs2_zone_reset_check(esi); }'),
    (0x10B94E40, _list_head, '    { extern uint32_t void_bs2_zone_lists(uint32_t, uint32_t, uint32_t); ebp = void_bs2_zone_lists(ebx, ebp, MEM32(esp + 0x18));\n'
     '      MEM32(esp + 0x20) = ebp; if ((int32_t)ebp >= (int32_t)MEM32(ebx + 0x4)) goto L_10B94F83; }\n' + _list_head),
]

# Water volumes in view query Havok on every tick; android/host/bioshock_fluid_check.c spaces that out.
SEAMS.append((0x109A0161, '    RECOMP_CALL(sub_1099B450); /* 0x109A0161: call 0x1099b450 */', '    RECOMP_CALL(sub_1099B450); /* 0x109A0161: call 0x1099b450 */' + '\n    { extern void void_bs2_fluid_next_check(uint32_t); RECOMP_REGS_OUT(); void_bs2_fluid_next_check(esi); }'))

# VertexSkinTask's secondary output is often 8-byte aligned. The diagnostic only
# formats two lines and calls the no-op DebugBreak; ARM skin stores support it.
# Skip that diagnostic before the lifted CRT does the work (files.c filters later).
# Keep the diagnostic for addresses that are not even 8-byte aligned.
SEAMS += [(0x10C6AFFD,
           '    PUSH32(esp, 0x114C13C0u); /* 0x10C6AFFD: push 0x114c13c0 */',
           '    if (!(eax & 7u)) {\n'
           '        static int logged;\n'
           '        if (!logged) { extern void void_log(const char *, ...); logged = 1;\n'
           '            void_log("[gen14] skin secondary DMA: bypassing 8-byte alignment diagnostic"); }\n'
           '        goto L_10C6B018;\n'
           '    }\n'
           '    PUSH32(esp, 0x114C13C0u); /* 0x10C6AFFD: push 0x114c13c0 */')]

# FMOD writes in-place and yields between blocks before publishing +4D8.
# Record each complete write under VM ownership, without touching guest flags.
for _mix_va, _mix_first, _mix_helper in (
    (0x10FFCC9A, '    edx = MEM32(edi); /* 0x10FFCC9A: mov edx, dword ptr [edi] */', 'begin'),
    (0x10FFCE94, '    eax = MEM32(ebp + (-0xC)); /* 0x10FFCE94: mov eax, dword ptr [ebp - 0xc] */', 'end'),
):
    SEAMS.append((_mix_va, _mix_first,
        f'    {{ extern void bioshock_wasapi_mix_{_mix_helper}(uint32_t, uint32_t); '
        f'bioshock_wasapi_mix_{_mix_helper}(esi, MEM32(ebp + (-0xC))); }}\n' + _mix_first))

# FMOD's mixer takes write block == read block as a full ring; the port knows when it is an empty one (wasapi.c, R3).
_ring_full = '    if (CMP_EQ(_flag_a, _flag_b)) goto L_10FFCEAB; /* 0x10FFCC94: je 0x10ffceab */'
SEAMS.append((0x10FFCC94, _ring_full, '    { extern int bioshock_wasapi_ring_empty(uint32_t, uint32_t);\n'
    '      if (bioshock_wasapi_ring_empty(esi, MEM32(ebp + (-0x10)))) { ebx = MEM32(ebp + (-0x10)); MEM32(ebp + (-0xC)) = ebx; }\n'
    '      else if (CMP_EQ(_flag_a, _flag_b)) goto L_10FFCEAB; } /* 0x10FFCC94: je 0x10ffceab */'))

# FlashMovie.CallMethodStringString has read its three strings: the hint at an object without its key while the touch buttons are shown.
_hint_args = '    MEM32(esi + 0xC) = MEM32(esi + 0xC) + 1; /* 0x10A211EA: add dword ptr [esi + 0xc], 1 */'
SEAMS.append((0x10A211EA, _hint_args, '    { extern void void_bs2_touch_hint(uint32_t, uint32_t, uint32_t); '
    'void_bs2_touch_hint(esp + 0x1C, esp + 0x10, esp + 0x28); }\n' + _hint_args))

# Pictures of keys or of pad buttons: the player's answer in place of the game's option "Use Xbox controller" (ShouldUseController of the client, the
# script's GetUseXBoxController, SubstituteKeyMappingTags); a change of that option in the game's menu (previous / next value) counts as an answer too.
_hint_ask = '\n    { extern int void_bs2_hint_controller(int); %s; }'
for _va, _line, _use in ((0x1093E148, '    RECOMP_CALL(sub_10A2D1F0); /* 0x1093E148: call 0x10a2d1f0 */', 'eax = (uint32_t)void_bs2_hint_controller((int)eax)'),
                         (0x10A2D899, '    RECOMP_CALL(sub_10A2D1F0); /* 0x10A2D899: call 0x10a2d1f0 */', 'eax = (uint32_t)void_bs2_hint_controller((int)eax)'),
                         (0x10A36E74, '    edx = MEM32(ecx + 0x7C); /* 0x10A36E74: mov edx, dword ptr [ecx + 0x7c] */', 'edx = (uint32_t)void_bs2_hint_controller((int)(edx & 1u))')):
    SEAMS.append((_va, _line, _line + _hint_ask % _use))
for _va in (0x10A3574B, 0x10A358AB):
    _line = '    RECOMP_CALL(sub_10A33A50); /* 0x%08X: call 0x10a33a50 */' % _va
    SEAMS.append((_va, _line, _line + '\n    { extern void void_bs2_hint_option(void); void_bs2_hint_option(); }'))
# UpdateFocus, the focus is the same as before (ebx == 0): after an answer the texts of the focus are written once more (10F1B0E0, the call at 10F1CD0D).
_line = '    /* test ebx, ebx */ /* 0x10F1CCA6: test ebx, ebx */'
SEAMS.append((0x10F1CCA6, _line, '    { extern int void_bs2_hint_again(void); if (void_bs2_hint_again() && !ebx) {\n'
    '    ecx = esi;\n    RECOMP_CALL(sub_10F1B0E0);\n    RECOMP_FLAGS_IN();\n    } }\n' + _line))

# Full-screen videos over the whole display (setting "videoFill"): sub_10C880C0 draws the movie as one strip of four vertices.
_video_quad = '    PUSH32(esp, 0x14u); /* 0x10C88739: push 0x14 */'
SEAMS.append((0x10C88739, _video_quad, '    { extern void void_bs2_video_quad(uint32_t); void_bs2_video_quad(ebx); }\n' + _video_quad))

# FMOD's feeder asks the render client for its buffer: hand its state over by name. The host read it from g_esi, which this
# call does not publish any more (--state-registers): a wrong leftover made all sound count as stale, i.e. silent.
_feeder_call = '    RECOMP_ICALL(MEM32(ecx + 0xC)); /* 0x10FFC1AB: call dword ptr [ecx + 0xc] */'
SEAMS.append((0x10FFC1AB, _feeder_call, '    { extern void bioshock_wasapi_feeder(uint32_t); bioshock_wasapi_feeder(esi); }\n' + _feeder_call))

# FMOD DSP leaves: same first-instruction seam and recursion guard as native ports.
for _dsp_va in (0x10FA6F7C, 0x10FE896D, 0x10FE8EAA, 0x10FED2C8):
    _dsp_first = f"    PUSH32(esp, ebp); /* 0x{_dsp_va:08X}: push ebp */"
    SEAMS.append((_dsp_va, _dsp_first,
        '    { extern int void_bs2_fmod_leaf(uint32_t); RECOMP_REGS_OUT();\n'
        f'      if (void_bs2_fmod_leaf(0x{_dsp_va:08X}u)) {{ RECOMP_REGS_IN(); RECOMP_FLAGS_IN(); '
        'RECOMP_FLAGS_OUT(); RECOMP_REGS_OUT(); return; } }\n' + _dsp_first))

# The children of an octree cell that a ray enters first (android/host/bioshock_octree.c, BIOSHOCK_OCTREE: 0 lifted, 1 native, 2 compare).
_octree_first = '    esp = esp - 0x82Cu; /* 0x10C56860: sub esp, 0x82c */'
SEAMS.append((0x10C56860, _octree_first, '    { extern int void_bs2_octree_first(void); RECOMP_REGS_OUT(); if (void_bs2_octree_first()) { RECOMP_REGS_IN(); return; } }\n' + _octree_first))

# FMOD's MP3 synthesis window (android/host/bioshock_fmod_synth.c, BIOSHOCK_FMOD_SYNTH: 0 lifted, 1 native, 2 compare).
_synth_first = '    PUSH32(esp, ebp); /* 0x10FEBBDA: push ebp */'
SEAMS.append((0x10FEBBDA, _synth_first, '    { extern int void_bs2_fmod_synth(void); RECOMP_REGS_OUT(); if (void_bs2_fmod_synth()) { RECOMP_REGS_IN(); return; } }\n' + _synth_first))

# Decoders and FMOD's mix beside the machine (tools/offlock_sources.py, android/host/bioshock_offlock.c, BIOSHOCK_OFFLOCK, BIOSHOCK_OFFLOCK_MIX).
for _tree, _root in enumerate((0x10FEFBA5, 0x1801F1F0, 0x10F98760)):
    _root_first = f'    PUSH32(esp, ebp); /* 0x{_root:08X}: push ebp */'
    SEAMS.append((_root, _root_first, '    { extern int void_bs2_offlock(int); RECOMP_REGS_OUT(); if (void_bs2_offlock(%d)) { RECOMP_REGS_IN(); return; } }\n' % _tree + _root_first))

# BS2 native ports enter the concrete lifted symbol, so both RECOMP_CALL and
# indirect dispatch execute the same guard. Verify recursion runs its body.
# uncompress's accepted contract permits host-only transient zlib allocation
# for 10CEC400/10CEC430 (or NULL pair) ONLY when GAllocator is already nonzero;
# custom callbacks, uninitialized allocator and unsupported inputs stay lifted.
_ports_first = {
    0x10C6D500: '    _flag_a = (uint32_t)(esp); _flag_b = (uint32_t)(0x38u);\n'
                '    _cf = (uint32_t)CMP_B(_flag_a, _flag_b);\n'
                '    esp = esp - 0x38u; /* 0x10C6D500: sub esp, 0x38 */',
    0x10C73730: '    ecx = MEM32(esp + 0x8); /* 0x10C73730: mov ecx, dword ptr [esp + 8] */',
    0x10C71150: '    ecx = MEM32(esp + 0x4); /* 0x10C71150: mov ecx, dword ptr [esp + 4] */',
    0x10CEA750: '    edx = MEM32(esp + 0x8); /* 0x10CEA750: mov edx, dword ptr [esp + 8] */',
    0x10CEB140: '    PUSH32(esp, esi); /* 0x10CEB140: push esi */',
    0x10CEB1C0: '    PUSH32(esp, esi); /* 0x10CEB1C0: push esi */',
}
for _port_va, _port_first in _ports_first.items():
    _port_helper = ('void_bioshock_uncompress(void)' if _port_va == 0x10C6D500 else
                    'void_bs2_checksum_leaf(uint32_t)')
    _port_call = ('void_bioshock_uncompress()' if _port_va == 0x10C6D500 else
                  f'void_bs2_checksum_leaf(0x{_port_va:08X}u)')
    SEAMS.append((_port_va, _port_first,
        f'    {{ extern int {_port_helper}; RECOMP_REGS_OUT();\n'
        f'      if ({_port_call}) {{ RECOMP_REGS_IN(); RECOMP_FLAGS_IN(); '
        'RECOMP_FLAGS_OUT(); RECOMP_REGS_OUT(); return; } }\n' + _port_first))

# The shader that a draw found, as a hint for the next frame (render10/r10_ahead.c, BIOSHOCK_R10_AHEAD): nothing is changed.
_found = '    MEM32(ebp + 0xC) = eax; /* 0x10C93CBA: mov dword ptr [ebp + 0xc], eax */'
SEAMS += [(0x10C93CBA, _found, _found + '\n    { extern void void_bs2_note_shader(uint32_t); void_bs2_note_shader(eax); }')]
# The same for single loads of the engine's draw path that still waited for memory: only the address goes out, in front of the line.
SEAMS += [(_pc, _line, '    { extern void void_bs2_note%s; void_bs2_note%s; }\n' % (_types, _call) + _line) for _pc, _line, _types, _call in (
    (0x10CD00C0, '    PUSH32(esp, ebp); /* 0x10CD00C0: push ebp */', '(uint32_t, uint32_t)', '(MEM32(esp + 0x4), MEM32(esp + 0x4) + 0x3Cu)'),
    (0x10CD00E3, '    edi = edi + 0x40u; /* 0x10CD00E3: add edi, 0x40 */', '(uint32_t, uint32_t)', '(esi, esi + 0x3Cu)'),
    (0x10CD1133, '    /* test eax, eax */ /* 0x10CD1133: test eax, eax */', '(uint32_t, uint32_t)', '(eax, eax ? eax + 0x10u : 0)'),
    (0x10C96EAE, '    edx = MEM32(eax); /* 0x10C96EAE: mov edx, dword ptr [eax] */', '(uint32_t, uint32_t)', '(ecx + 0xBCu, ecx + 0xE0u)'),
    (0x10C04C3A, '    eax = MEM32(edi); /* 0x10C04C3A: mov eax, dword ptr [edi] */', '(uint32_t, uint32_t)', '(edi, 0)'),
    (0x10C05A45, '    eax = MEM32(ebx); /* 0x10C05A45: mov eax, dword ptr [ebx] */', '(uint32_t, uint32_t)', '(ebx, 0)'),
    (0x10C84904, '    /* test esi, esi */ /* 0x10C84904: test esi, esi */', '(uint32_t, uint32_t)', '(edi + 0x10u, esi ? esi + 0x14u : 0)'),
    (0x10CC1AAF, '    /* test esi, esi */ /* 0x10CC1AAF: test esi, esi */', '(uint32_t, uint32_t)', '(esi ? esi + 0x3Cu : 0, esi ? esi + 0x7Cu : 0)'),
    (0x10B3893E, '    MEM32(edi + 0x18) = eax; /* 0x10B3893E: mov dword ptr [edi + 0x18], eax */', '(uint32_t, uint32_t)', '(eax, esi)'),
    (0x10BBCDA0, '    esp = esp - 0x1Cu; /* 0x10BBCDA0: sub esp, 0x1c */', '_lights(uint32_t)', '_lights(ecx)'))]
# Render thread: leaves of the engine's renderer (render10/r10_engine_bs2.c; BIOSHOCK_RHI_BINDINGS / _SAMPLERS / _MEMCMP
# / _DRAW / _STATE / _LEAVES / _STREAMS / _REPLAY / _GUID / _CONSTANTS).
for _rhi_va, (_rhi_first, _rhi_native) in {
    0x10C85D90: ('    PUSH32(esp, ebp); /* 0x10C85D90: push ebp */', 'void_bs2_bindings_new'),
    0x10C839E0: ('    PUSH32(esp, edi); /* 0x10C839E0: push edi */', 'void_bs2_bindings_reset'),
    0x10C84C40: ('    PUSH32(esp, ebp); /* 0x10C84C40: push ebp */', 'void_bs2_bindings_free'),
    0x10CCE0B0: ('    PUSH32(esp, ebp); /* 0x10CCE0B0: push ebp */', 'void_bs2_set_texture'),
    0x10D11AA0: ('    eax = MEM32(esp + 0xC); /* 0x10D11AA0: mov eax, dword ptr [esp + 0xc] */', 'void_bs2_memcmp'),
    0x112A6970: ('    PUSH32(esp, ebp); /* 0x112A6970: push ebp */', 'void_bs2_draw_indexed'),
    0x10CCE4B0: ('    PUSH32(esp, ebp); /* 0x10CCE4B0: push ebp */', 'void_bs2_commit_state'),
    0x10C91DF0: ('    PUSH32(esp, ebp); /* 0x10C91DF0: push ebp */', 'void_bs2_find_16'),
    0x10C855C0: ('    PUSH32(esp, ebp); /* 0x10C855C0: push ebp */', 'void_bs2_copy_pixel_shader'),
    0x10C85580: ('    PUSH32(esp, ebp); /* 0x10C85580: push ebp */', 'void_bs2_copy_vertex_shader'),
    0x10CD1D80: ('    PUSH32(esp, ebp); /* 0x10CD1D80: push ebp */', 'void_bs2_set_streams'),
    0x10CC3A60: ('    PUSH32(esp, ebp); /* 0x10CC3A60: push ebp */', 'void_bs2_forget_declaration'),
    0x10CE70B0: ('    PUSH32(esp, ebp); /* 0x10CE70B0: push ebp */', 'void_bs2_replay_state'),
    0x10C90300: ('    PUSH32(esp, ebp); /* 0x10C90300: push ebp */', 'void_bs2_material_words'),
    0x10CD4560: ('    PUSH32(esp, ebp); /* 0x10CD4560: push ebp */', 'void_bs2_copy_record'),
    0x10A3D550: ('    esp = esp - 8; /* 0x10A3D550: sub esp, 8 */', 'void_bs2_guid_bits'),
    0x10C90000: ('    PUSH32(esp, ebp); /* 0x10C90000: push ebp */', 'void_bs2_guid_number'),
    0x10C970D0: ('    PUSH32(esp, ebp); /* 0x10C970D0: push ebp */', 'void_bs2_guid_flag'),
    0x10C90A90: ('    PUSH32(esp, ebp); /* 0x10C90A90: push ebp */', 'void_bs2_guid_post4'),
    0x10C90B80: ('    PUSH32(esp, ebp); /* 0x10C90B80: push ebp */', 'void_bs2_guid_post5'),
    0x10C98510: ('    PUSH32(esp, ebp); /* 0x10C98510: push ebp */', 'void_bs2_matrix_view'),
    0x10C91300: ('    PUSH32(esp, ebp); /* 0x10C91300: push ebp */', 'void_bs2_matrix_screen'),
    0x10C90C90: ('    PUSH32(esp, ebp); /* 0x10C90C90: push ebp */', 'void_bs2_matrix_pixel'),
    0x10C95590: ('    PUSH32(esp, ebp); /* 0x10C95590: push ebp */', 'void_bs2_shader_texture'),
}.items():
    SEAMS.append((_rhi_va, _rhi_first,
        f'    {{ extern int {_rhi_native}(void); RECOMP_REGS_OUT();\n'
        f'      if ({_rhi_native}()) {{ RECOMP_REGS_IN(); RECOMP_FLAGS_IN(); '
        'RECOMP_FLAGS_OUT(); RECOMP_REGS_OUT(); return; } }\n' + _rhi_first,
        1, 3 if _rhi_va == 0x10C98510 else 1))     # 10C9D240 and 10C9EA70 end in a jump to it

# The content streamer weighs and sorts every streamed object ten times a second (android/host/bioshock_stream_rank.c, BIOSHOCK_STREAM_RANK).
_rank_entry, _rank_next, _rank_sort, _rank_cell = ('    esp = esp - 8; /* 0x10B91310: sub esp, 8 */', '    ecx = MEM32(esp + 0x14); /* 0x10B94430: mov ecx, dword ptr [esp + 0x14] */',
                                                   '    RECOMP_CALL(sub_10D11BD0); /* 0x10B944D7: call 0x10d11bd0 */', '    ecx = MEM32(ebx + 0x54); /* 0x10B95250: mov ecx, dword ptr [ebx + 0x54] */')
SEAMS += [
    (0x10B91310, _rank_entry, '    { extern int void_bs2_stream_weight(void); RECOMP_REGS_OUT();\n'
     '      if (void_bs2_stream_weight()) { RECOMP_REGS_IN(); RECOMP_FLAGS_IN(); RECOMP_FLAGS_OUT(); RECOMP_REGS_OUT(); return; } }\n' + _rank_entry),
    (0x10B94430, _rank_next, '    { extern uint32_t void_bs2_stream_rank(uint32_t, uint32_t, uint32_t, uint32_t); ebx = void_bs2_stream_rank(MEM32(esp + 0x14), ebp, ebx, esp + 0x18);\n'
     '      if ((int32_t)ebx >= (int32_t)MEM32(MEM32(esp + 0x14) + 0x4)) goto L_10B944C6; }\n' + _rank_next),
    (0x10B944D7, _rank_sort, '    { extern int void_bs2_stream_sort(uint32_t, uint32_t, int); const uint32_t _list = ecx, _count = eax;\n'
     '      if (!void_bs2_stream_sort(_list, _count, 0)) {\n' + _rank_sort + '\n      void_bs2_stream_sort(_list, _count, 1); } }'),
    (0x10B95250, _rank_cell, '    { extern void void_bs2_stream_ahead(uint32_t, uint32_t); void_bs2_stream_ahead(ebx, ebp); }\n' + _rank_cell),
]

# The two functions that set "active" in the DSP units of a channel: everything written before is visible first (void_bs2_publish,
# android/host/bioshock_offlock.c; the mix beside the machine reads the flag from another core).
SEAMS += [(_pc, _line, "    { extern void void_bs2_publish(uint32_t); void_bs2_publish(ecx); }\n" + _line) for _pc, _line in (
    (0x10FE2218, "    eax = MEM32(ecx + 0x54); /* 0x10FE2218: mov eax, dword ptr [ecx + 0x54] */"),
    (0x10FE24C5, "    edx = MEM32(esp + 0x4); /* 0x10FE24C5: mov edx, dword ptr [esp + 4] */"))]

# FMOD frees what a channel played without waiting for the mix that still reads it (void_bs2_mix_wait, android/host/bioshock_offlock.c,
# BIOSHOCK_MIX_WAIT): the mix from its in-mix flag on, the stop of a channel, the first free of a sample and of a sound.
SEAMS += [(_pc, _line, "    { extern void void_bs2_%s(void); RECOMP_REGS_OUT(); void_bs2_%s(); RECOMP_REGS_IN(); }\n" % (_name, _name) + _line) for _pc, _line, _name in (
    (0x10FCA994, "    MEM8(eax + 0x1180) = (uint8_t)(1); /* 0x10FCA994: mov byte ptr [eax + 0x1180], 1 */", "mix_begin"),
    (0x10FCA9CF, "    MEM8(eax + 0x1180) = (uint8_t)(LO8(ebx)); /* 0x10FCA9CF: mov byte ptr [eax + 0x1180], bl */", "mix_end"),
    (0x1100A20C, "    MEM8(eax + 0x1180) = (uint8_t)(1); /* 0x1100A20C: mov byte ptr [eax + 0x1180], 1 */", "mix_begin"),
    (0x1100A252, "    MEM8(eax + 0x1180) = (uint8_t)(LO8(ebx)); /* 0x1100A252: mov byte ptr [eax + 0x1180], bl */", "mix_end"),
    (0x10FE2283, "    eax = MEM32(esi + 0x54); /* 0x10FE2283: mov eax, dword ptr [esi + 0x54] */", "channel_stopped"),
    (0x10FE492E, "    ecx = MEM32(esi + 0x150); /* 0x10FE492E: mov ecx, dword ptr [esi + 0x150] */", "mix_wait"),
    (0x10F78252, "    eax = MEM32(esi + 0x104); /* 0x10F78252: mov eax, dword ptr [esi + 0x104] */", "mix_wait"))]
# The game's changes of a DSP unit's flag word, atomic beside the mix's own (tools/offlock_sources.py: ATOMIC_FLAGS).
for _pc, _reg, _op, _bits, _text in (
        *((_a, _r, "|", "edx", "edx") for _a, _r in ((0x10FE221E, "eax"), (0x10FE2234, "eax"), (0x10FE2244, "eax"), (0x10FE2254, "eax"), (0x10FE2264, "eax"), (0x10FE2271, "ecx"))),
        *((_a, "eax", "|", "edi", "edi") for _a in (0x10FE24D8, 0x10FE24FA, 0x10FE2516, 0x10FE2532, 0x10FE254E, 0x10FE2567)),
        *((_a, "eax", "&", "esi", "esi") for _a in (0x10FE24E0, 0x10FE2502, 0x10FE251E, 0x10FE253A, 0x10FE2556, 0x10FE256F)),
        *((_a, "eax", "&", "0xFFFFFFFDu", "0xfffffffd") for _a in (0x10FE228D, 0x10FE22BF, 0x10FE241E, 0x10FE245B)),
        (0x10F9700B, "ecx", "|", "0x100u", "0x100"), (0x10F97017, "esi", "|", "0x100u", "0x100"), (0x10F970DB, "esi", "|", "0x100u", "0x100")):
    _name = "or" if _op == "|" else "and"
    SEAMS.append((_pc, f"    MEM32({_reg} + 0x110) = MEM32({_reg} + 0x110) {_op} {_bits}; /* 0x{_pc:08X}: {_name} dword ptr [{_reg} + 0x110], {_text} */",
                  f"    {{ extern void void_bs2_unit_{_name}(uint32_t, uint32_t); void_bs2_unit_{_name}({_reg} + 0x110u, {_bits}); }}"))

# Prefetches at the head of the engine's own loops (android/host/bioshock_prefetch.c): they read the loop's pointers, change nothing.
SEAMS += [(_pc, _line, '    { extern void void_bs2_prefetch_%s; void_bs2_prefetch_%s; }\n' % (_types, _call) + _line) for _pc, _line, _types, _call in (
    (0x109AC39F, '    ebx = ecx; /* 0x109AC39F: mov ebx, ecx */', 'emitters(uint32_t)', 'emitters(ecx)'),
    (0x10BD7B10, '    eax = MEM32(edi); /* 0x10BD7B10: mov eax, dword ptr [edi] */', 'visible(uint32_t, uint32_t, uint32_t)', 'visible(MEM32(edi), ebp, MEM32(edi + 0x4))'),
    (0x10BD7BD2, '    eax = MEM32(edi); /* 0x10BD7BD2: mov eax, dword ptr [edi] */', 'visible(uint32_t, uint32_t, uint32_t)', 'visible(MEM32(edi), ebp, MEM32(edi + 0x4))'),
    (0x10BD7C90, '    RECOMP_CALL(sub_10953CA0); /* 0x10BD7C90: call 0x10953ca0 */', 'lights(uint32_t)', 'lights(edi)'),
    (0x10C4BABB, '    edi = MEM32(eax); /* 0x10C4BABB: mov edi, dword ptr [eax] */', 'lights(uint32_t)', 'lights(eax)'),
    (0x10C4BADB, '    esi = MEM32(eax); /* 0x10C4BADB: mov esi, dword ptr [eax] */', 'light_objects(uint32_t)', 'light_objects(eax)'),
    (0x10C4BD10, '    esi = MEM32(ebx); /* 0x10C4BD10: mov esi, dword ptr [ebx] */', 'lit(uint32_t)', 'lit(ebx)'),
    (0x10C52654, '    ebp = MEM32(ecx); /* 0x10C52654: mov ebp, dword ptr [ecx] */', 'primitives(uint32_t, int)', 'primitives(ecx, 0)'),
    (0x10C05EB0, '    eax = MEM32(edi); /* 0x10C05EB0: mov eax, dword ptr [edi] */', 'primitives(uint32_t, int)', 'primitives(edi, 1)'),
    (0x10C056E0, '    eax = MEM32(edi + 0x4); /* 0x10C056E0: mov eax, dword ptr [edi + 4] */', 'primitives(uint32_t, int)', 'primitives(esi, 2)'),
    (0x10B39260, '    edi = MEM32(ebp); /* 0x10B39260: mov edi, dword ptr [ebp] */', 'elements(uint32_t)', 'elements(ebp)'),
    (0x10C524D3, '    eax = MEM32(esi + 0x4); /* 0x10C524D3: mov eax, dword ptr [esi + 4] */', 'drawn(uint32_t, uint32_t, uint32_t)', 'drawn(esi, 0x8, 0x0)'),
    (0x10B387D9, '    eax = MEM32(ebp + 0x10); /* 0x10B387D9: mov eax, dword ptr [ebp + 0x10] */', 'drawn(uint32_t, uint32_t, uint32_t)', 'drawn(esi, 0x14, 0xC)'),
    # android/host/bioshock_prefetch_tick.c: actor tick, Flash movie clips
    (0x10B57074, '    esi = ecx; /* 0x10B57074: mov esi, ecx */', 'tick(uint32_t)', 'tick(ecx)'),
    (0x10D82AC0, '    edx = MEM32(edi + 0x8C); /* 0x10D82AC0: mov edx, dword ptr [edi + 0x8c] */', 'flash_hit(uint32_t, uint32_t)', 'flash_hit(MEM32(edi + 0x8C), esi)'),
    (0x10D99A50, '    eax = MEM32(ecx); /* 0x10D99A50: mov eax, dword ptr [ecx] */', 'flash_show(uint32_t, uint32_t, uint32_t)', 'flash_show(MEM32(ecx), edi, MEM32(ecx + 0x4))'),
    (0x10D999E6, '    eax = MEM32(edi); /* 0x10D999E6: mov eax, dword ptr [edi] */', 'flash_advance(uint32_t, uint32_t, uint32_t)', 'flash_advance(MEM32(edi), esi, ebx)'))]

# Flash member lookup. Both callers treat a negative result as a miss, but
# only a clean miss (-1) may insert. A rejected table (-2) skips insertion
# before the writer pushes its arguments, then runs the usual destructors.
_flash_owner = '    esi = ecx; /* 0x10D7C855: mov esi, ecx */'
_flash_header = '    eax = MEM32(esi); /* 0x10D7C897: mov eax, dword ptr [esi] */'
_flash_chain = 'L_10D7C8C0:'
_flash_write = '    /* test eax, eax */ /* 0x10D8050D: test eax, eax */'
SEAMS += [
    (0x10D7C855, _flash_owner, _flash_owner +
     '\n    int lookup_invalid = 0;\n'
     '    { extern int void_vm_readable(uint32_t, uint32_t); if (!void_vm_readable(esi, 4)) { lookup_invalid = 1; goto L_10D7C85F; } }'),
    (0x10D7C897, _flash_header,
     '    { extern int void_bs2_flash_home(uint32_t, uint32_t);\n'
     '      if (!void_bs2_flash_home(esi, ebx)) { esp += 12; lookup_invalid = 1; goto L_10D7C915; } }\n' + _flash_header),
    (0x10D7C8C0, _flash_chain,
     '    const uint32_t chain_base = edi - 8u - 28u * esi, chain_mask = ecx;\n'
     '    uint32_t chain_steps = 0;\n' + _flash_chain + '\n'
     '    { extern int void_bs2_flash_link(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);\n'
     '      if (chain_steps++ && !void_bs2_flash_link(edx, chain_base, chain_mask, ebx, esi, edi, chain_steps)) '
     '{ lookup_invalid = 1; goto L_10D7C915; } }'),
    (0x10D8050D, _flash_write, '    if (eax == 0xFFFFFFFEu) goto L_10D80536;\n' + _flash_write),
]
for _miss_pc in (0x10D7C85F, 0x10D7C917):
    _miss = '    eax = eax | 0xFFFFFFFFu; /* 0x%08X: or eax, 0xffffffff */' % _miss_pc
    SEAMS.append((_miss_pc, _miss, _miss + '\n    if (lookup_invalid) eax = 0xFFFFFFFEu;'))

# FName from a string (android/host/bioshock_names.c, BIOSHOCK_NAME_FIND 0/1/2): the walk of the hash chain starts at the entry it will find.
_text = '    esi = MEM32(ebx * 4 + 0x119A9360); /* 0x10D15986: mov esi, dword ptr [ebx*4 + 0x119a9360] */'
SEAMS += [(0x10D15986, _text, _text + '\n    { extern uint32_t void_bs2_name_skip(uint32_t, uint32_t); esi = void_bs2_name_skip(esi, ebp); }')]

# BS2 skinning beside the render thread (android/host/bioshock_skin_async.c, BIOSHOCK_SKIN_ASYNC 0/1/2/3): the task's work becomes a job of helper
# threads, only inside a scene (10BD44A0, one exit); the scene's end waits for all of them.
_scene_in = '    eax = MEM32(FS_BASE + (0)); /* 0x10BD44A0: mov eax, dword ptr fs:[0] */'
# the x87 pass writes its check in front of an exit, so this seam does not begin at the start of the line
_scene_out = 'RECOMP_FLAGS_OUT(); esp += 12; { RECOMP_REGS_OUT(); return; } /* 0x10BD5189: ret 8 */'
_scene = '    { extern void void_bs2_skin_scene(int); void_bs2_skin_scene(%d); }\n'
_task = '    RECOMP_CALL(sub_10C6AE20); /* 0x10C4EA43: call 0x10c6ae20 */'
_refill = '    ebx = ecx; /* 0x109F9432: mov ebx, ecx */'
_lock = '    PUSH32(esp, 5); /* 0x112AA61F: push 5 */'               # the vertex buffer lock: which part of the shared buffer is written
SEAMS += [(0x10BD44A0, _scene_in, _scene % 1 + _scene_in), (0x10BD5189, _scene_out, _scene.strip() % 0 + ' ' + _scene_out),
          (0x109F9432, _refill, '    { extern void void_bs2_skin_refill(uint32_t); void_bs2_skin_refill(MEM32(ecx + 0x2C)); }\n' + _refill),
          (0x112AA61F, _lock, '    { extern void void_bs2_lock_range(uint32_t, uint32_t, uint32_t); void_bs2_lock_range(esi, MEM32(ebp + 0xC), MEM32(ebp + 0x10)); }\n' + _lock),
          (0x10C4EA43, _task, '    { extern int void_bs2_skin_task(uint32_t); if (void_bs2_skin_task(esi)) { eax = MEM32(esi + 0x28); esp = esp + 4; '
                              'goto L_10C4EA69; } }\n' + _task)]
# BS2 CRT imports and direct calls share the same guarded leaf adapters.
for _crt_va, _crt_first in {
    0x10014FB0: '    PUSH32(esp, ebp); /* 0x10014FB0: push ebp */',
    0x10015320: '    PUSH32(esp, ebp); /* 0x10015320: push ebp */',
    0x10014A20: '    edx = MEM32(esp + 0xC); /* 0x10014A20: mov edx, dword ptr [esp + 0xc] */',
    0x100158E6: '    PUSH32(esp, ebp); /* 0x100158E6: push ebp */',
    0x100144D0: '    ecx = MEM32(esp + 0x4); /* 0x100144D0: mov ecx, dword ptr [esp + 4] */',
    0x1093CED0: '    PUSH32(esp, ecx); /* 0x1093CED0: push ecx */',
}.items():
    _crt_helper = ('void_bs2_crc_writer(void)' if _crt_va == 0x1093CED0 else
                   'void_bs2_crt_leaf(uint32_t)')
    _crt_call = ('void_bs2_crc_writer()' if _crt_va == 0x1093CED0 else
                 f'void_bs2_crt_leaf(0x{_crt_va:08X}u)')
    SEAMS.append((_crt_va, _crt_first,
        f'    {{ extern int {_crt_helper}; RECOMP_REGS_OUT();\n'
        f'      if ({_crt_call}) {{ RECOMP_REGS_IN(); RECOMP_FLAGS_IN(); '
        'RECOMP_FLAGS_OUT(); RECOMP_REGS_OUT(); return; } }\n' + _crt_first,
        2 if _crt_va == 0x100144D0 else 1))

# BS2 UInput::ReadInput: after the held-key loop, on its non-reset branch.
# This runs once per input tick, alongside keyboard Axis aliases, not per OS poll.
_touch_move_end = "    edi = POP32_VAL(esp); /* 0x10B12E94: pop edi */"
SEAMS.append((0x10B12E94, _touch_move_end,
    "    { extern void void_bs2_touch_move(uint32_t, float); RECOMP_REGS_OUT(); "
    "void_bs2_touch_move(ebp, MEMF(esp + 0x1C)); }\n" + _touch_move_end))

# W75: integer DI cannot express odd Flash pixels at gain=2. At these two
# post-gain boundaries only a consumed, tagged tap record may fill that gap.
for _tap_pc, _tap_axis in ((0x1093FCCE, 0), (0x1093FCF3, 1)):
    _tap_call = f"    RECOMP_CALL(sub_1093FA90); /* 0x{_tap_pc:08X}: call 0x1093fa90 */"
    SEAMS.append((_tap_pc, _tap_call,
        "    { extern float void_input_menu_axis(int, float); "
        f"MEMF(esp + 8) = void_input_menu_axis({_tap_axis}, MEMF(esp + 8)); }}\n" + _tap_call))

# gen14: apply tagged touch residuals at the original movie axis handler,
# after GUI sensitivity. Its key/action arguments are byte pointers.
_flash_axis_first = '    PUSH32(esp, esi); /* 0x10A1F120: push esi */'
SEAMS.append((0x10A1F120, _flash_axis_first,
    "    { extern float void_input_menu_flash_axis(uint32_t, unsigned, float); "
    "if (MEM8(MEM32(esp + 8)) == 4) "
    "MEMF(esp + 12) = void_input_menu_flash_axis(ecx, MEM8(MEM32(esp + 4)), MEMF(esp + 12)); }\n"
    + _flash_axis_first))

# Cursor-only branch: movie rendering at 10A2E526 already completed. Skip
# selecting/drawing any movie cursor while touch owns the menu, not the movie.
_menu_cursor_first = '    edx = MEM32(ebp + (-0x10)); /* 0x10A2E538: mov edx, dword ptr [ebp - 0x10] */'
SEAMS.append((0x10A2E538, _menu_cursor_first,
    "    { extern int void_input_hide_menu_cursor(void); "
    "if (void_input_hide_menu_cursor()) goto L_10A2E5F5; }\n" + _menu_cursor_first))


# UObject::ProcessEvent (10D246D0) reads the clock twice per outermost event only for a counter nobody reads
# (bioshock_script_clock.c); both reads are skipped.
_clock_first = "    RECOMP_CALL(sub_10921210); /* 0x10D24781: call 0x10921210 */"
SEAMS.append((0x10D24781, _clock_first,
    "    { extern int void_bioshock_script_clock(void); int _on = void_bioshock_script_clock();\n"
    "      if (!_on) { eax = 0; } else {\n" + _clock_first + "\n      } }"))
_clock_last = "    RECOMP_ICALL(MEM32(0x114462C8)); /* 0x10D24857: call dword ptr [0x114462c8] */"
SEAMS.append((0x10D24857, _clock_last,
    "    { extern int void_bioshock_script_clock(void); int _on = void_bioshock_script_clock();\n"
    "      if (!_on) { MEM32(ebp + (-0x14)) = 0; MEM32(ebp + (-0x10)) = 0; esp += 4; eax = 1; } else {\n" + _clock_last + "\n      } }"))


# QA cost table (android/host/bioshock_obj_cost_bs2.h): only with BS2_OBJ_COST=1 in the build's environment.
if os.environ.get("BS2_OBJ_COST") == "1":
    for _va, _where in ((0x10D246D0, 0), (0x10D252A0, 1), (0x10B58E20, 0x10B58E20), (0x10BC24B0, 0x10BC24B0)):
        _name = "sub_%08X" % _va
        SEAMS.append((_va, "void %s(void) {\n" % _name,
            "static void %s_body(void);\nvoid %s(void) {\n    extern int void_obj_cost_function(uint32_t);\n"
            "    extern void void_obj_cost_leave(int);\n    int token = void_obj_cost_function(0x%Xu);\n    %s_body();\n"
            "    void_obj_cost_leave(token);\n}\nstatic void %s_body(void) {\n" % (_name, _name, _where, _name, _name)))
    for _va, _reg in ((0x10B59350, "edx"), (0x10B593F6, "edx"), (0x10B597E1, "eax"), (0x10B59883, "eax")):
        _call = "    RECOMP_ICALL(%s); /* 0x%08X: call %s */" % (_reg, _va, _reg)
        SEAMS.append((_va, _call,
            "    { extern int void_obj_cost_tick(uint32_t); extern void void_obj_cost_leave(int);\n"
            "      RECOMP_REGS_OUT(); int _token = void_obj_cost_tick(ecx); RECOMP_REGS_IN();\n" + _call +
            "\n      void_obj_cost_leave(_token); }"))


def prepare_image_table(generated, destination):
    """Fill pe_images.c's placeholder from W8's SHA-verified prepared inputs.

    CRC is computed AFTER rebasing, never from a BS1 constant or the original PE.
    generated_sources() verifies these bytes against each module report first.
    """
    specs = json.loads((ROOT / "config/modules.json").read_text())["modules"]
    rows = ["/* Generated from config/modules.json and prepared inputs; do not edit. */"]
    for spec in specs:
        if spec["file"] in EXCLUDED_MODULES:
            continue
        data = (generated / "input" / spec["file"]).read_bytes()
        report = json.loads((generated / spec["name"] / "report.json").read_text())
        if report.get("original_sha256") != spec["sha256"] or report.get("image_sha256") != hashlib.sha256(data).hexdigest():
            raise ValueError(f"Prepared image identity mismatch: {spec['file']}")
        builtin = spec["file"].lower() in {"msvcr80.dll", "msvcp80.dll"}
        path = None if builtin else spec["path"]
        if path is not None and (Path(path).is_absolute() or ":" in path or ".." in path.replace("\\", "/").split("/")):
            raise ValueError(f"Runtime module path must be installation-relative: {path}")
        rows.append("{%s, %s, %du, 0x%08Xu}," % (json.dumps(spec["file"]), "NULL" if path is None else json.dumps(path), len(data), zlib.crc32(data)))
    target = destination / "bs2_pe_images.inc"
    target.parent.mkdir(parents=True, exist_ok=True)
    content = ("\n".join(rows) + "\n").encode("utf-8")
    if not target.is_file() or target.read_bytes() != content:
        target.write_bytes(content)
    return target


def generated_sources(folder):
    if folder == ROOT / "build/host-smoke":
        return [folder / "dispatch.c"], {}
    specs = json.loads((ROOT / "config/modules.json").read_text())["modules"]
    included = [name for name in re.findall(r'^\s*\{\s*"([^"]+)"', (folder / "modules.inc").read_text(), re.M)
                if name not in EXCLUDED_MODULES]
    by_file = {row["file"]: row for row in specs}
    if not included or len(set(included)) != len(included) or set(included) - by_file.keys():
        raise ValueError("Generated module list is empty, duplicated or unknown")
    if not any(by_file[name].get("exe") for name in included):
        raise ValueError("Generated module list has no executable")
    sources, pinned = [folder / "dispatch.c"], {}
    for name in included:
        spec = by_file[name]
        directory = folder / spec["name"]
        report_path = directory / "report.json"
        report = json.loads(report_path.read_text())
        if report.get("status") != "GENERATED":
            raise ValueError(f"Static generation is incomplete: {name}")
        image = folder / "input" / spec["file"]
        if sha(image) != report.get("image_sha256") or report.get("original_sha256") != spec["sha256"]:
            raise ValueError(f"Generated input hash differs from its report: {name}")
        pinned[image] = sha(image)
        pinned[report_path] = sha(report_path)
        for relative in report["sources"]:
            source = (directory / relative).resolve()
            if source.parent != directory or source.suffix != ".c" or not source.is_file():
                raise ValueError(f"Invalid generated source: {relative}")
            sources.append(source)
    pinned[folder / "modules.inc"] = sha(folder / "modules.inc")
    pinned[folder / "dispatch.c"] = sha(folder / "dispatch.c")
    return sources, pinned


def link_objects(objects, lifted_objects, obj_root, stage, objcopy, jobs, *, keep_lifted_cfi):
    if keep_lifted_cfi:
        return objects

    # Keep compiler-generated prologues and frame pointers intact. Only the lifted
    # objects lose their FDEs. Host and renderer code still unwind in debuggerd.
    def stage_object(obj):
        if obj not in lifted_objects:
            return obj
        staged = stage / obj.relative_to(obj_root)
        staged.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run([str(objcopy), "--remove-section=.eh_frame", str(obj), str(staged)], check=True)
        return staged

    stage.mkdir()
    with ThreadPoolExecutor(max_workers=jobs) as pool:
        return list(pool.map(stage_object, objects))


def parse_args(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--generated", type=Path, default=ROOT / "generated")
    parser.add_argument("--output", type=Path, default=ROOT / "build/android/bioshock2-arm64")
    parser.add_argument("--jobs", type=int, default=min(8, os.cpu_count() or 1))
    parser.add_argument("--shared", action="store_true", help="Build the APK's libbioshock2.so")
    parser.add_argument("--pgo-gen", action="store_true", help="QA: instrumented build (-fprofile-instr-generate), periodic profile dump")
    parser.add_argument("--pgo-use", type=Path, help="Build with -fprofile-instr-use=FILE.profdata instead of the default profile")
    parser.add_argument("--no-pgo", action="store_true", help="Do not use the default profile config/pgo/bs2-pixel-mixed.profdata.xz")
    parser.add_argument("--diagnostics", action="store_true", help="Record guest function-entry rings for crash investigations")
    cfi = parser.add_mutually_exclusive_group()
    cfi.add_argument("--keep-lifted-cfi", action="store_true", default=True,
                     help="Keep lifted DWARF unwind tables (default)")
    cfi.add_argument("--drop-lifted-cfi", dest="keep_lifted_cfi", action="store_false",
                     help="Omit lifted DWARF unwind tables unless --diagnostics is enabled")
    parser.add_argument("--x87-locals", action="store_true",
                        help="Keep the x87 stack of every body with a known depth in C locals (tools/x87_locals.py)")
    parser.add_argument("--x87-check", action="store_true",
                        help="With --x87-locals: report every rewritten body whose x87 window effect differs (RECOMP_PROTOCOL_CHECK)")
    parser.add_argument("--state-registers", action="store_true",
                        help="--state-locals, and esp, eax, edx and ecx cross the calls between lifted bodies in host registers "
                             "(android/runtime/guest_registers.h)")
    parser.add_argument("--state-locals", action="store_true",
                        help="Keep the guest registers, flags, MMX and XMM of lifted bodies in C locals and publish only what "
                             "another body or the host reads (tools/state_locals.py); needs --x87-locals")
    args = parser.parse_args(argv)
    args.state_locals |= args.state_registers
    if args.state_locals and (not args.x87_locals or args.x87_check or args.diagnostics):
        parser.error("--state-locals needs --x87-locals and excludes --x87-check and --diagnostics")
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    if LAUNCHER is None:
        parser.error("The launcher base is missing: restore launcher/ or set PORT_LAUNCHER")
    args.keep_lifted_cfi |= args.diagnostics
    return args


def main():
    args = parse_args()
    if args.no_pgo and (args.pgo_use or args.pgo_gen):
        raise SystemExit("--no-pgo excludes --pgo-use and --pgo-gen")
    args.pgo_use = resolve_pgo(args)
    print(f"PGO profile: {args.pgo_use or 'none'}", flush=True)
    profile_input = profile_cache_input(args.pgo_use)
    launcher_headers = launcher_native_inputs()
    runtime, native_pinned, _ = native_dependencies(prepare=True)
    ndk = Path(os.environ.get("ANDROID_NDK_HOME", SDK / "ndk/30.0.16248370"))
    clang = ndk / "toolchains/llvm/prebuilt/windows-x86_64/bin/clang.exe"
    if not clang.is_file():
        raise ValueError(f"NDK compiler not found: {clang}")
    generated = args.generated.resolve()
    if not (generated / "modules.inc").is_file():
        raise ValueError(f"missing module list {generated / 'modules.inc'}")
    lifted, pinned = generated_sources(generated)
    pinned.update(native_pinned)
    out = args.output.resolve()
    if args.shared and out == ROOT / "build/android/bioshock2-arm64":
        out = ROOT / "build/android/libbioshock2.so"
    out.parent.mkdir(parents=True, exist_ok=True)
    filtered = out.parent / "gen"
    filtered_modules, filtered_dispatch, dispatch_count = filtered_generation(generated, filtered)
    lifted = [filtered_dispatch if source == generated / "dispatch.c" else source for source in lifted]
    prepared_images = prepare_image_table(generated, filtered)
    compiler = subprocess.check_output([str(clang), "--version"], text=True)
    # RECOMP_PROFILE_HOT is diagnostic: it adds an out-of-line hot_profile.c call
    # to every lifted entry, call site and return (perf_optimization_295.md), so
    # only --diagnostics builds carry it.
    # API 30 = minSdk of port.json: from 29 on clang uses ELF thread-locals, below it every access is a call of __emutls_get_address.
    common = ["--target=aarch64-linux-android30", "-O2", "-fno-strict-aliasing", "-fwrapv",
              "-fvisibility=hidden", "-fPIC", "-ffp-contract=off", "-fno-math-errno", "-g0",
              "-DRECOMP_X87_WINDOW", "-DRECOMP_CALL_DIAG", "-DUT3_BIN=\"SP/Builds/Binaries\"",
              "-Iandroid/runtime", "-Iandroid/host", "-I" + str(generated)]
    if args.diagnostics:
        common += ["-DRECOMP_TRACE", "-DRECOMP_PROFILE_HOT"]
    if args.pgo_gen and args.pgo_use:
        raise SystemExit("--pgo-gen and --pgo-use are exclusive")
    if args.pgo_gen:
        common += ["-fprofile-instr-generate", "-DBS2_PGO_GENERATE"]
    elif args.pgo_use:
        common += ["-fprofile-instr-use=" + args.pgo_use.resolve().as_posix(), "-Wno-profile-instr-out-of-date",
                   "-Wno-profile-instr-unprofiled", "-Wno-profile-instr-missing", "-DBS2_PGO_USE"]
    if args.shared:
        common.append("-DUT3_ANDROID_APP")
    # Lifted code includes only the runtime header and its own headers; the host also sees every header of
    # android/ (an edit of the renderer's headers does not rebuild the lifted code).
    def digest_of(paths):
        inputs = hashlib.sha256((str(clang) + compiler).encode())
        for path in paths:
            inputs.update(str(path).encode())
            inputs.update(path.read_bytes())
        return inputs.digest()
    runtime_headers = sorted((ROOT / "android/runtime").glob("*.h"))
    # Recognize existing cache stamps once, then migrate to precise dependencies.
    # Object hashes and the entire former input digest must still match.
    legacy_generated_digest = digest_of(runtime_headers + sorted(generated.rglob("*.h")) + [filtered_modules, prepared_images])
    generated_digest = digest_of(runtime_headers + [filtered_modules, prepared_images])
    header_digests = {}
    host_headers = sorted((ROOT / "android").rglob("*.h")) + [filtered_modules, prepared_images, BASE_PORT / "reference/ut3/reference/dlmalloc/malloc.c", VK_SHADERS,
                                                                    ROOT / "android/host/bioshock_fmod_dsp.c"]      # included by bioshock_offlock_dsp.c
    host_headers.extend(LAUNCHER / "native" / name for name in launcher_headers)
    host_digest = digest_of(host_headers)
    tasks = []
    generated_flags = common + ["-w", "-DRECOMP_GENERATED_CODE", "-DRECOMP_GUEST_STATE_SEPARATE",
                                "-mllvm", "-basic-aa-separate-storage", "-include",
                                (ROOT / "android/runtime/guest_state_prefix.h").as_posix()]
    x87_map, x87_receipt = {}, None
    if args.x87_locals or args.x87_check:
        x87_map, x87_receipt = x87_sources(generated, lifted, out.parent / "x87src")
        x87_receipt["check"] = args.x87_check
        print(f"x87 locals: {x87_receipt['sources']} sources, {x87_receipt['bodies']}", flush=True)
    import offlock_sources
    offlock = offlock_sources.build(generated, lifted, x87_map, out.parent / "offlock")
    # The call-site seams of the renderer go into copies of their sources (after the x87 rewrite).
    seam_folder = out.parent / "seamsrc"
    # Seams that only pass C arguments are ordinary text for tools/state_rewrite.py: also in the sources it analyses.
    before_seams, plain_seams = dict(x87_map), set()
    if args.state_locals:
        import state_locals
        host_folders = [ROOT / "android/host", ROOT / "android/render10"]
        plain_seams = state_locals.argument_only_seams(SEAMS, host_folders)
    seam_hits = {seam[0]: [] for seam in SEAMS}     # one pass over the sources instead of one per seam
    for source in lifted:
        if source != filtered_dispatch:
            text = source.read_text(errors="replace")
            for address, hits in seam_hits.items():
                if "/* 0x%08X:" % address in text:
                    hits.append(source)
    for seam in SEAMS:
        # (address, before, after[, copies[, places]]): a body the generator also inlined into a caller (a tail jump
        # into it) is emitted once per copy, and every copy gets the seam. copies: sources, places: in all of them together.
        address, before, after = seam[:3]
        copies = seam[3] if len(seam) > 3 else 1
        places = seam[4] if len(seam) > 4 else copies
        hits = seam_hits[address]
        if len(hits) != copies:
            raise ValueError("seam %08X found in %d generated sources, expected %d" % (address, len(hits), copies))
        found = sum(x87_map.get(s, s).read_text(errors="replace").count(before) for s in hits)
        if found != places:
            raise ValueError("seam %08X found %d times, expected %d" % (address, found, places))
        for source in hits:
            maps = [(x87_map, seam_folder)] + ([(before_seams, out.parent / "plainseamsrc")] if address in plain_seams else [])
            for sources, folder in maps:
                text = sources.get(source, source).read_text(errors="replace")
                if not text.count(before):
                    raise ValueError("seam %08X emission changed" % address)
                target = folder / source.relative_to(generated)
                target.parent.mkdir(parents=True, exist_ok=True)
                patched = text.replace(before, after)
                if not target.is_file() or target.read_text(errors="replace") != patched:
                    target.write_text(patched)
                sources[source] = target
    state_receipt = None
    if args.state_locals:
        import state_rewrite
        x87_map, state_receipt = state_rewrite.rewrite_sources(
            [(s.parent.name, s, before_seams.get(s, s), x87_map.get(s, s)) for s in lifted if s != filtered_dispatch],
            [seam for seam in SEAMS if seam[0] not in plain_seams], host_folders, out.parent / "statesrc", out.parent / "state",
            generated, args.jobs, registers=args.state_registers)
        print(f"state locals: {state_receipt['bodies']}, {len(plain_seams)} seams of {len(SEAMS)} are plain text", flush=True)
        if args.state_registers:
            x87_map[filtered_dispatch] = filtered_dispatch.with_name("dispatch_registers.c")
            state_rewrite.rewrite_dispatch(filtered_dispatch, x87_map[filtered_dispatch], state_receipt["tables"])
        if args.state_registers and args.pgo_use:
            import inline_copies
            import text_order
            entries = text_order.profile_heat(next(clang.parent.glob("llvm-profdata*")), args.pgo_use, blocks=False)
            rewritten = {s: t for s, t in x87_map.items() if t.is_relative_to(out.parent / "statesrc")}
            x87_map = {**x87_map, **inline_copies.add_copies(rewritten, entries, out.parent / "inlinesrc", out.parent / "statesrc",
                                                             log=lambda text: print(text, flush=True))}
    # No SLP: joining words that other code just stored one by one into one vector load defeats store forwarding.
    # A section per function: the linker then places hot callers and callees together (call graph profile of the PGO data).
    # Blocks the training never reached go to sections of their own.
    locals_flags = generated_flags[:-2] + ["-fno-slp-vectorize", "-ffunction-sections"]
    if args.pgo_use and args.state_registers:
        locals_flags.append("-fsplit-machine-functions")
    if args.state_registers:        # an argument nobody reads is passed undefined (RC_ANY)
        locals_flags += ["-DRC_REGISTERS", "-Xclang", "-no-enable-noundef-analysis"]
    locals_flags += ["-include", (ROOT / "android/runtime/guest_locals_prefix.h").as_posix()]
    for source in lifted:
        headers = tuple(lifted_headers(source, generated))
        if headers not in header_digests:
            header_digests[headers] = digest_of(headers)
        source_digest = generated_digest + header_digests[headers]
        flags = (common + ["-w", "-DRECOMP_GENERATED_CODE"] if source == filtered_dispatch
                 else locals_flags if args.state_locals else generated_flags)
        if source == filtered_dispatch:
            flags = flags + ["-I" + str(generated)]
        if source in x87_map:
            # The copy includes its module's headers by quoted name.
            flags = flags + ["-I" + str(source.parent)] + (["-DRECOMP_PROTOCOL_CHECK"] if args.x87_check else [])
            source = x87_map[source]
            if args.state_locals and source.name != "dispatch_registers.c" and source.read_bytes().startswith(state_rewrite.SEPARATE_STATE.encode()):
                flags = flags + ["-DRC_SEPARATE_STATE"]
        tasks.append((source, flags, source_digest))
    for source, module_folder in offlock:
        # Without the forced prefix header: the source names its private registers first, then includes it.
        flags = generated_flags[:-2] + ["-I" + str(module_folder)]
        tasks.append((source, flags, generated_digest + header_digests[tuple(lifted_headers(module_folder / "functions_0000.c", generated))] + host_digest))
    lifted_sources = {source for source, _, _ in tasks}
    ut3_only_host = {"touch_game.c", "touch_menu.c", "ui_hud.c", "ui_camera.c", "ui_list_scale.c", "loading.c"}
    host_flags = ["-I" + str(filtered), "-I" + str(LAUNCHER / "native")] + common + [
        "-std=gnu11", "-Wall", "-Wno-unused-function", "-Wno-unused-variable"]
    for source in sorted((ROOT / "android/host").glob("*.c")):
        if source.name in ut3_only_host:
            continue
        flags = list(host_flags)
        if source.name == "openal.c":
            flags.append("-I" + str(BASE_PORT / "reference/openal-soft/source/include"))
        tasks.append((source, flags, host_digest))
    render_flags = host_flags + ["-Iandroid/render10", "-I" + str(VK_SHADERS.parent)]
    for source in sorted((ROOT / "android/render10").glob("*.c")):
        tasks.append((source, render_flags, host_digest))

    def compile_one(task):
        source, flags, base_digest = task
        relative = source.relative_to(ROOT)
        obj = out.parent / "obj" / relative.with_suffix(".o")
        obj.parent.mkdir(parents=True, exist_ok=True)
        stamp = obj.with_suffix(".json")
        included = {
            "core.c": ["android/host/callsite_cache.inc", "android/host/guest_registers.inc"],
        }
        extra = b"".join((ROOT / name).read_bytes() for name in included.get(source.name, ()))
        if source.name == "openal.c":
            extra = b"".join(header.read_bytes() for header in
                             sorted((BASE_PORT / "reference/openal-soft/source/include").rglob("*.h")))
        digest = object_cache_key(base_digest, source.read_bytes(), flags, extra, profile_input)
        if stamp.exists() and obj.exists():
            cached = json.loads(stamp.read_text())
            object_matches = cached.get("object") == sha(obj)
            if cached.get("input") == digest and object_matches:
                return obj, True, source in lifted_sources
            legacy = object_cache_key(legacy_generated_digest, source.read_bytes(), flags, extra, profile_input)
            if source in lifted_sources and cached.get("input") == legacy and object_matches:
                stamp.write_text(json.dumps({"input": digest, "object": cached["object"]}))
                return obj, True, True
        result = subprocess.run([str(clang), *flags, "-c", str(source), "-o", str(obj)],
                                cwd=ROOT, text=True, capture_output=True)
        if result.returncode:
            raise RuntimeError(f"compile failed: {relative}\n{result.stdout}{result.stderr}")
        if result.stderr:
            print(result.stderr.rstrip(), flush=True)
        stamp.write_text(json.dumps({"input": digest, "object": sha(obj)}))
        return obj, False, source in lifted_sources

    objects, cached = [], 0
    lifted_objects = set()
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        futures = [pool.submit(compile_one, task) for task in tasks]
        for index, future in enumerate(as_completed(futures), 1):
            try:
                obj, reused, is_lifted = future.result()
            except BaseException:
                for pending in futures:
                    pending.cancel()
                assert all(pending.running() or pending.done() for pending in futures), "compile failure left queued tasks"
                raise
            objects.append(obj)
            if is_lifted:
                lifted_objects.add(obj)
            cached += reused
            if index % 25 == 0 or index == len(tasks):
                print(f"compiled {index}/{len(tasks)} ({cached} cached)", flush=True)
    if any(sha(path) != digest for path, digest in pinned.items()):
        raise ValueError("Generated module report, dispatch or PE image changed during compilation")
    if launcher_headers != launcher_native_inputs():
        raise ValueError("Launcher headers changed during native compilation")
    objects.sort()
    response = out.parent / "link.rsp"
    response.write_text("\n".join('"' + p.as_posix() + '"' for p in objects))
    # A GNU build ID lets simpleperf/perfetto and llvm-symbolizer match a profile or a crash log to the
    # exact unstripped copy (wiki note 13, PF5c); the stripped shipping copy keeps the same note.
    packed = False
    with tempfile.TemporaryDirectory(prefix="link-", dir=out.parent) as temporary:
        link_dir = Path(temporary)
        # Keep the object order identical with and without CFI.
        inputs = link_objects(objects, lifted_objects, out.parent / "obj", link_dir / "lifted",
                              clang.with_name("llvm-objcopy.exe"), args.jobs,
                              keep_lifted_cfi=args.keep_lifted_cfi)
        if not args.keep_lifted_cfi:
            response = link_dir / "link.rsp"
            response.write_text("\n".join('"' + p.as_posix() + '"' for p in inputs))
        link = [str(clang), common[0], "-Wl,-z,max-page-size=16384", "-Wl,--build-id=sha1",
                *(["-shared", "-Wl,-z,defs"] if args.shared else []), "@" + str(response),
                "-lm", "-ldl", "-llog", "-landroid", "-lEGL", "-lGLESv3", "-laaudio", "-lz"]
        if args.pgo_gen:
            link.insert(2, "-fprofile-instr-generate")
        if args.state_locals and args.pgo_use:
            import text_order
            first, order = link_dir / "first.so", out.parent / "text_order.txt"
            subprocess.run([*link, "-o", str(first)], cwd=ROOT, check=True)
            print(f"text order: {text_order.write_order(clang.parent, first, args.pgo_use, order)} trained bodies", flush=True)
            first.unlink()
            link += ["-Wl,--symbol-ordering-file=" + str(order), "-Wl,--no-warn-symbol-ordering"]
        if args.shared:
            packed = link_shipping_library(link, out)
        else:
            subprocess.run([*link, "-o", str(out)], cwd=ROOT, check=True)
    receipt = {"output": str(out), "sha256": sha(out), "compiler": compiler,
               "target": common[0].split("=", 1)[1], "cflags": common, "generated_cflags": generated_flags,
               "excluded_modules": sorted(EXCLUDED_MODULES), "dispatch_entries": dispatch_count,
               "renderer": "OpenGL ES 3.2 and Vulkan 1.1 or 1.0 with VK_KHR_maintenance1 (android/render10)",
               "sources": len(tasks), "cached": cached, "packed_dynamic_relocations": packed,
               "keep_lifted_cfi": args.keep_lifted_cfi,
               "generated": str(generated), "shared": args.shared,
               "native_dependencies": {input_key(path): digest for path, digest in native_pinned.items()},
               "launcher_native_headers": launcher_headers,
               "x87_locals": x87_receipt, "state_locals": state_receipt,
               "whole_game": "NOT YET VERIFIED"}
    out.with_suffix(".json").write_text(json.dumps(receipt, indent=2) + "\n")
    print(json.dumps(receipt, indent=2))


if __name__ == "__main__":
    main()
