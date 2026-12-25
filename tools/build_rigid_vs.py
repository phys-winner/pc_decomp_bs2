"""android/render10/r10_rigid_vs.h: the vertex shaders of the game's caches that only transform the vertex.

A shader is listed under row k if its SV_Position is, component by component, dp4(cb0[k + i], p) with p.w = v0.w (v0 is POSITION0),
outside every loop, without relative index.  r10_scene_dirty.c computes from this what a draw can cover on the screen.  p.xyz is
  rigid     v0.xyz
  water     z + sin(v0.x * cb0[44].x * cb0[45].x) * cb0[45].z + sin(v0.y * cb0[44].x * cb0[45].y) * cb0[45].w in place of z
  fog       v0.xyz + 20 n or v0.xyz - 20 n, n = (cb0[17].w, cb0[18].x, cb0[18].y)
  particle  q = v0.xyz + u * cb0[push].xyz or v0.xyz, the first only if the constant number gate is above 0; u is the result of a
            saturated instruction, so from 0 to 1.  With across: q + a * (cos t * U - sin t * V) + b * (cos t * V + sin t * U),
            U = cb0[across].xyz, V = cb0[across + 1].xyz, a = (1 - 2 v5.w) * v4.y, b = (2 v5.z - 1) * v4.x: a sprite turned by t
Everything else (skinned, other waves, instanced) is not listed.

python -X utf8 -B tools/build_rigid_vs.py [--check]"""
import argparse, struct, sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import build_shaderlib10 as lib
from shaderlib10 import offline

OUT = Path(__file__).resolve().parents[1] / 'android/render10/r10_rigid_vs.h'
ADD, MOV, DP4, MUL, SINCOS, CUSTOM, OUTPUT_SIV, MAD, MOVC, LT = 0, 54, 17, 56, 77, 53, 103, 50, 55, 49
TEMP, INPUT, OUTPUT, LITERAL, CONSTANT, NULL, ARRAY = 0, 1, 2, 4, 8, 13, 3
IF, ELSE, ENDIF = 31, 18, 21
OPEN, CLOSE = {48, 76}, {22, 23}                               # loop, switch / endloop, endswitch
SAME_LEVEL = {2, 3, 6, 7, 8, 10, 58}                           # break, breakc, case, continue, continuec, default, nop
NOT_HERE = {4, 5, 44, 63}                                      # call, callc, label, retc
TWO_RESULTS = {38, 77, 78, 81}                                 # imul, sincos, udiv, umul


def operand(w, at):
    """(type, components as a string or None, indices or None when relative (of a literal: its numbers), modified, next)"""
    t = w[at]; at += 1
    modified = 0
    if t >> 31:
        modified = w[at] >> 6 & 255; at += 1
    kind, dims = t >> 12 & 255, t >> 20 & 3
    mode, bits = t >> 2 & 3, t >> 4 & 255
    if t & 3 != 2: comps = None
    elif mode == 0: comps = ''.join(c for i, c in enumerate('xyzw') if bits >> i & 1)
    elif mode == 1: comps = ''.join('xyzw'[bits >> 2 * i & 3] for i in range(4))
    else: comps = 'xyzw'[bits & 3]
    if kind == LITERAL:
        n = 4 if t & 3 == 2 else 1
        return kind, 'xyzw' if n == 4 else 'x', struct.unpack('<%df' % n, struct.pack('<%dI' % n, *w[at:at + n])), modified, at + n
    index = []
    for i in range(dims):
        r = t >> (22 + 3 * i) & 7
        if r in (0, 3): value = w[at]; at += 1
        elif r in (1, 4): value = None; at += 2
        else: value = None
        if r in (2, 3, 4): at = operand(w, at)[4]; value = None
        index.append(value)
    return kind, comps, tuple(index), modified, at


# The value of a register component is a polynomial: a frozenset of (factors, number), the factors sorted.  Factors: ('in', register, c),
# ('k', register of cb0, c), ('sin' / 'cos', polynomial), ('unit', where): 0 to 1, ('either', a, b, gate): a or b, a only if gate > 0
def one(*factor): return frozenset({((factor,), 1.0)})
def number(x): return frozenset({((), x)}) if x else frozenset()
def freeze(d): return frozenset((k, v) for k, v in d.items() if v) if len(d) <= 40 else None


def plus(a, b):
    if a is None or b is None: return None
    d = dict(a)
    for k, v in b: d[k] = d.get(k, 0) + v
    return freeze(d)


def times(a, b):
    if a is None or b is None or len(a) * len(b) > 400: return None
    d = {}
    for k, v in a:
        for l, u in b:
            m = tuple(sorted(k + l, key=repr))
            if len(m) > 8: return None
            d[m] = d.get(m, 0) + v * u
    return freeze(d)


def either(a, b, gate=None):
    """a on one way, b on the other; gate: a only if this constant is above 0"""
    if a == b: return a
    if not isinstance(a, frozenset) or not isinstance(b, frozenset): return None
    if gate:
        for (factors, x), in [a] if len(a) == 1 else []:       # a itself is b or something else without a condition
            if x == 1 and len(factors) == 1 and factors[0][0] == 'either' and factors[0][2:] == (b, None): a = factors[0][1]
    return one('either', a, b, gate)


POSITION = tuple(one('in', 0, c) for c in 'xyzw')
def k(register, c): return one('k', register, c)
def product(*a):
    r = number(1.0)
    for x in a: r = times(r, x)
    return r


WATER = plus(plus(product(one('sin', product(POSITION[0], k(44, 'x'), k(45, 'x'))), k(45, 'z')),
                  product(one('sin', product(POSITION[1], k(44, 'x'), k(45, 'y'))), k(45, 'w'))), POSITION[2])
FOG = tuple(plus(p, times(number(20.0), either(times(number(-1.0), k(*n)), k(*n)))) for p, n in zip(POSITION, ((17, 'w'), (18, 'x'), (18, 'y'))))


def factors(p): return {f for m, _ in p for f in m}


def form(p):
    """What the four components of the vector before the matrix are: (0,) rigid, (1,) water, (2, gate, push, across or 0) particle, (3,) fog, or None"""
    if p == POSITION: return 0,
    if p == (*POSITION[:2], WATER, POSITION[3]): return 1,
    if p == (*FOG, POSITION[3]): return 3,
    if p[3] != POSITION[3] or None in p: return None
    found = [f for f in factors(p[0]) if f[0] == 'either']
    if len(found) != 1 or not found[0][3]: return None
    unit, push = ([f for f in factors(found[0][1]) if f[0] == t] for t in ('unit', 'k'))
    if len(unit) != 1 or len(push) != 1: return None
    gate, push = found[0][3], push[0][1]
    q = [either(plus(v, times(one(*unit[0]), k(push, c))), v, gate) for v, c in zip(POSITION, 'xyz')]
    if list(p[:3]) == q: return 2, gate, push, 0
    turn = [f[1] for f in factors(p[0]) if f[0] == 'sin']
    across = [f[1] for f in factors(p[0]) if f[0] == 'k']
    if len(turn) != 1 or not across: return None
    sin, cos, u = one('sin', turn[0]), one('cos', turn[0]), min(across)
    a = times(plus(number(1.0), times(number(-2.0), one('in', 5, 'w'))), one('in', 4, 'y'))
    b = times(plus(number(-1.0), times(number(2.0), one('in', 5, 'z'))), one('in', 4, 'x'))
    for i, c in enumerate('xyz'):
        q[i] = plus(q[i], plus(times(a, plus(times(cos, k(u, c)), times(number(-1.0), times(sin, k(u + 1, c))))), times(b, plus(times(cos, k(u + 1, c)), times(sin, k(u, c))))))
    return (2, gate, push, u) if list(p[:3]) == q else None


def row(code):
    """(first constant register of the matrix, register of POSITION, form), or None"""
    parts = lib.chunks(code)
    stream = parts.get(b'SHDR') or parts.get(b'SHEX')
    w = struct.unpack('<%dI' % (len(stream) // 4), stream)
    if w[0] >> 16 != 1: return None
    sig = parts[b'ISGN']
    vin = None
    for i in range(struct.unpack_from('<I', sig)[0]):
        name, index, _, _, reg, _ = struct.unpack_from('<6I', sig, 8 + 24 * i)
        if sig[name:sig.index(b'\0', name)].upper() == b'POSITION' and not index: vin = reg
    if vin is None: return None
    if vin: return None
    at, depth, position, known, ways = 2, 0, None, {}, []        # depth: loops and switches; ways: the open ifs
    while at < len(w):
        op, size, start = w[at] & 0x7ff, w[at] >> 24 & 127, at
        if op == CUSTOM: at += w[at + 1]; continue
        a = at + 1
        if w[at] >> 31:
            while w[a] >> 31: a += 1
            a += 1
        at += size
        if op == OUTPUT_SIV:
            kind, comps, index, _, a = operand(w, a)
            if w[a] & 0xffff == 1:
                if position is not None or comps != 'xyzw': return None
                position = index[0]
            continue
        if 88 <= op <= 106 or op in SAME_LEVEL: continue
        if op in NOT_HERE: return None
        if op in OPEN: depth += 1; continue
        if op in CLOSE: depth -= 1; continue
        if op == ELSE:
            ways[-1]['then'], known = known, dict(ways[-1]['before'])
            continue
        if op == ENDIF:
            way = ways.pop()
            then, other = way.get('then', known), known if 'then' in way else way['before']
            known = {r: either(then.get(r), other.get(r), way['gate']) for r in {*then, *other}}
            continue
        if op == 62:                                            # ret: only as the end
            if depth or ways: return None
            break
        args = []
        while a < start + size:
            *x, a = operand(w, a); args.append(x)
        def source(a, i):
            """What component i of an operand is"""
            kind, comps, index, modified = a
            if modified not in (0, 1) or not comps or not index or index[-1] is None: return None
            c = comps if len(comps) == 1 else comps[i]
            value = None
            if kind == INPUT: value = one('in', index[0], c)
            elif kind == LITERAL: value = number(index['xyzw'.index(c)])
            elif kind == CONSTANT and index[0] == 0: value = k(index[1], c)
            elif kind in (TEMP, OUTPUT): value = known.get((kind, index[0], c))
            if modified: return times(number(-1.0), value) if isinstance(value, frozenset) else None
            return value
        def term(a, i):
            value = source(a, i)
            return value if isinstance(value, frozenset) else None
        if op == IF:
            gate = source(args[0], 0) if w[start] >> 18 & 1 else None   # if_nz
            ways.append({'before': dict(known), 'gate': gate[1:] if isinstance(gate, tuple) and gate[0] == 'above 0' else None})
            continue
        saturated = w[start] >> 13 & 1
        new = {}
        for n, (kind, comps, index, _) in enumerate(args[:2 if op in TWO_RESULTS else 1]):
            if kind == NULL: continue
            if kind not in (TEMP, OUTPUT):
                if kind == ARRAY: continue                      # never followed as a source
                return None
            for c in comps:
                value, i = None, 'xyzw'.index(c)
                if depth: pass                                  # in a loop nothing is known
                elif saturated: value = one('unit', start, c)
                elif op == DP4:
                    for m, v in ((args[1], args[2]), (args[2], args[1])):
                        if m[0] != CONSTANT or m[1] != 'xyzw' or not m[2] or m[2][0] or m[2][1] is None or m[3]: continue
                        value = 'row', m[2][1], tuple(term(v, j) for j in range(4))
                elif op == MOV: value = source(args[1], i)
                elif op == ADD: value = plus(term(args[1], i), term(args[2], i))
                elif op == MUL: value = times(term(args[1], i), term(args[2], i))
                elif op == MAD: value = plus(times(term(args[1], i), term(args[2], i)), term(args[3], i))
                elif op == MOVC: value = either(source(args[2], i), source(args[3], i))
                elif op == LT:
                    a, b = term(args[1], i), term(args[2], i)
                    if a == number(0) and b and len(b) == 1:
                        (f, x), = b
                        if x == 1 and len(f) == 1 and f[0][0] == 'k': value = 'above 0', f[0][1], f[0][2]
                elif op == SINCOS:
                    a = term(args[2], i)
                    if a is not None: value = one('cos' if n else 'sin', a)
                new[kind, index[0], c] = value
        known.update(new)                                       # after all sources were read
    if position is None: return None
    rows = [known.get((OUTPUT, position, c)) for c in 'xyzw']
    if any(not isinstance(r, tuple) or r[0] != 'row' for r in rows): return None
    if any(r[1] != rows[0][1] + i or r[2] != rows[0][2] for i, r in enumerate(rows)): return None
    f = form(rows[0][2])
    return f and (rows[0][1], vin, f)


FORMS = 'rigid', 'water', 'particle', 'fog'


def table():
    found, total = {}, set()
    for path in sorted(lib.CACHES.glob('*.pcs10')):
        for _, _, _, code in lib.unpack_cache(path.read_bytes())[0]:
            h = offline.fnv1a64(code)
            if h in total: continue
            total.add(h)
            r = row(code)
            if r: found.setdefault(r, []).append(h)
    return found, len(total)


def text(found):
    out = ['/* Generated by tools/build_rigid_vs.py from the game\'s shader caches: vertex shaders with SV_Position = (cb0[k + i] . v0), i = 0..3. */',
           '#include <stdint.h>']
    note = {1: '/* the same with z + sin(v0.x * cb0[44].x * cb0[45].x) * cb0[45].z + sin(v0.y * cb0[44].x * cb0[45].y) * cb0[45].w */',
            3: '/* the same with v0.xyz + 20 n or v0.xyz - 20 n, n = (cb0[17].w, cb0[18].x, cb0[18].y) */'}
    particles = {}
    for (k, vin, f), hashes in sorted(found.items(), key=lambda x: (x[0][2][0], x[0])):
        if f[0] == 2:
            if k != 11: raise SystemExit('particles with the matrix in register %d' % k)
            particles.update({h: (f[1][0] * 4 + 'xyzw'.index(f[1][1]), *f[2:]) for h in hashes})
            continue
        if f[0] in note: out.append(note[f[0]])
        out.append('static const uint64_t %s_vs_%d[%d] = {' % (FORMS[f[0]], k, len(hashes)))
        hashes = ['0x%016Xull,' % h for h in sorted(hashes)]
        out += ['    ' + ' '.join(hashes[i:i + 6]) for i in range(0, len(hashes), 6)] + ['};']
    out += ['/* v0.xyz + u * cb0[push].xyz, u from 0 to 1, if the constant number gate (4 * register + component) of cb0 is above 0; across: and a',
            ' * sprite around it, at most |((2 v5.z - 1) * v4.x, (2 v5.w - 1) * v4.y)| away in the plane of cb0[across].xyz and cb0[across + 1].xyz */',
            'typedef struct { uint64_t hash; uint8_t gate, push, across; } particle_vs;',
            'static const particle_vs particle_vs_11[%d] = {' % len(particles)]
    rows = ['{0x%016Xull,%d,%d,%d},' % (h, *v) for h, v in sorted(particles.items())]
    return '\n'.join(out + ['    ' + ' '.join(rows[i:i + 4]) for i in range(0, len(rows), 4)] + ['};']) + '\n'


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--check', action='store_true', help='compare with the file instead of writing it')
    a = p.parse_args()
    found, total = table()
    print(total, 'shaders;', ', '.join('row %d %s: %d' % (k, name, sum(len(v) for (r, _, f), v in found.items() if (r, FORMS[f[0]]) == (k, name)))
                                       for k, name in sorted({(r, FORMS[f[0]]) for r, _, f in found})))
    if a.check: sys.exit(OUT.read_text() != text(found))
    OUT.write_text(text(found), newline='\n')
