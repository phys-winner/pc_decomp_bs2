"""Build the offline shader translator (DXVK DXBC compiler + SPIRV-Cross) from the submodules in reference/.
Invoke ONLY under tools/build_lock.py run --name W14 -- python -B tools/shaderlib10/build_host.py.
All generated files stay in build/render10/shaderlib.
"""
import concurrent.futures, hashlib, json, os, shutil, subprocess
from pathlib import Path
ROOT = Path(__file__).resolve().parents[2]
REF = ROOT
WORK = ROOT / 'build/render10/shaderlib'
TREE = WORK / 'tree'
DXVK = REF / 'reference/dxvk'
SPIRV_CROSS = REF / 'reference/spirv-cross'
COMPAT = ROOT / 'tools/shaderlib10/compat'
def sha(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


def zig():
    found = os.environ.get("ZIG") or shutil.which("zig")
    if not found:
        raise RuntimeError("zig (0.16) is required for the host translator: set ZIG or put zig on PATH")
    return found

def compiler_tree():
    """src/{dxbc,spirv,util} of pristine DXVK 2.4.1, then the stand-ins of tools/shaderlib10/compat."""
    pins = json.loads((ROOT / "tools/shaderlib10/dxvk-pins.json").read_text())["source_files"]
    files = {}
    for sub in ("dxbc", "spirv", "util"):
        for p in (DXVK / "src" / sub).rglob("*"):
            if p.is_file() and p.suffix in (".h", ".cpp", ".c"):
                name = p.relative_to(DXVK).as_posix()
                data = p.read_bytes()
                if name in pins and hashlib.sha256(data.replace(b"\r\n", b"\n")).hexdigest() != pins[name]:
                    raise ValueError("DXVK source hash mismatch: " + name)
                files[p.relative_to(DXVK / "src").as_posix()] = data
    for p in COMPAT.rglob("*"):
        if p.is_file() and p.suffix in (".h", ".cpp") and p.parent != COMPAT:
            files[p.relative_to(COMPAT).as_posix()] = p.read_bytes()
    for name, data in files.items():
        target = TREE / name
        if not target.exists() or target.read_bytes() != data:
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(data)
    sources = sorted(TREE / n for n in files if n.endswith(".cpp") and n.split("/")[0] in ("dxbc", "spirv"))
    # SPIRV-Cross, with one overlay: demote-to-helper (DXVK's discard) becomes GLSL's discard, which is
    # what OpenGL ES and Vulkan 1.1 drivers without VK_EXT_shader_demote_to_helper_invocation have.
    cross_dir = TREE / "spirv-cross"
    cross_dir.mkdir(parents=True, exist_ok=True)
    for p in SPIRV_CROSS.iterdir():
        if p.suffix in (".h", ".hpp", ".cpp"):
            data = p.read_text(encoding="utf-8")
            if p.name == "spirv_glsl.cpp":
                for before, after in CROSS_OVERLAY:
                    if data.count(before) != 1:
                        raise ValueError("SPIRV-Cross overlay context mismatch: " + before[:60])
                    data = data.replace(before, after)
            target = cross_dir / p.name
            if not target.exists() or target.read_text(encoding="utf-8") != data:
                target.write_text(data, encoding="utf-8", newline="\n")
    cross = [cross_dir / n for n in ("spirv_cfg.cpp", "spirv_cross.cpp", "spirv_cross_parsed_ir.cpp",
                                     "spirv_cross_util.cpp", "spirv_glsl.cpp", "spirv_parser.cpp")]
    return sources + cross + [COMPAT / "util_log.cpp", ROOT / "tools/shaderlib10/bs_shaderc.cpp"]

CROSS_OVERLAY = [
    ("\tcase OpDemoteToHelperInvocationEXT:\n\t\tif (!options.vulkan_semantics)\n"
     "\t\t\tSPIRV_CROSS_THROW(\"GL_EXT_demote_to_helper_invocation is only supported in Vulkan GLSL.\");\n"
     "\t\trequire_extension_internal(\"GL_EXT_demote_to_helper_invocation\");\n"
     "\t\tstatement(backend.demote_literal, \";\");\n\t\tbreak;\n",
     "\tcase OpDemoteToHelperInvocationEXT:\n\t\tstatement(\"discard;\");\n\t\tbreak;\n"),
    ("\t\tif (!options.vulkan_semantics)\n"
     "\t\t\tSPIRV_CROSS_THROW(\"GL_EXT_demote_to_helper_invocation is only supported in Vulkan GLSL.\");\n"
     "\t\trequire_extension_internal(\"GL_EXT_demote_to_helper_invocation\");\n"
     "\t\t// Helper lane state with demote is volatile by nature.\n"
     "\t\t// Do not forward this.\n"
     "\t\temit_op(ops[0], ops[1], \"helperInvocationEXT()\", false);\n",
     "\t\temit_op(ops[0], ops[1], \"gl_HelperInvocation\", false);\n"),
]

def host_exe():
    """The translator for the PC, built with zig's clang for x86_64-windows-gnu (Itanium ABI: DXVK
    allocates SPIR-V ids inside call arguments, so the evaluation order must match the device's)."""
    sources = compiler_tree()
    includes = [TREE, DXVK / "include/vulkan/include", DXVK / "include/spirv/include", TREE / "spirv-cross"]
    flags = ["-target", "x86_64-windows-gnu", "-std=c++17", "-O2", "-w", "-DVK_NO_PROTOTYPES", "-DNDEBUG", "-DNOMINMAX",
             *["-I" + str(p) for p in includes]]
    digest = hashlib.sha256(json.dumps(flags).encode())
    for d in includes:
        for p in sorted(Path(d).rglob("*.h*")):
            digest.update(p.as_posix().encode() + sha(p).encode())
    headers = digest.hexdigest()
    objdir = WORK / "obj"
    objdir.mkdir(parents=True, exist_ok=True)

    def one(src):
        key = hashlib.sha256((sha(src) + headers).encode()).hexdigest()[:16]
        obj = objdir / ("%s-%s.o" % (src.stem, key))
        if not obj.exists():
            tmp = obj.with_suffix(".tmp.o")
            done = subprocess.run([zig(), "c++", *flags, "-c", str(src), "-o", str(tmp)], capture_output=True, text=True)
            if done.returncode:
                raise RuntimeError("compile failed: %s\n%s" % (src, done.stderr[-6000:]))
            tmp.replace(obj)
        return obj

    with concurrent.futures.ThreadPoolExecutor(max_workers=1) as pool:
        objects = list(pool.map(one, sources))
    exe = WORK / "bs_shaderc.exe"
    subprocess.run([zig(), "c++", "-target", "x86_64-windows-gnu", *map(str, objects), "-o", str(exe)], check=True,
                   capture_output=True)
    return exe

if __name__ == '__main__':
    print(host_exe())
