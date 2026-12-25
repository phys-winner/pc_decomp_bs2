#!/usr/bin/env python3
"""FName from a string (10D15900) with void_bs2_name_skip against the lifted original, on a real table of names.

    python tests/test_bs2_names.py OLD.so NEW.so TABLES.pickle FACTS.pickle [steps]

Names in few hash chains (about 20 entries each) are looked up in random case, as unknown names, with a number at the end and in all three
modes, while entries are removed and added again between the calls (same index, same address, other text; same text elsewhere). The memo of
NEW lives on over all steps. Compared: result, registers, stack pointer, memory, calls. A second round runs with the CRT's locale flag set."""
import pickle
import random
import sys
from pathlib import Path

import numpy as np

sys.path[:0] = [str(Path(__file__).resolve().parent), str(Path(__file__).resolve().parent.parent / 'tools')]
import state_locals_compare as T  # noqa: E402

HEADS, TAILS, NAMES, CRC, LOCALE = 0x119A9360, 0x119A5360, 0x119AD368, 0x11854298, 0x1009406C
ENTRIES, ARRAY, TEXT, OUT = 0x40000000, 0x48000000, 0x4A000000, 0x4B000000
BODY = 'sub_10D15900'
OPEN = {'sub_10901CB0', 'sub_1001485B', 'sub_10D15500', 'sub_10D11B80', 'sub_10D155C0', 'sub_10D11B60'}


class Memory(dict):
    """Guest pages of the test; everything else comes from the world's own pages."""
    def put(self, va, data):
        for i, byte in enumerate(data):
            self.setdefault((va + i) & ~4095, bytearray(4096))[(va + i) & 4095] = byte

    def word(self, va, value):
        self.put(va, value.to_bytes(4, 'little'))


class Names:
    def __init__(self, memory, rnd):
        self.m, self.rnd = memory, rnd
        self.crc = [rnd.getrandbits(32) for _ in range(256)]
        for i, v in enumerate(self.crc):
            memory.word(CRC + 4 * i, v)
        for i in range(0x1000):
            memory.word(HEADS + 4 * i, 0)
            memory.word(TAILS + 4 * i, 0)
        self.chains, self.index, self.free, self.next = {}, {}, [], ENTRIES
        self.buckets = rnd.sample(range(4096), 24)
        memory.word(NAMES, ARRAY)

    def hash(self, text):
        h = 0
        for ch in text:
            c = ord(ch) - 32 if 'a' <= ch <= 'z' else ord(ch)
            i = (c ^ h) & 255
            h = h >> 8 ^ self.crc[i]
            i = (c >> 8 ^ h) & 255
            h = h >> 8 ^ self.crc[i]
        return h

    def fresh(self):
        """A text that falls into one of the few chains and is not in the table."""
        while True:
            text = ''.join(self.rnd.choice('abcdefXYZ_ [`{@\u00c4\u0436019') for _ in range(self.rnd.randrange(1, 12)))
            b = self.hash(text) & 0xFFF
            if b in self.buckets and not any(t.lower() == text.lower() for _, _, t in self.chains.get(b, ())) and text[-1] not in '019':
                return text, b

    def link(self):
        for b in self.buckets:
            chain = self.chains.get(b, [])
            at = [e[0] for e in chain] + [0]
            self.m.word(HEADS + 4 * b, at[0])
            self.m.word(TAILS + 4 * b, at[-2] if chain else 0)
            for (va, _, _), after in zip(chain, at[1:]):
                self.m.word(va + 12, after)

    def add(self, text, b, slot=None):
        if slot is None:
            slot = (self.next, len(self.index))
            self.next += 64
        va, index = slot
        self.index[index] = va
        self.m.put(va, b''.join(x.to_bytes(4, 'little') for x in (index, 0x70010, 0, 0)) + text.encode('utf-16le') + b'\0\0')
        self.m.word(ARRAY + 4 * index, va)
        self.m.word(NAMES + 4, max(self.index) + 1)
        self.chains.setdefault(b, []).append((va, index, text))

    def remove(self):
        b = self.rnd.choice([b for b, c in self.chains.items() if len(c) > 4])
        chain = self.chains[b]
        va, index, text = chain.pop(self.rnd.randrange(len(chain)))
        self.m.word(ARRAY + 4 * index, 0)
        if self.rnd.random() < 0.4:                 # freed memory: somebody else's, or still with the old text in it
            self.m.put(va, bytes(self.rnd.getrandbits(8) for _ in range(48)))
        return (va, index), text, b


class World(T.World):
    memory, call = None, None

    def page(self, va):
        found = self.memory.get(va & ~4095)
        return np.frombuffer(bytes(found), np.uint8) if found is not None else super().page(va)

    def prepare(self, name, seed):
        super().prepare(name, seed)
        if self.call:
            top = self.esp - T.STACK + T.HEAP_PAGES * T.PAGE
            self.entry[1] = OUT
            self.poison.pop(1, None)
            self.fixed[top + 4:top + 20].view('<u4')[:] = self.call


class Tester(T.Tester):
    loops, left, found = [0, 0], 0, False

    def compare(self, name):
        """The only wanted difference: the number of loop iterations (what the yield counter counts)."""
        a, b = self.old.globals['g_backedges'], self.new.globals['g_backedges']
        self.loops = [self.loops[0] + int(a[0]), self.loops[1] + int(b[0])]
        b[0] = a[0]
        # An unknown name: ecx is what the last _wcsicmp left. All three callers (10D15B50, 10D15BE0, 10D15C60) call LeaveCriticalSection
        # next, which takes no register, and load ecx anew.
        a, b = self.old.globals['g_ecx'], self.new.globals['g_ecx']
        if not self.found and a[0] != b[0]:
            self.left += 1
            b[0] = a[0]
        return super().compare(name)


def main():
    sys.stdout.reconfigure(encoding='utf-8')
    old, new, tables, facts = sys.argv[1:5]
    steps = int(sys.argv[5]) if len(sys.argv) > 5 else 3000
    t = Tester(old, new, pickle.loads(Path(tables).read_bytes()), pickle.loads(Path(facts).read_bytes()), 0x10000)
    t.world.__class__ = World
    t.world.yield_every = T.YIELD_LEFT      # no thread switch in here: NEW runs fewer loop iterations, so it would come later
    memory, rnd = Memory(), random.Random(5)
    w, names = t.world, Names(memory, rnd)
    w.memory = memory
    for i in range(0, 0x1000, 4):
        memory.word(0x10094000 + i, 0)
    for _ in range(480):
        names.add(*names.fresh())
    names.link()
    t.real |= OPEN
    seen = dict.fromkeys(('equal', 'found', 'none', 'removed', 'reused', 'returned'), 0)
    invalid, waiting = {}, []
    for step in range(steps):
        k = rnd.random()
        if k < 0.10:
            waiting.append(names.remove())
            seen['removed'] += 1
        elif k < 0.20 and waiting:
            slot, text, b = waiting.pop(rnd.randrange(len(waiting)))
            if rnd.random() < 0.5:
                names.add(*names.fresh(), slot)                     # another name takes index and memory
                seen['reused'] += 1
            else:
                names.add(text, b, slot if rnd.random() < 0.5 else None)
                seen['returned'] += 1
        names.link()
        known = [e for b in names.buckets for e in names.chains.get(b, ())]
        if rnd.random() < 0.8:
            text = known[rnd.randrange(len(known)) if rnd.random() < 0.5 else rnd.randrange(24)][2]
            text = ''.join(c.swapcase() if c.isascii() and rnd.random() < 0.3 else c for c in text)
        elif waiting and rnd.random() < 0.6:
            text = rnd.choice(waiting)[1]                           # a name that was removed: the memo may still know it
        else:
            text = names.fresh()[0]
        memory.word(LOCALE, int(step >= steps * 9 // 10))
        at = TEXT + 2 * rnd.randrange(64) + rnd.randrange(2)
        memory.put(at, text.encode('utf-16le') + b'\0\0')
        w.call = (at, rnd.choice((0, 0, 5)), rnd.choice((0, 0, 1, 2)), rnd.randrange(2))
        found = t.found = any(e[2].lower() == text.lower() for e in known)
        verdict = t.sample(BODY, T.WIDE + step)
        if verdict is None:
            seen['equal'] += 1
            seen['found' if found else 'none'] += 1
        elif verdict.startswith('invalid'):
            invalid[verdict] = invalid.get(verdict, 0) + 1
        else:
            print('step', step, repr(text), [hex(x) for x in w.call], verdict)
            return 1
    print(steps, 'steps:', seen, 'invalid', invalid, 'longest chain', max(map(len, names.chains.values())),
          'loop iterations OLD / NEW', t.loops, 'unknown names with another ecx', t.left)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
