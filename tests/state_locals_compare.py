"""Compare two ARM64 builds of the lifted code function by function in Unicorn (no device).

    python tests/state_locals_compare.py OLD.so NEW.so TABLES.pickle SOURCES_FOLDER [--samples 6] [--only sub_X,...]

OLD keeps every guest register in globals, NEW was built with --state-locals; TABLES are the summaries the rewrite used.
Every lifted function runs alone on the same random guest state in both builds. Its callees are models:

 * the inputs the summary names (use_in, cs_in), esp and the order of the calls must agree;
 * a model writes random results. In NEW it writes only what the summary says is read after the call and fills every
   other unit it may change with garbage, so a caller that needs more than it declared is found;
 * at entry of NEW every unit the summary does not call an input holds garbage, so a body that reads more is found.

At the end the outputs of the summary, the callee-saved registers, esp, the x87 window and all guest memory above the
final stack pointer must agree. A sample whose OLD run faults, or does not leave a balanced stack (the model guesses how
many arguments an unknown callee pops), proves nothing and counts as invalid.
"""
import argparse
import bisect
from collections import Counter, defaultdict
import ctypes
import json
import math
from multiprocessing import Pool
from pathlib import Path
import pickle
import random
import re
import struct
import sys
import time

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import state_locals as S

GUEST = 0x2000000000
IMAGE = 0x10000000
STACK_HOST = 0x70000000
PAGE = 4096
HEAP, HEAP_PAGES = 0x30000000, 64
STACK, STACK_PAGES = 0x02000000, 32
TEB = 0x7FFD0000
TOP = 0x7FFE0000
WIDE = 1000         # samples from this seed on: memory everywhere, so that any number works as a pointer. The new build adds
                    # displacements below 64 KiB on the host side: the first and last 64 KiB are also mapped beyond the other end of
                    # the window, where such a sum lands instead of wrapping (in the game both places fault).
M32 = 0xFFFFFFFF
YIELD_LEFT = 48
RETADDR = 0xDEAD0000
NORETURN = 0xDEADBEE0       # stands for an import that never comes back

IMPORT_MATH = {'sin': math.sin, 'cos': math.cos, 'tan': math.tan, 'atan': math.atan, 'exp': math.exp, 'log': math.log,
               'sqrt': math.sqrt, 'floor': math.floor, 'ceil': math.ceil, 'fabs': math.fabs, 'log2': math.log2, 'log10': math.log10}


class Elf:
    def __init__(self, path):
        data = Path(path).read_bytes()
        phoff, = struct.unpack_from('<Q', data, 32)
        shoff, = struct.unpack_from('<Q', data, 40)
        phnum, _, shnum = struct.unpack_from('<HHH', data, 56)
        end = 0
        loads = []
        for i in range(phnum):
            kind, flags, off, va, _, fsize, msize, _ = struct.unpack_from('<IIQQQQQQ', data, phoff + 56 * i)
            if kind == 1:
                loads.append((off, va, fsize, flags & 1))
                end = max(end, va + msize)
        self.size = (end + 0xFFFF) & ~0xFFFF
        sections = [struct.unpack_from('<IIQQQQIIQQ', data, shoff + 64 * i) for i in range(shnum)]
        symtab = next(s for s in sections if s[1] == 2)
        dynsym = next(s for s in sections if s[1] == 11)
        table = np.frombuffer(data, np.dtype([('name', '<u4'), ('info', 'u1'), ('other', 'u1'), ('shndx', '<u2'), ('value', '<u8'),
                                              ('size', '<u8')]), symtab[5] // 24, symtab[4])
        strings = data[sections[symtab[6]][4]:sections[symtab[6]][4] + sections[symtab[6]][5]]
        self.symbols = {}
        self.sizes = {}
        for name, info, _, shndx, value, size in table.tolist():
            if shndx and (info & 15) in (0, 1, 2):
                text = strings[name:strings.index(b'\0', name)].decode()
                self.symbols[text] = value
                self.sizes[text] = size
        dynstr = data[sections[dynsym[6]][4]:]
        self.plt = []           # (GOT slot, import name)
        for s in sections:
            if s[1] == 4 and s[7] and sections[s[7]][1] in (1, 8):
                for off in range(s[4], s[4] + s[5], 24):
                    slot, info, _ = struct.unpack_from('<QQq', data, off)
                    name, = struct.unpack_from('<I', data, dynsym[4] + 24 * (info >> 32))
                    self.plt.append((slot, dynstr[name:dynstr.index(b'\0', name)].decode()))
        self.relative = []      # (slot, target) of the load-relative pointers: the GOT and tables of pointers
        for s in sections:
            if s[1] == 0x60000002:
                self.relative += [(slot, addend) for slot, info, addend in packed_relocations(data[s[4]:s[4] + s[5]]) if info == 1027]
            elif s[1] in (19, 0x6FFFFF00):
                self.relative += relr(data, s, sections)
            elif s[1] == 4:
                rows = np.frombuffer(data, '<i8', s[5] // 24 * 3, s[4]).reshape(-1, 3)
                self.relative += [(slot, addend) for slot, info, addend in rows.tolist() if info == 1027]
        self.loads = [(va, still_clock(data[off:off + size]) if code else data[off:off + size]) for off, va, size, code in loads]


def packed_relocations(data):
    """Android's packed relocation section (APS2, signed LEB128)."""
    assert data[:4] == b'APS2'
    at = 4

    def number():
        nonlocal at
        value = shift = 0
        while True:
            byte = data[at]
            at += 1
            value |= (byte & 127) << shift
            shift += 7
            if byte < 128:
                return value - (1 << shift) if byte & 64 else value
    left, offset, addend = number(), number(), 0
    while left:
        size, flags = number(), number()
        delta = number() if flags & 2 else 0
        info = number() if flags & 1 else 0
        if flags & 8:
            addend += number() if flags & 4 else 0
        else:
            addend = 0
        for _ in range(size):
            offset += delta if flags & 2 else number()
            row = info if flags & 1 else number()
            if flags & 8 and not flags & 4:
                addend += number()
            yield offset, row, addend
        left -= size


def relr(data, section, sections):
    """RELR: an even word is the address of a pointer, an odd one a bitmap of the 63 words after it. The target lies in place."""
    rows, at = [], 0

    def add(slot):
        home = next(s for s in sections if s[1] not in (0, 8) and s[3] and s[3] <= slot < s[3] + s[5])
        rows.append((slot, struct.unpack_from('<Q', data, home[4] + slot - home[3])[0]))
    for word in np.frombuffer(data, '<u8', section[5] // 8, section[4]).tolist():
        if not word & 1:
            add(word)
            at = word + 8
        else:
            for bit in range(63):
                if word >> bit + 1 & 1:
                    add(at + 8 * bit)
            at += 8 * 63
    return rows


def still_clock(code):
    """rdtsc reads cntvct_el0: a constant, the same for both builds."""
    words = np.frombuffer(code[:len(code) & ~3], '<u4').copy()
    at = words & 0xFFFFFFE0 == 0xD53BE040
    words[at] = 0xD2800000 | 0x1234 << 5 | words[at] & 31
    return words.tobytes() + code[len(words) * 4:]


class Side:
    """One build in its own emulator."""

    marks = None                # direct / indirect of each call as the other build saw it

    def __init__(self, path, new, regs=()):
        import unicorn
        from unicorn import arm64_const as A
        self.u, self.A, self.new, self.regs = unicorn, A, new, regs
        self.elf = elf = Elf(path)
        names = sorted(n for n in elf.symbols if S_NAME.match(n))
        self.names = names
        self.index = {n: i for i, n in enumerate(names)}
        self.stub = elf.size
        special = 64 + len(elf.plt)
        self.span = elf.size + ((8 * (len(names) + special) + 0xFFFF) & ~0xFFFF)
        self.store = np.zeros(self.span + PAGE, np.uint8)
        shift = -self.store.ctypes.data % PAGE
        self.image = self.store[shift:shift + self.span]
        for va, blob in elf.loads:
            self.image[va:va + len(blob)] = np.frombuffer(blob, np.uint8)
        words = self.image.view('<u4')
        words[self.stub // 4:self.span // 4:2] = 0xD4000001            # svc #0
        words[self.stub // 4 + 1:self.span // 4:2] = 0xD65F03C0        # ret
        entry = np.array([elf.symbols[n] for n in names], np.int64)
        self.entry = entry
        branch = (self.stub + 8 * np.arange(len(names)) - entry) // 4
        assert abs(branch).max() < 1 << 25
        self.first = words[entry // 4].copy()
        self.patch = (0x14000000 | (branch & 0x3FFFFFF)).astype('<u4')
        words[entry // 4] = self.patch
        self.words = words
        self.special = {}
        at = self.stub + 8 * len(names)

        def special_stub(key):
            nonlocal at
            address = at
            self.special[address] = key
            at += 8
            return address
        rows = np.array(elf.relative, np.int64).reshape(-1, 2)
        self.image.view('<u8')[rows[:, 0] // 8] = IMAGE + rows[:, 1]
        self.unknown = special_stub('unknown')
        for name in ('void_resolve_site', 'void_resolve', 'void_lift_trap', 'void_fatal', 'void_site_miss'):
            if name not in elf.symbols:
                continue
            target = special_stub(name)
            words[elf.symbols[name] // 4] = 0x14000000 | ((target - elf.symbols[name]) // 4 & 0x3FFFFFF)
            if name == 'void_site_miss':
                words[target // 4 + 1] = 0xD61F0220     # br x17: back to the caller, or into a body that runs for real
        self.yield_hook = special_stub('yield')
        for slot, name in elf.plt:
            self.image[slot:slot + 8].view('<u8')[0] = IMAGE + special_stub('import ' + name)
        uc = self.uc = unicorn.Uc(unicorn.UC_ARCH_ARM64, unicorn.UC_MODE_ARM)
        uc.mem_map_ptr(IMAGE, self.span, unicorn.UC_PROT_ALL, self.image.ctypes.data_as(ctypes.c_void_p))
        uc.mem_map(STACK_HOST, 0x100000)
        uc.mem_map(STACK_HOST + 0x200000, PAGE)
        self.exit = STACK_HOST + 0x200000
        uc.reg_write(A.UC_ARM64_REG_CPACR_EL1, 3 << 20)
        self.fixed = self.pages(HEAP_PAGES + STACK_PAGES + 1)
        self.fixed_at = [HEAP + PAGE * i for i in range(HEAP_PAGES)] + [STACK + PAGE * i for i in range(STACK_PAGES)] + [TEB]
        for base, count, first in ((HEAP, HEAP_PAGES, 0), (STACK, STACK_PAGES, HEAP_PAGES), (TEB, 1, HEAP_PAGES + STACK_PAGES)):
            uc.mem_map_ptr(GUEST + base, count * PAGE, 3, self.fixed[first * PAGE:].ctypes.data_as(ctypes.c_void_p))
        self.pool = self.pages(256)
        self.used = {}
        uc.hook_add(unicorn.UC_HOOK_INTR, self.on_stub)
        uc.hook_add(unicorn.UC_HOOK_MEM_UNMAPPED, self.on_unmapped)
        self.globals = {}
        for name in ('g_eax', 'g_ecx', 'g_edx', 'g_ebx', 'g_esp', 'g_ebp', 'g_esi', 'g_edi', 'g_flag_k', 'g_flag_a', 'g_flag_b',
                     'g_flag_cf', 'void_fpu_cmp', 'g_fs_base', 'g_backedges', 'g_fp_sp', 'g_fp_top', 'g_fpu_top_bias', 'g_mxcsr',
                     'g_cur_func'):
            self.globals[name] = self.image[elf.symbols[name]:elf.symbols[name] + 4].view('<u4')
        self.xmm = self.image[elf.symbols['g_xmm']:elf.symbols['g_xmm'] + 128].view('<u4')
        self.mm = self.image[elf.symbols['g_mm']:elf.symbols['g_mm'] + 64].view('<u8')
        self.st = self.image[elf.symbols['g_st_win']:elf.symbols['g_st_win'] + 2048].view('<u8')
        self.st_i = self.image[elf.symbols['g_st_i64_win']:elf.symbols['g_st_i64_win'] + 2048].view('<u8')
        self.fpu16 = [self.image[elf.symbols[n]:elf.symbols[n] + 2].view('<u2') for n in ('g_fpu_cw', 'g_fpu_sw', 'g_fpu_tw')]
        self.image[elf.symbols['recomp_yield_hook']:elf.symbols['recomp_yield_hook'] + 8].view('<u8')[0] = IMAGE + self.yield_hook
        self.unit = [self.globals[n] for n in ('g_eax', 'g_ecx', 'g_edx', 'g_ebx', 'g_ebp', 'g_esi', 'g_edi', 'g_flag_k', 'g_flag_a',
                                               'g_flag_b', 'g_flag_cf', 'void_fpu_cmp')]
        self.previous = None
        self.opened = set()
        self.count = 0
        starts = [int(v) for n, v in elf.symbols.items() if n.startswith('void_registers_enter_')]
        self.enter = (min(starts), max(starts) + 0x84) if starts else (0, 0)

    def count_instructions(self):
        symbols, sizes = self.elf.symbols, self.elf.sizes
        bridge = [(symbols[n], symbols[n] + sizes[n]) for n in symbols if n.startswith('void_registers_enter')]
        entries = [symbols[n] for n in symbols if n.endswith('_v') and S_NAME.match(n[:-2])]
        if entries:
            bridge.append((min(entries), max(entries) + 16))

        def on_block(uc, address, size, data):
            if address < IMAGE + self.stub and not any(a <= address - IMAGE < b for a, b in bridge):
                self.count += size // 4
        self.uc.hook_add(self.u.UC_HOOK_BLOCK, on_block)

    def pages(self, count):
        store = np.zeros((count + 1) * PAGE, np.uint8)
        shift = -store.ctypes.data % PAGE
        return store[shift:shift + count * PAGE]

    def read_unit(self, u):
        if u < 12:
            return int(self.unit[u][0])
        if u < 20:
            return int(self.mm[u - 12])
        reg, lane = divmod(u - 20, 3)
        x = self.xmm[4 * reg:4 * reg + 4]
        return int(x[lane]) if lane < 2 else int(x[2]) | int(x[3]) << 32

    def write_unit(self, u, value):
        if u < 12:
            self.unit[u][0] = value & M32
        elif u < 20:
            self.mm[u - 12] = value & 0xFFFFFFFFFFFFFFFF
        else:
            reg, lane = divmod(u - 20, 3)
            if lane < 2:
                self.xmm[4 * reg + lane] = value & M32
            else:
                self.xmm[4 * reg + 2] = value & M32
                self.xmm[4 * reg + 3] = value >> 32 & M32

    def on_unmapped(self, uc, access, address, size, value, data):
        va = address - GUEST
        if self.world.low == 0 and -0x10000 <= va < (1 << 32) + 0x10000:
            va &= M32
        if not self.world.low <= va < self.world.top or len(self.used) >= 200:
            self.fault = va
            return False
        for page in {va & ~4095, (va + max(size, 1) - 1 & M32) & ~4095}:
            self.map(page)
        return True

    def map(self, page):
        if page in self.used or HEAP <= page < HEAP + HEAP_PAGES * PAGE or STACK <= page < STACK + STACK_PAGES * PAGE or page == TEB:
            return
        slot = len(self.used)
        if slot >= 250:
            raise MemoryError
        self.used[page] = slot
        view = self.pool[slot * PAGE:(slot + 1) * PAGE]
        view[:] = self.world.page(page)
        for at in self.places(page):
            self.uc.mem_map_ptr(at, PAGE, 3, view.ctypes.data_as(ctypes.c_void_p))

    @staticmethod
    def places(page):
        if page < 0x10000:
            return GUEST + page, GUEST + page + (1 << 32)
        return (GUEST + page, GUEST + page - (1 << 32)) if page >= 0xFFFF0000 else (GUEST + page,)

    def view(self, page):
        if page in self.used:
            slot = self.used[page]
            return self.pool[slot * PAGE:(slot + 1) * PAGE]
        if HEAP <= page < HEAP + HEAP_PAGES * PAGE:
            slot = (page - HEAP) // PAGE
        elif STACK <= page < STACK + STACK_PAGES * PAGE:
            slot = HEAP_PAGES + (page - STACK) // PAGE
        elif page == TEB:
            slot = HEAP_PAGES + STACK_PAGES
        else:
            return None
        return self.fixed[slot * PAGE:(slot + 1) * PAGE]

    def dword(self, va):
        if va & 3 or not self.world.low <= va < self.world.top:
            return None
        view = self.view(va & ~4095)
        if view is None:
            return None
        return view[va & 4095:(va & 4095) + 4].view('<u4')

    def reset(self):
        for page in self.used:
            for at in self.places(page):
                self.uc.mem_unmap(at, PAGE)
        self.used = {}

    def on_stub(self, uc, intno, data):
        pc = uc.reg_read(self.A.UC_ARM64_REG_PC)
        at = pc - 4 - IMAGE
        if not self.stub <= at < self.span:
            self.stop = 'svc %X' % at
            uc.emu_stop()
            return
        i = (at - self.stub) // 8
        try:
            if i < len(self.names):
                name = self.names[i]
                (self.registers if name in self.regs else self.model)(name)
                return
            key = self.special[at]
            if key == 'void_site_miss':
                site = uc.reg_read(self.A.UC_ARM64_REG_X4) - IMAGE
                self.target = int(self.image[site + 24:site + 28].view('<u4')[0])
                name = 'sub_%08X' % self.target
                if name in self.opened:
                    uc.reg_write(self.A.UC_ARM64_REG_X17, IMAGE + int(self.entry[self.index[name]]))
                    return
                self.registers(name if name in self.index else None, False)
                uc.reg_write(self.A.UC_ARM64_REG_X17, uc.reg_read(self.A.UC_ARM64_REG_X30))
                return
            if key == 'unknown':
                name = 'sub_%08X' % self.target
                self.model(name if name in self.index else None, False)
            elif key in ('void_resolve_site', 'void_resolve'):
                self.target = uc.reg_read(self.A.UC_ARM64_REG_X1 if key == 'void_resolve_site' else self.A.UC_ARM64_REG_X0) & M32
                self.site = uc.reg_read(self.A.UC_ARM64_REG_X0) - IMAGE if key == 'void_resolve_site' else None
                name = 'sub_%08X' % self.target
                uc.reg_write(self.A.UC_ARM64_REG_X0, IMAGE + (int(self.entry[self.index[name]]) if name in self.opened else self.unknown))
            elif key == 'yield':
                self.stop = 'yield'
                uc.emu_stop()
            elif key.startswith('import '):
                self.imported(key[7:])
            else:
                self.stop = key
                uc.emu_stop()
        except Exception as error:      # a ctypes callback must not raise
            self.stop = 'model: %r' % (error,)
            uc.emu_stop()

    def imported(self, name):
        uc, A = self.uc, self.A
        x = [uc.reg_read(r) for r in (A.UC_ARM64_REG_X0, A.UC_ARM64_REG_X1, A.UC_ARM64_REG_X2)]
        if name in ('memcpy', 'memmove', 'memset'):
            if x[2] > 0x8000:
                raise MemoryError('large ' + name)
            for base in (x[0], x[1]) if name != 'memset' else (x[0],):
                va = base - GUEST
                if x[2] and 0 <= va < 1 << 32:
                    if va < self.world.low or va + x[2] >= self.world.top:
                        raise MemoryError('fault in ' + name)
                    for page in range(va & ~4095, va + x[2], PAGE):
                        self.map(page)
            uc.mem_write(x[0], bytes(uc.mem_read(x[1], x[2])) if name != 'memset' else bytes([x[1] & 255]) * x[2])
        elif name in IMPORT_MATH or name in ('pow', 'fmod', 'atan2', 'scalbn', 'ldexp'):
            d0, = struct.unpack('<d', struct.pack('<Q', uc.reg_read(A.UC_ARM64_REG_D0)))
            d1, = struct.unpack('<d', struct.pack('<Q', uc.reg_read(A.UC_ARM64_REG_D1)))
            try:
                if name in IMPORT_MATH:
                    v = float(IMPORT_MATH[name](d0))
                elif name in ('scalbn', 'ldexp'):
                    v = math.ldexp(d0, ctypes.c_int32(x[0] & M32).value)
                else:
                    v = getattr(math, name)(d0, d1)
            except (ValueError, OverflowError):
                v = math.nan
            uc.reg_write(A.UC_ARM64_REG_D0, struct.unpack('<Q', struct.pack('<d', v))[0])
            for r in range(16, 32):     # caller-saved vector registers do not survive a libm call
                uc.reg_write(A.UC_ARM64_REG_V0 + r, 0x7FF8DEADBEEF0000 + r)
        elif name in ('_setjmp', 'setjmp', 'getenv', '__android_log_print', '__android_log_vprint', '__android_log_write'):
            uc.reg_write(A.UC_ARM64_REG_X0, 0)      # switches of the seams' host code: their defaults
        else:
            self.stop = 'import ' + name
            uc.emu_stop()

    def registers(self, name, direct=True):
        """A callee behind the register interface: x0..x3 in and out, the globals of these units are garbage after it."""
        uc, A, g = self.uc, self.A, self.globals
        order = ((A.UC_ARM64_REG_X1, 'g_eax', 0), (A.UC_ARM64_REG_X2, 'g_edx', 2), (A.UC_ARM64_REG_X3, 'g_ecx', 1))
        # called by a wrapper for a body in the old form: the wrapper stores what the callee can write and hands back, the rest keeps its value
        wrapped = name is not None and self.enter[0] <= uc.reg_read(A.UC_ARM64_REG_X30) - IMAGE < self.enter[1]
        before = {unit: int(g[unit][0]) for _, unit, _ in order}
        sp = uc.reg_read(A.UC_ARM64_REG_X0)
        if sp >> 32 != GUEST >> 32:
            raise ValueError('stack pointer %X' % sp)
        g['g_esp'][0] = sp & M32
        for reg, unit, _ in order:
            g[unit][0] = uc.reg_read(reg) & M32
        self.model(name, direct)
        t, noise = self.world.t, random.Random(len(self.events) * 7919 + 1)
        uc.reg_write(A.UC_ARM64_REG_X0, GUEST | int(g['g_esp'][0]))
        for reg, unit, u in order:
            value = int(g[unit][0])
            if name is None:
                valid = u != 1
            else:
                valid = t['out'][name] >> u & 1 and (self.written >> u & 1 or
                                                     (t['use_in'][name] | t['known_out'][name] & t['may_write'][name]) >> u & 1)
            # the compiler sees that a body in the same source returns zero-extended values; at an indirect call it cannot
            high = 0 if valid and name is not None and self.direct and self.direct[-1] else noise.getrandbits(32)
            uc.reg_write(reg, high << 32 | (value if valid else noise.getrandbits(32)))
            g[unit][0] = before[unit] if wrapped and not t['may_write'][name] >> u & 1 else noise.getrandbits(32)
        g['g_esp'][0] = noise.getrandbits(32)

    def model(self, name, direct=True):
        w, g = self.world, self.globals
        direct = direct or name in w.jumps      # OLD: a known body, although the jump goes through the resolver
        if self.marks and len(self.direct) < len(self.marks):
            direct = self.marks[len(self.direct)]
        self.direct.append(direct)
        self.written = 0
        if not direct and not self.new:     # flags, x87 compare result, MMX and XMM as the last indirect callee found them
            self.before = {u: self.read_unit(u) for u in range(7, 44)}
        esp = int(g['g_esp'][0])
        k = len(self.events)
        rnd = random.Random(w.seed * 1000003 + k * 7919)
        t_out = w.t['out'][name] if name is not None else S.VOLATILE
        if name is None and self.target == NORETURN and not direct:
            self.events.append((None, esp, (NORETURN,) * 3))
            self.stop = 'noreturn'
            self.uc.emu_stop()
            return
        if name is None:
            use, may, must, out, cs_out = S.VOLATILE, S.VOLATILE, S.VOLATILE, S.VOLATILE, 0
            pop = w.unknown_pop(k, None if self.new else self.site)
            if not self.new and self.site and self.opened <= w.helpers and self.depth.setdefault(self.site, esp) != esp:
                self.stop = 'stack drift'       # a loop whose callee pops another number of bytes than the model guessed
                self.uc.emu_stop()
                return
        else:
            t = w.t
            use = t['use_in'][name] | t['cs_in'][name]
            may, must, out, cs_out = t['may_write'][name], t['must_def'][name], t['out'][name], t['cs_out'][name]
            may &= 0 if name in COOKIES else -1
            pop = w.pops.get(name, 0)
            if name in t['noreturn']:
                self.events.append((name, esp, tuple(self.read_unit(u) for u in bits(use))))
                self.stop = 'noreturn'
                self.uc.emu_stop()
                return
        self.events.append((name, esp, tuple(self.read_unit(u) for u in bits(use))))
        if not self.new:            # flags and the like that no known code computed: left by an unknown callee
            self.vain[k] = {u for u in bits(use) if u in self.before and self.read_unit(u) == self.before[u]}
        if k > 400:
            self.stop = 'too many calls'
            self.uc.emu_stop()
            return
        for u in bits(may & S.NOCS):
            value, written = w.value(rnd), (must >> u & 1) or rnd.random() < 0.5
            garbage = rnd.getrandbits(64)
            if u == 10:
                value &= 1
            elif u == 11:
                value = rnd.choice((0, 1, 2, M32, 0x10000 | rnd.getrandbits(16) & 0x4700))
            elif u >= 12 and u != 20 and (u < 20 or (u - 20) % 3 == 2):
                value |= w.value(rnd) << 32
            self.written |= written << u
            if not self.new and u < 3:
                if not written:             # by a known callee: it hands the value through, and NEW has to pass it
                    if name is None or not direct:
                        w.stale.add(self.read_unit(u) & M32)
                elif u == 1 and (name is None or not direct):       # ecx after an unknown callee is garbage
                    w.stale.add(value & M32)
                elif name is not None and not t_out >> u & 1:       # the analysis says that nobody reads it: a stack slot may hold it
                    w.dead.add(value & M32)
            if not self.new or out >> u & 1:
                if written:
                    self.write_unit(u, value)
            elif written:
                self.write_unit(u, garbage)
        if not self.new:
            # Nobody can rely on these after a callee known by the ABI only: ecx, and eax or edx if it did not write them.
            for u in range(3):
                if (name is None or not direct) and (u == 1 or not self.written >> u & 1):
                    w.foreign.add((u, self.read_unit(u)))
        if not direct:              # called by the ABI: it restores them, however it saves them
            cs_out = 0
        elif not self.new:          # what a callee's own unknown callee may have left there is nobody's value
            self.before.update((u, self.read_unit(u)) for u in bits(must & ~may & ~127))
        for u in bits(cs_out):
            value, written = w.value(rnd), rnd.random() < 0.5
            if written or name in w.t['helper']:
                self.write_unit(u, value)
        if not self.new:                # the callee changes memory its arguments point to; NEW repeats OLD's choice
            w.touched[k] = None
            if rnd.random() < 0.4:
                for i in range(1, 4):
                    arg = self.dword(esp + 4 * i)
                    at = (int(arg[0]) & ~3) + 4 * rnd.randrange(8) if arg is not None else 0
                    if self.dword(at) is not None and not STACK <= at < esp + 16:
                        w.touched[k] = (at, w.value(rnd))
        if w.touched.get(k):
            self.map(w.touched[k][0] & ~4095)
            cell = self.dword(w.touched[k][0])
            if cell is not None:
                cell[0] = w.touched[k][1]
        g['g_esp'][0] = (esp + 4 + pop) & M32

    def open(self, names):
        """These callees run for real instead of as models."""
        for name in self.opened ^ set(names):
            i = self.index[name]
            if i == self.previous:
                self.previous = None
            self.words[self.entry[i] // 4] = self.first[i] if name in names else self.patch[i]
            at = IMAGE + int(self.entry[i])
            self.uc.ctl_remove_cache(at, at + 4)
        self.opened = set(names)

    def run(self, world, name):
        uc, A, g = self.uc, self.A, self.globals
        self.world = world
        self.events, self.stop, self.fault, self.target, self.site = [], None, None, 0, None
        self.direct, self.before, self.depth, self.vain = [], {}, {}, {}
        start = int(self.elf.symbols[name + '_v']) if name in self.regs else int(self.entry[self.index[name]])
        i = self.index[name]
        if self.previous != i:
            if self.previous is not None:
                self.words[self.entry[self.previous] // 4] = self.patch[self.previous]
                at = IMAGE + int(self.entry[self.previous])
                uc.ctl_remove_cache(at, at + 4)
            self.words[self.entry[i] // 4] = self.first[i]
            at = IMAGE + int(self.entry[i])
            uc.ctl_remove_cache(at, at + 4)
            self.previous = i
        self.fixed[:] = world.fixed
        for u, value in enumerate(world.entry):
            self.write_unit(u, value)
        if self.new:
            for u, value in world.poison.items():
                self.write_unit(u, value)
        g['g_esp'][0] = world.esp
        g['g_fs_base'][0] = TEB
        g['g_backedges'][0] = world.yield_every - YIELD_LEFT
        g['g_fp_sp'][0] = 128
        g['g_fp_top'][0] = 3
        g['g_fpu_top_bias'][0] = 0
        g['g_mxcsr'][0] = 0x1F80
        self.fpu16[0][0], self.fpu16[1][0], self.fpu16[2][0] = 0x27F, 0, world.tags
        self.st[:] = world.st
        self.st_i[:] = 0
        uc.reg_write(A.UC_ARM64_REG_SP, STACK_HOST + 0xF0000)
        uc.reg_write(A.UC_ARM64_REG_X30, self.exit)
        for r in range(8, 16):
            uc.reg_write(A.UC_ARM64_REG_V0 + r, 0x1111111111111111 * r)
        try:
            uc.emu_start(IMAGE + start, self.exit)
        except self.u.UcError as error:
            if self.stop is None:
                self.stop = 'fault' if self.fault is not None else 'error %s' % error
        if self.stop is None and uc.reg_read(A.UC_ARM64_REG_PC) != self.exit:
            self.stop = 'timeout'


# stack probes move esp by eax
PROBES = ('sub_18001DF0', 'sub_18001E30', 'sub_11119000', 'sub_111197D0', 'sub_111197E6', 'sub_202667A0', 'sub_20266C80',
          'sub_20266C96', 'sub_10001610', 'sub_10001640')
# the /GS cookie checks: they write registers only on the way to the end of the process; a model that writes some hides a lost result
COOKIES = ('sub_111195B4', 'sub_1013085D', 'sub_10009A71', 'sub_18001D30', 'sub_20266765')
EPILOGS = ('sub_10130970', 'sub_1013097F')      # _EH_epilog3_GS: they take the frame of their caller down, no model can do that
S_NAME = re.compile(r'^sub_[0-9A-F]{8}$')
SITE = re.compile(r'^(sub_[0-9A-F]{8})\._ic(?:\.(\d+))?$')
_bits = {}


def bits(mask):
    found = _bits.get(mask)
    if found is None:
        found = _bits[mask] = [i for i in range(44) if mask >> i & 1]
    return found


class World:
    """The guest state of one sample; the same for both builds."""

    def __init__(self, tables, pops, sites, images, yield_every):
        self.t, self.pops, self.sites, self.images, self.yield_every = tables, pops, sites, images, yield_every
        rng = np.random.default_rng(1)
        self.templates = []
        for _ in range(48):
            kind = rng.random(1024)
            page = np.zeros(1024, '<u4')
            pointer = (HEAP + 16 * rng.integers(0, HEAP_PAGES * PAGE // 16 - 64, 1024)).astype('<u4')
            small = rng.integers(0, 20, 1024).astype('<u4')
            real = rng.normal(0, 4, 1024).astype('<f4').view('<u4')
            noise = rng.integers(0, 1 << 32, 1024, dtype=np.uint64).astype('<u4')
            page = np.where(kind < 0.45, pointer, np.where(kind < 0.55, 0, np.where(kind < 0.72, small, np.where(kind < 0.94, real, noise))))
            self.templates.append(page.astype('<u4').view(np.uint8).copy())

    def page(self, va):
        i = bisect.bisect_right(self.images, (va, 1 << 62)) - 1
        if i >= 0:
            base, data = self.images[i][0], self.images[i][2]
            if va - base < len(data):
                return data[va - base:va - base + PAGE]
        return self.templates[(va >> 12) * 31 % 47]

    def value(self, rnd):
        k = rnd.random()
        if k < 0.45:
            return HEAP + 16 * rnd.randrange(HEAP_PAGES * PAGE // 16 - 64)
        if k < 0.60:
            return 0
        if k < 0.80:
            return rnd.randrange(1, 12)
        if k < 0.90:
            return struct.unpack('<I', struct.pack('<f', rnd.gauss(0, 3)))[0]
        return rnd.getrandbits(32)

    def unknown_pop(self, k, site):
        """Bytes an unknown callee pops: by the call site OLD's inline cache names, NEW repeats OLD's answer."""
        if k not in self.plan:
            self.plan[k] = self.sites.get(site, 0)
        return self.plan[k]

    def prepare(self, name, seed):
        self.low, self.top = (0, 1 << 32) if seed >= WIDE else (0x10000, TOP)
        self.seed = seed * 0x10001 + int(name[4:], 16)
        rnd = random.Random(self.seed)
        order = [rnd.randrange(48) for _ in range(HEAP_PAGES + STACK_PAGES + 1)]
        self.fixed = np.concatenate([self.templates[i] for i in order])
        self.esp = STACK + (STACK_PAGES - 6) * PAGE + 4 * rnd.randrange(16)
        # a return address on top and an empty handler chain
        top = (self.esp - STACK) + HEAP_PAGES * PAGE
        self.fixed[top:top + 4].view('<u4')[0] = RETADDR
        self.entry = []
        for u in range(44):
            v = self.value(rnd)
            if u == 4:                      # ebp: a frame above
                v = self.esp + 0x100 + 4 * rnd.randrange(32)
            elif u in (1, 2) and rnd.random() < 0.7:
                v = HEAP + 16 * rnd.randrange(HEAP_PAGES * PAGE // 16 - 64)
            elif u == 7:
                v = rnd.randrange(1, 6)
            elif u == 10:
                v &= 1
            elif u == 11:
                v = rnd.choice((0, 1, 2, M32, 0x4100 | 0x10000, 0x4700 | 0x10000))
            elif 12 <= u < 20 or (u >= 20 and (u - 20) % 3 == 2):
                v |= self.value(rnd) << 32
            self.entry.append(v)
        t = self.t
        needed = t['use_in'][name] | t['cs_in'][name] | (t['out'][name] & ~t['must_def'][name])
        if name in (t.get('regs') or ()):
            needed = needed & ~S.VOLATILE | (t['use_in'][name] | t['known_out'][name] & ~t['must_def'][name]) & S.VOLATILE
        # eax, ecx and edx that nobody reads as an input (`this` in ecx is one, and is often the result), or as an unknown callee left them
        self.stale = {self.entry[u] & M32 for u in range(3) if not needed >> u & 1} if t.get('registers') else set()
        self.dead = set()           # what known callees left in a register that nobody reads afterwards
        self.foreign = set()        # what unknown callees left in eax, ecx and edx
        self.poison = {u: rnd.getrandbits(64) if u >= 12 else rnd.getrandbits(32) for u in range(44) if not needed >> u & 1}
        for u in list(self.poison):
            if 12 <= u < 20 or (u >= 20 and (u - 20) % 3 == 2):
                continue
            self.poison[u] &= M32
        self.st = np.array([struct.unpack('<Q', struct.pack('<d', rnd.gauss(0, 5)))[0] for _ in range(8)] * 32, '<u8')
        self.tags = 0xFFFF & ~sum(3 << (2 * ((0 - 3 + i) & 7)) for i in range(3))


class Tester:
    def __init__(self, old, new, tables, facts, yield_every):
        self.t = tables
        self.pops, calls, images, self.jumps = facts
        bound = {slot: int(name[4:], 16) for slot, name in tables['slots'].items()}     # imports from another lifted module
        bound.update(dict.fromkeys(tables['noreturn_slots'], NORETURN))
        for slot, value in bound.items():
            for base, size, data in images:
                if base <= slot < base + len(data):
                    data[slot - base:slot - base + 4].view('<u4')[0] = value
        self.old, self.new = Side(old, False), Side(new, True, tables.get('regs') or ())
        # static recomp_icache_t _ic of the k-th indirect call of a body: sub_X._ic, sub_X._ic.N in source order
        sites, found = {}, defaultdict(list)
        for symbol, address in self.old.elf.symbols.items():
            m = SITE.match(symbol)
            if m:
                found[m[1]].append((int(m[2] or -1), address))
        for name, rows in found.items():
            pops = calls.get(name)
            if pops and len(pops) == len(rows):
                for (_, address), pop in zip(sorted(rows), pops):
                    sites[address] = pop
        self.real = set(tables['helper']) | {name for name in PROBES + EPILOGS if name in tables['modules']}
        self.world = World(tables, self.pops, sites, images, yield_every)
        self.world.helpers = self.real

    def compare(self, name):
        """None (equal), 'invalid ...' or 'DIFF ...'."""
        a, b, w, t = self.old, self.new, self.world, self.t
        if a.stop not in (None, 'yield', 'noreturn'):
            return 'invalid ' + a.stop.split(' at ')[0]
        if a.stop is None:
            want = (w.esp + 4 + self.pops.get(name, 0)) & M32
            if int(a.globals['g_esp'][0]) != want:
                return 'invalid stack'
            if not t['modules'].get(name):
                return 'invalid unknown'
            for u in bits(S.CS & ~t['cs_out'][name]):
                if a.read_unit(u) != w.entry[u]:
                    return 'invalid callee-saved'
        if a.stop != b.stop:
            return 'DIFF stop %s / %s' % (a.stop, b.stop)
        if a.events != b.events:
            for i, (x, y) in enumerate(zip(a.events, b.events)):
                if x != y and not self.tolerated(x, y, b.direct[i], a.vain.get(i, ())):
                    return 'DIFF call %d: %s / %s' % (i, show(x, t), show(y, t))
            if len(a.events) != len(b.events):
                return 'DIFF %d / %d calls' % (len(a.events), len(b.events))
        if a.stop is None:
            for u in bits(t['out'][name] | t['cs_out'][name]):
                if u in a.before and a.read_unit(u) == a.before[u]:
                    continue            # nobody's value: an unknown callee may have changed it
                if t.get('registers') and self.unreliable(u, a.read_unit(u), b.read_unit(u)):
                    continue            # nobody can rely on it (see model); readers are `push ecx` for a slot and the like
                if a.read_unit(u) != b.read_unit(u) and not self.untouched(u, a.read_unit(u), b.read_unit(u)) and not (u < 3 and not (t['known_out'] or t['out'])[name] >> u & 1
                                                             and (a.read_unit(u) in w.stale or self.stale_part(a.read_unit(u), b.read_unit(u)))):
                    return 'DIFF result %s: %X / %X' % (S.describe(1 << u), a.read_unit(u), b.read_unit(u))
            for u in bits(S.CS & ~t['cs_out'][name]):
                want = w.poison.get(u, w.entry[u])
                if b.read_unit(u) != want:
                    if w.entry[u] < 0x100:      # a model overwrote the saved value; OLD passed the check above by chance
                        return 'invalid callee-saved'
                    return 'DIFF callee-saved %s: %X, was %X' % (S.describe(1 << u), b.read_unit(u), want)
        # stopped inside a body of the register interface: esp is in a host register there (the calls compared it)
        if int(a.globals['g_esp'][0]) != int(b.globals['g_esp'][0]) and not (a.stop and self.new.regs):
            return 'DIFF esp'
        if a.stop is None or a.stop == 'yield':
            for g in ('g_fp_sp', 'g_fp_top', 'g_fpu_top_bias', 'g_mxcsr') + (() if a.stop else ('g_backedges',)):
                if a.globals[g][0] != b.globals[g][0]:
                    return 'DIFF %s: %X / %X' % (g, a.globals[g][0], b.globals[g][0])
            for i, x in enumerate(('cw', 'sw', 'tw')):
                if a.fpu16[i][0] != b.fpu16[i][0]:
                    return 'DIFF fpu %s: %X / %X' % (x, a.fpu16[i][0], b.fpu16[i][0])
            if a.stop is None and ((a.st != b.st).any() or (a.st_i != b.st_i).any()):
                live = int(a.globals['g_fp_sp'][0])
                if (a.st[live:] != b.st[live:]).any() or (a.st_i[live:] != b.st_i[live:]).any():
                    return 'DIFF x87 window'
        esp = int(a.globals['g_esp'][0])
        if a.stop and a.opened - self.real:             # stopped inside an inlined callee: its frame below the caller's need not agree
            low, high = HEAP_PAGES * PAGE, HEAP_PAGES * PAGE + w.esp - STACK
            b.fixed[low:high] = a.fixed[low:high]
        if (a.fixed != b.fixed).any():
            x, y = a.fixed.view('<u4'), b.fixed.view('<u4')
            unread = {w.entry[u] for u in w.poison if u < 7}
            initial = w.fixed.view('<u4')
            garbage = {w.poison[u] for u in w.poison if u < 7}
            for i in np.nonzero(x != y)[0].tolist():
                va = a.fixed_at[i // 1024] + 4 * (i % 1024)
                if STACK <= va < esp:
                    continue
                if int(x[i]) in w.stale and STACK <= va < w.esp:
                    continue        # `push ecx` that only moves the stack, after a call
                if int(x[i]) in w.dead and STACK <= va < w.esp:
                    self.soft.add('stack slot')
                    continue
                if a.stop and (y[i] == initial[i] or int(y[i]) in garbage) and STACK <= va < w.esp:
                    continue        # stopped inside: the slot of a dropped save
                if int(x[i]) in unread and STACK <= va < w.esp:
                    continue        # a saved copy of a register this body does not read: NEW may leave the slot alone
                return 'DIFF memory %08X: %08X / %08X' % (va, x[i], y[i])
        for page in a.used.keys() | b.used.keys():
            x, y = a.view(page) if page in a.used else w.page(page), b.view(page) if page in b.used else w.page(page)
            if (x != y).any():
                i = int(np.nonzero(x != y)[0][0])
                return 'DIFF memory %08X: %s / %s' % (page + i, x[i:i + 4].tobytes().hex(), y[i:i + 4].tobytes().hex())
        return None

    def tolerated(self, x, y, direct, vain):
        """An indirect callee is called by the ABI: it may save callee-saved registers, but they are not its input.
        Register interface: an indirect callee gets eax and edx only when the text set them since the last call, and ecx
        is garbage after an unknown callee; the old build shows a value nobody computed there."""
        if x[:2] != y[:2]:
            return False
        use = S.VOLATILE if x[0] is None else self.t['use_in'][x[0]] | self.t['cs_in'][x[0]]
        direct = direct or x[0] is not None and int(x[0][4:], 16) in self.t['slots']     # a constant target: its callers are known
        if x[0] is None and self.t.get('registers'):
            # eax and edx of a call to an unknown target: no argument registers unless the text set them (checked by plan_check)
            for u, p, q in zip(bits(use), x[2], y[2]):
                if u in (0, 2) and p != q:
                    self.soft.add('argument')
            x = (x[0], x[1], tuple(q if u in (0, 2) else p for u, p, q in zip(bits(use), x[2], y[2])))
        return all(p == q or u in vain or (self.t.get('registers') and u < 3 and self.stale_part(p, q)) or self.untouched(u, p, q) or (not direct and S.CS >> u & 1) or
                   (self.t.get('registers') and self.unreliable(u, p, q)) or
                   (self.t.get('registers') and p in self.world.stale and (u == 1 or u in (0, 2) and not direct))
                   for u, p, q in zip(bits(use), x[2], y[2]))

    def unreliable(self, u, p, q):
        """The whole value, or all but an equal al / ax (cl ...), is one nobody can rely on (World.foreign)."""
        return any(k == u and any((p ^ q) & low == 0 and (p ^ v) & ~low & M32 == 0 for low in (0, 0xFF, 0xFFFF, 0xFF00))
                   for k, v in self.world.foreign)

    def stale_part(self, p, q):
        """al or ax was set and agrees; the rest of the register is what somebody else left there in the old build."""
        return any((p ^ q) & low == 0 and any((p ^ v) & ~low & M32 == 0 for v in self.world.stale) for low in (0xFF, 0xFFFF, 0xFF00))

    def untouched(self, u, p, q):
        """Both builds still hold their entry value, which NEW was given as garbage: the unit only passes through."""
        return u in self.world.poison and p == self.world.entry[u] and q == self.world.poison[u]

    def sample(self, name, seed):
        """A compiler may inline a callee of the same source: then both builds have to run that callee for real."""
        inlined, first = self.real - {name}, None
        while True:
            self.soft = set()
            verdict, callee = self.once(name, seed, inlined)
            if callee is not None and callee not in inlined and callee != name and len(inlined) < 24 + len(self.real):
                inlined.add(callee)
                continue
            a, b = self.old, self.new
            if verdict and verdict.startswith('DIFF') and len(a.direct) == len(b.direct) and a.direct != b.direct:
                # OLD sends a tail jump to a known body through the resolver, NEW jumps: one model for both.
                a.marks = list(b.direct)
                try:
                    verdict, callee = self.once(name, seed, inlined)
                finally:
                    a.marks = None
            if verdict and verdict.startswith('DIFF'):
                # The new compiler may use what it sees of a callee in the same source (a constant result): the last known
                # callee before the difference runs for real in both builds.
                known = self.last_known(inlined | {name}, verdict)
                if known and len(inlined) < 24 + len(self.real):
                    first = first or verdict
                    inlined.add(known)
                    continue
            break
        if first and verdict and not verdict.startswith('DIFF'):
            return 'unsure ' + first
        return verdict

    def last_known(self, opened, verdict):
        a, b = self.old.events, self.new.events
        call = re.match(r'DIFF call (\d+):', verdict)
        at = int(call[1]) if call else min(len(a), len(b))
        # the callee at the difference first: the compiler passes nothing for an argument that it sees unused there
        for i in range(min(at + 1, len(b), len(self.new.direct)) - 1, -1, -1):
            if self.new.direct[i] and b[i][0] is not None and b[i][0] not in opened:
                return b[i][0]
        for i in range(min(at + 1, len(a)) - 1, -1, -1):
            if a[i][0] is not None and a[i][0] not in opened and not (i < len(b) and b[i][:2] == a[i][:2]):
                return a[i][0]
        return None

    def once(self, name, seed, inlined):
        w = self.world
        w.prepare(name, seed)
        w.plan, w.touched = {}, {}
        w.jumps = set().union(*(self.jumps.get(n, ()) for n in {name} | set(inlined)))
        self.old.open(inlined)
        self.new.open(inlined)
        try:
            self.old.run(w, name)
            if self.old.stop in (None, 'yield', 'noreturn'):
                self.new.run(w, name)
            verdict, callee = self.compare(name), None
            if verdict and verdict.startswith('DIFF'):
                a, b = self.old.events, self.new.events
                at = next((i for i, (x, y) in enumerate(zip(a, b)) if x[:2] != y[:2]), min(len(a), len(b)))
                for events, direct in ((a, self.old.direct), (b, self.new.direct)):
                    # a tail jump of OLD goes through the resolver with a known name; NEW may have a copy of that body inline
                    if at < len(events) and events[at][0] is not None and (direct[at] or events is a) and events[at][0] not in inlined:
                        callee = events[at][0]
                        break
            return verdict, callee
        finally:
            self.old.reset()
            self.new.reset()


def instructions(initial, weights, samples):
    """Executed instructions of both builds over the equal samples, per body weighted by its share of a profile."""
    start(initial)
    _tester.old.count_instructions()
    _tester.new.count_instructions()
    total = Counter()
    missing = 0
    for name, weight in weights.items():
        if name not in _tester.t['modules']:
            continue
        old = new = 0
        for seed in range(samples):
            _tester.old.count = _tester.new.count = 0
            if _tester.sample(name, seed) is None:
                old += _tester.old.count
                new += _tester.new.count
        if not old:
            missing += weight
            continue
        total['weight'] += weight
        total['new'] += weight * new / old
    print(f"profile weight {total['weight']} covered, {missing} without an equal sample: "
          f"instructions {100 * total['new'] / max(total['weight'], 1):.1f} % of the old build (callees excluded)")


def show(event, t):
    name, esp, values = event
    use = S.VOLATILE if name is None else t['use_in'][name] | t['cs_in'][name]
    return '%s esp=%X %s' % (name, esp, ' '.join('%s=%X' % (S.describe(1 << u), v) for u, v in zip(bits(use), values)))


RETURN = re.compile(r'RECOMP_FLAGS_OUT\(\); esp \+= (\d+);')
SITE_LINE = re.compile(r'RECOMP_(?:ICALL|ITAIL)\([^\n]*?(?:/\* 0x([0-9A-F]{8}):|$)', re.M)


def gather(sources, generated, pop_file, tables):
    """(bytes each body pops beyond its return address, pops of its indirect calls in source order, image pages,
    bodies each body jumps to by name)."""
    known = {int(k): v for k, v in json.loads(Path(pop_file).read_text()).items()} if pop_file else {}
    returns, tails, calls, jumps = {}, {}, {}, {}
    for path in sources:
        text = Path(path).read_text(errors='surrogateescape')
        for m in S.BODY_START.finditer(text):
            body = text[m.end():S.BODY_END.search(text, m.end()).end()]
            targets = {'sub_' + v for v in S.ITAIL_CONST.findall(body)}
            if targets:
                jumps[m[1]] = targets
            found = Counter(int(v) - 4 for v in RETURN.findall(body))
            if found:
                returns[m[1]] = found.most_common(1)[0][0]
            else:
                tail = S.ITAIL_CONST.search(body)
                if tail:
                    tails[m[1]] = 'sub_' + tail[1]
            sites = SITE_LINE.findall(body)
            if sites:
                calls[m[1]] = [known.get(int(a, 16), 0) if a else 0 for a in sites]
    for name in tails:
        seen, at = {name}, tails[name]
        while at in tails and at not in seen:
            seen.add(at)
            at = tails[at]
        if at in returns:
            returns[name] = returns[at]
    import pefile
    images = []
    for path in sorted((Path(generated) / 'input').iterdir()):
        if path.suffix.lower() not in ('.exe', '.dll'):
            continue
        pe = pefile.PE(str(path), fast_load=True)
        base = pe.OPTIONAL_HEADER.ImageBase
        for section in pe.sections:
            data = section.get_data()
            size = len(data) & ~(PAGE - 1)
            images.append((base + section.VirtualAddress, size, np.frombuffer(data[:size], np.uint8).copy()))
        pe.close()
    images.sort(key=lambda row: row[0])
    return returns, calls, images, jumps


_tester = None


def start(args):
    global _tester
    old, new, tables, facts, yield_every = args
    _tester = Tester(old, new, pickle.loads(Path(tables).read_bytes()), pickle.loads(Path(facts).read_bytes()), yield_every)


def work(task):
    names, samples, extra = task
    rows = []
    for name in names:
        good, invalid, bad, unsure = 0, Counter(), None, None
        soft = set()
        for seed in [*range(samples), *range(WIDE, WIDE + extra)]:
            if seed >= WIDE and good:
                break
            verdict = _tester.sample(name, seed)
            if verdict is None:
                good += 1
                soft |= _tester.soft
            elif verdict.startswith('invalid'):
                invalid[verdict] += 1
            elif verdict.startswith('unsure'):          # differs, and with its callees run for real the sample is invalid
                invalid['unsure result' if verdict.startswith('unsure DIFF result') else 'unsure'] += 1
                unsure = unsure or (seed, verdict)
            elif bad is None:
                bad = (seed, verdict)
        rows.append((name, good, dict(invalid), bad or (None if good else unsure), sorted(soft)))
    return rows


def main():
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('old')
    parser.add_argument('new')
    parser.add_argument('tables')
    parser.add_argument('facts', help='pickle of gather(); written when missing')
    parser.add_argument('--x87-folder', type=Path)
    parser.add_argument('--generated', type=Path)
    parser.add_argument('--pops', help='JSON {call address: bytes the callee pops} from a disassembler')
    parser.add_argument('--samples', type=int, default=6)
    parser.add_argument('--extra', type=int, default=0, help='more samples for a body without an equal one')
    parser.add_argument('--jobs', type=int, default=4)
    parser.add_argument('--every', type=int, default=1, help='test every n-th body')
    parser.add_argument('--only')
    parser.add_argument('--yield-every', type=int, default=0x10000)
    parser.add_argument('--weights', type=Path, help='JSON {body: samples}: report executed instructions instead')
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    if not Path(args.facts).is_file():
        S.ROOT, S.GENERATED = args.generated.parent, args.generated
        sources = [path for _, path, _ in S.default_sources(args.x87_folder)]
        Path(args.facts).write_bytes(pickle.dumps(gather(sources, args.generated, args.pops, None), protocol=4))
    tables = pickle.loads(Path(args.tables).read_bytes())
    initial = (args.old, args.new, args.tables, args.facts, args.yield_every)
    began = time.time()
    if args.weights:
        instructions(initial, json.loads(args.weights.read_text()), args.samples)
        return 0
    if args.only:
        start(initial)
        only = Path(args.only[1:]).read_text().split() if args.only.startswith('@') else args.only.split(',')
        rows = work((only, args.samples, args.extra))
    else:
        names = sorted(tables['modules'])[::args.every]
        chunks = [(names[i:i + 50], args.samples, args.extra) for i in range(0, len(names), 50)]
        rows = []
        with Pool(args.jobs, start, (initial,)) as pool:
            for part in pool.imap_unordered(work, chunks):
                rows += part
    invalid = Counter()
    for _, _, reasons, *_ in rows:
        invalid.update(reasons)
    bad = [row for row in rows if row[3]]
    tested = sum(1 for row in rows if row[1])
    print(f'{len(rows)} bodies, {tested} with at least one equal sample, {sum(row[1] for row in rows)} equal samples, '
          f'{len(bad)} bodies differ, {time.time() - began:.0f} s')
    print('invalid samples:', dict(invalid.most_common(12)))
    if any(row[4] for row in rows):
        print('undefined by the calling convention and different:', dict(Counter(x for row in rows for x in row[4])))
    for name, _, _, (seed, verdict), _ in bad[:40]:
        print('  ', name, seed, verdict[:300])
    if args.output:
        args.output.write_text(json.dumps(rows))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
