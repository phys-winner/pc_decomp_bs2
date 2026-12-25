"""Private copies of closed call trees of lifted code that may run with the guest machine released.

A lifted function works on global registers, so only the machine holder may run it. The decoders of FMOD (one MP3
frame, 0x10FEFBA5) and Bink (one picture, 0x1801F1F0) are closed call trees without imports: a copy of the tree
with its own registers (every register name gets a prefix) can run beside the holder on another core, as both
did on a real processor. android/host/bioshock_offlock.c picks a free copy, moves the registers in and out and
releases the machine around the call; when no copy is free the original runs under the lock.

The bodies are the ones the library is built from (after tools/x87_locals.py), without the seams.

FMOD's whole mix (10F98760: the walk over the DSP units with their callbacks, resamplers and decoders) is not closed: it
can reach an import, an allocator or a callback that is not listed. Such a call goes back under the machine
(void_bs2_offlock_out): the private registers become the machine's, the original target runs, and the copy goes on beside
the machine with the registers it left. So the list of targets decides only how fast it is, not whether it is right.
"""
import re

TREES = {
    # name: module, root, number of copies, indirect call targets
    "fmod": ("bioshock2", 0x10FEFBA5, 2, ()),
    "bink": ("binkw32", 0x1801F1F0, 1, (0x1801BCA0, 0x1801BF40)),
    "mix": ("bioshock2", 0x10F98760, 1, (
        0x10FCD576, 0x10FE5803, 0x10FD73C8,                                     # read methods of the DSP classes (vtable + 4)
        0x10F9C397, 0x10F9D4AA, 0x10F9DB0A, 0x10F9DFCF, 0x10F9EA61, 0x10FA1A1D, # the read callbacks of FMOD's own units,
        0x10FA2B27, 0x10FA2FD2, 0x10FA3618, 0x10FA4455, 0x10FA4D1E, 0x10FA5905, # in the order of their registration
        0x10FA6BBC, 0x10FA7CC5, 0x10FA89EC, 0x10FA96D7, 0x10FAAFE6, 0x10FAB498, 0x10FE104E,
        0x10FAC34D, 0x10FAC36E, 0x10FAC38F,                                     # MPEG codec: read, seek and its position callback
        0x10F9524C, 0x10F95298,                                                 # read and seek of a file in memory
        0x10F61C63)),                                                           # what every channel without a listener returns
}
# Trees that may leave: functions that always run under the machine (FMOD's allocator, which calls the game's).
OPEN = {"mix": (0x10F57202, 0x10F5743A)}
# A unit's flags are read before the rest of it: the game's thread sets "active" last (void_bs2_publish), and what this processor
# reads afterwards must not be older than the flag. The PC's processor keeps that order by itself.
ORDERED = {"mix": {0x10FCD576: "    eax = MEM32(eax + 0x110); /* 0x10FCD646: mov eax, dword ptr [eax + 0x110] */\n"}}
# ... and its flag word is changed from both sides: these functions of the tree, with this many "or" / "and" of [unit + 0x110], do it atomically.
ATOMIC_FLAGS = {"mix": {0x10FCD576: 4, 0x10FE5803: 5, 0x10FD73C8: 6}}
FLAG_CHANGE = re.compile(r"^    MEM32\((\w+) \+ 0x110\) = MEM32\(\1 \+ 0x110\) ([|&]) (\w+);", re.M)
# mov ecx, [unit + 0x110] ... and ecx, 0xffffffef; mov [unit + 0x110], ecx: as one "and".
FLAG_STORE = "    MEM32(esi + 0x110) = ecx; /* 0x10FD7AEB: mov dword ptr [esi + 0x110], ecx */\n"
# Import thunks (jmp [iat]) and the GS failure exit of the trees.
MEMMOVE_SLOT = 0x114463A4
IMPORTS = {0x11118F50: "memcpy", 0x11118F56: "memset", 0x18002250: "trap", 0x18002262: "trap", 0x18002268: "trap"}
# Bodies replaced by an inline function of android/host/offlock_native.h when it accepts the call.
NATIVE = {0x10FEBBDA: "offlock_fmod_synth()"}
# Only in the mix: the ports of bioshock_fmod_dsp.c, compiled once more for its registers (bioshock_offlock_dsp.c).
NATIVE_MIX = {va: "ol_mix0_fmod_leaf(0x%08Xu)" % va for va in (0x10FA6F7C, 0x10FE896D, 0x10FE8EAA, 0x10FED2C8)}

GLOBALS = ("g_eax g_ecx g_edx g_ebx g_esp g_ebp g_esi g_edi g_fs_base g_cur_func g_flag_k g_flag_a g_flag_b g_flag_cf "
           "g_st_win g_st_i64_win g_fp_sp g_fp_top void_fpu_cmp g_fpu_cw g_fpu_sw g_fpu_tw g_fpu_top_bias "
           "g_fp_round_mask g_fp_store_mask g_mm g_xmm g_mxcsr g_backedges recomp_yield_hook recomp_spin_hook "
           "g_mach_waiters").split()
SCALARS = ("uint32_t g_eax g_ecx g_edx g_ebx g_esp g_ebp g_esi g_edi g_fs_base g_cur_func g_flag_k g_flag_a g_flag_b g_flag_cf;"
           "int g_fp_top void_fpu_cmp;uint16_t g_fpu_cw g_fpu_sw g_fpu_tw;unsigned g_fpu_top_bias;"
           "uint64_t g_fp_round_mask g_fp_store_mask;uint32_t g_mxcsr")
BODY = re.compile(r"^void (sub_([0-9A-F]{8}))\(void\)\s*\{", re.M)


def bodies(text):
    found = {}
    for match in BODY.finditer(text):
        end = text.index("\n}", match.end())
        found[int(match[2], 16)] = text[match.start():end + 3]
    return found


def closure(root, functions, extra, outside=()):
    seen, queue = [], [root, *extra]
    while queue:
        va = queue.pop()
        if va in seen:
            continue
        if va not in functions:
            raise ValueError("offlock: %08X is not a lifted function" % va)
        seen.append(va)
        if va not in IMPORTS and va not in outside:
            queue += [int(name, 16) for name in set(re.findall(r"\bsub_([0-9A-F]{8})\b", functions[va]))]
    return sorted(seen)


HELPERS = {"void_lift_trap", "void_offlock_trap"}   # calls a copy may make besides its own tree and inline helpers


def source(name, copy, module, root, functions, indirect):
    """copy: a number, or "C" for the copy that notes every memory line it touches (compare mode)."""
    outside = OPEN.get(name)
    tree = closure(root, functions, indirect, outside or ())
    native = {**NATIVE, **(NATIVE_MIX if name == "mix" and copy != "C" else {})}
    tag = f"ol_{name}{copy}_"
    # The names: private registers and private functions.
    lines = ["/* Generated by tools/offlock_sources.py: %s, copy %s. */" % (name, copy)]
    lines += ["#define OFFLOCK_COMPARE"] if copy == "C" else []
    lines += [f"#define {g} {tag}{g}" for g in GLOBALS]
    lines += [f"#define sub_{va:08X} {tag}sub_{va:08X}" for va in tree]
    lines += ['#include "guest_state_prefix.h"', '#include "functions.h"', "#include <string.h>",
              "_Noreturn void void_offlock_trap(uint32_t va);", '#include "offlock_native.h"',
              # The shared helper writes the machine's registers, which belong to another thread here.
              "void void_cpuid_values(uint32_t func, uint32_t leaf, uint32_t r[4]);", "#undef CPUID",
              "#define CPUID(a, b, c, d) do { uint32_t _r[4]; void_cpuid_values(g_cur_func, a, _r); "
              "a = _r[0]; b = _r[1]; c = _r[2]; d = _r[3]; } while (0)",
              "#undef RECOMP_SITE_RESOLVE"]
    if outside is not None:
        lines += ["void void_bs2_offlock_out(uint32_t va, void (*store)(void), void (*load)(void));", "int ol_mix0_fmod_leaf(uint32_t va);",
                  f"void {tag}load(void);", f"void {tag}store(void);", "static uint32_t offlock_out_va;",
                  f"static void offlock_out(void) {{ void_bs2_offlock_out(offlock_out_va, {tag}store, {tag}load); }}",
                  "static void offlock_memmove(void)", "{",
                  "    const uint32_t to = MEM32(g_esp + 4u), from = MEM32(g_esp + 8u), size = MEM32(g_esp + 12u);",
                  "    void_offlock_touch_range(to, size);" if copy == "C" else "",
                  "    memmove(GPTR(to), GPTR(from), size); g_eax = to; g_esp += 4u;", "}"]
    lines += ["static recomp_func_t offlock_resolve(uint32_t va)", "{", "    switch (va) {"]
    lines += [f"    case 0x{va:08X}u: return sub_{va:08X};" for va in indirect]
    if outside is not None:
        lines += ["    }", f"    if (va == MEM32(0x{MEMMOVE_SLOT:08X}u)) return offlock_memmove;", "    offlock_out_va = va;", "    return offlock_out;", "}",
                  "#define RECOMP_SITE_RESOLVE(va) offlock_resolve(va)", ""]
    else:
        lines += ["    default: void_offlock_trap(va);", "    }", "}", "#define RECOMP_SITE_RESOLVE(va) offlock_resolve(va)", ""]
    if copy == "C":
        lines += ["#undef ADDR", "#define ADDR(va) ((uintptr_t)void_offlock_touch((uint32_t)(va)))", "#undef RECOMP_MEM_ADDR",
                  "#define RECOMP_MEM_ADDR(va) ADDR(va)", "#undef GPTR", "#define GPTR(va) ((void *)ADDR(va))"]
    for va in tree:
        body = functions[va]
        for helper in set(re.findall(r"\b(void_\w+)\s*\(", body)) - HELPERS:
            raise ValueError("offlock: %08X calls %s, which may use the machine's registers" % (va, helper))
        if outside and va in outside:
            body = f"void sub_{va:08X}(void) {{ offlock_out_va = 0x{va:08X}u; offlock_out(); }}\n"
        elif va in IMPORTS:
            kind = IMPORTS[va]
            if "_itail_tgt = (uint32_t)(MEM32(" not in body:
                raise ValueError("offlock: %08X is not an import thunk" % va)
            code = {"memcpy": "memcpy(GPTR(MEM32(g_esp + 4u)), GPTR(MEM32(g_esp + 8u)), MEM32(g_esp + 12u));",
                    "memset": "memset(GPTR(MEM32(g_esp + 4u)), (int)MEM32(g_esp + 8u), MEM32(g_esp + 12u));",
                    "trap": "void_offlock_trap(0x%08Xu);" % va}[kind]
            if copy == "C" and kind != "trap":
                code = "void_offlock_touch_range(MEM32(g_esp + 4u), MEM32(g_esp + 12u)); " + code
            tail = "" if kind == "trap" else " g_eax = MEM32(g_esp + 4u); g_esp += 4u;"
            body = f"void sub_{va:08X}(void) {{ {code}{tail} }}\n"
        elif va in native:
            enter = "    RECOMP_ENTER(0x%08Xu);\n" % va
            if body.count(enter) != 1:
                raise ValueError("offlock: entry of %08X changed" % va)
            body = body.replace(enter, enter + f"    if ({native[va]}) return;\n")
        line = ORDERED.get(name, {}).get(va)
        if line:
            if body.count(line) != 1:
                raise ValueError("offlock: the flags read of %08X changed" % va)
            body = body.replace(line, line + "    __atomic_thread_fence(__ATOMIC_ACQUIRE);\n")
        if va in ATOMIC_FLAGS.get(name, {}):
            body, count = FLAG_CHANGE.subn(lambda m: "    __atomic_fetch_%s((uint32_t *)GPTR(%s + 0x110), %s, __ATOMIC_RELAXED);"
                                           % ("or" if m[2] == "|" else "and", m[1], m[3]), body)
            if va == 0x10FD73C8:
                count += body.count(FLAG_STORE)
                body = body.replace(FLAG_STORE, "    __atomic_fetch_and((uint32_t *)GPTR(esi + 0x110), 0xFFFFFFEFu, __ATOMIC_RELAXED);\n")
            if count != ATOMIC_FLAGS[name][va]:
                raise ValueError("offlock: %08X changes the flags in %d places" % (va, count))
        lines.append(body)
    # Private registers, then the exchange with the machine's.
    scalars = [(group.split()[0], group.split()[1:]) for group in SCALARS.split(";")]
    lines += ["double g_st_win[RECOMP_X87_SLOTS];", "int64_t g_st_i64_win[RECOMP_X87_SLOTS];", "int g_fp_sp = RECOMP_X87_SLOTS / 2;",
              "uint64_t g_mm[8];", "xmm_t g_xmm[8];", "uint32_t g_backedges;", "void (*recomp_yield_hook)(void);",
              "void (*recomp_spin_hook)(void);", "volatile long g_mach_waiters;"]
    lines += [f"{kind} {', '.join(names)};" for kind, names in scalars]
    lines += [f"#undef {g}" for g in GLOBALS]
    lines += ["extern VOID_HIDDEN %s %s;" % (kind, ", ".join(names)) for kind, names in scalars if names[0] != "g_fpu_cw"]
    lines += ["extern VOID_HIDDEN uint16_t g_fpu_cw;", "extern uint16_t g_fpu_sw, g_fpu_tw;",
              "extern VOID_HIDDEN double g_st_win[RECOMP_X87_SLOTS];", "extern VOID_HIDDEN int64_t g_st_i64_win[RECOMP_X87_SLOTS];",
              "extern VOID_HIDDEN int g_fp_sp;", "extern VOID_HIDDEN uint64_t g_mm[8];", "extern VOID_HIDDEN xmm_t g_xmm[8];"]
    names = [n for _, group in scalars for n in group]
    # g_fp_sp keeps its own base: void_regs_save keeps the eight registers relative to it.
    lines += [f"void {tag}load(void)", "{"] + [f"    {tag}{n} = {n};" for n in names]
    lines += [f"    {tag}g_fp_sp = RECOMP_X87_SLOTS / 2;",
              f"    memcpy({tag}g_st_win + {tag}g_fp_sp, g_st_win + g_fp_sp, 8 * sizeof(double));",
              f"    memcpy({tag}g_st_i64_win + {tag}g_fp_sp, g_st_i64_win + g_fp_sp, 8 * sizeof(int64_t));",
              f"    memcpy({tag}g_mm, g_mm, sizeof g_mm);", f"    memcpy({tag}g_xmm, g_xmm, sizeof g_xmm);", "}"]
    lines += [f"void {tag}store(void)", "{"] + [f"    {n} = {tag}{n};" for n in names]
    lines += [f"    g_fp_sp += {tag}g_fp_sp - RECOMP_X87_SLOTS / 2;",
              f"    memcpy(g_st_win + g_fp_sp, {tag}g_st_win + {tag}g_fp_sp, 8 * sizeof(double));",
              f"    memcpy(g_st_i64_win + g_fp_sp, {tag}g_st_i64_win + {tag}g_fp_sp, 8 * sizeof(int64_t));",
              f"    memcpy(g_mm, {tag}g_mm, sizeof g_mm);", f"    memcpy(g_xmm, {tag}g_xmm, sizeof g_xmm);", "}"]
    lines += [f"void {tag}run(void) {{ sub_{root:08X}(); }}", ""]
    return "\n".join(lines)


def build(generated, lifted, mapping, folder):
    """Write the copies; returns [(source path, module folder)]."""
    folder.mkdir(parents=True, exist_ok=True)
    result = []
    for name, (module, root, copies, indirect) in TREES.items():
        functions = {}
        for path in lifted:
            if path.parent.name == module and path.name.startswith("functions_"):
                functions.update(bodies(mapping.get(path, path).read_text(errors="replace")))
        for copy in [*range(copies), "C"]:
            text = source(name, copy, module, root, functions, indirect)
            target = folder / f"offlock_{name}{copy}.c"
            if not target.is_file() or target.read_text(errors="replace") != text:
                target.write_text(text)
            result.append((target, generated / module))
    return result
