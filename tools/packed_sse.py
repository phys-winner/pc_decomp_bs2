"""Packed SSE of a lifted body as whole NEON registers instead of four lanes written one by one.

`convert(body)` works on the lifter's text. A line is replaced only when it is exactly the text the lifter emits for that
operation (it is rebuilt from the operands and compared), every other line stays. The operations are the same per lane:
the scalar and the vector form of fadd / fsub / fmul follow the same FPCR and round alike; minps and maxps are the compare
and select of sse_minf / sse_maxf; the compares use float lanes (the lifter widened both operands to double, which is exact).
A loop of the lifter's text stays a loop with the same bounds: the hash of the training profile counts it."""
import re

ARITH = {'+': 'rc_addps', '-': 'rc_subps', '*': 'rc_mulps'}
MINMAX = {'sse_minf': 'rc_minps', 'sse_maxf': 'rc_maxps'}
LOGIC = {'&': 'rc_andps', '|': 'rc_orps', '^': 'rc_xorps'}
COMPARE = {0: 'rc_cmpeqps', 1: 'rc_cmpltps', 2: 'rc_cmpleps', 4: 'rc_cmpneqps', 5: 'rc_cmpnltps', 6: 'rc_cmpnleps'}
X = r'_xmm\[\d\]'
LINE = re.compile(r'^(\s*)(.*?)(\s*/\* 0x[0-9A-F]{8}\b.*)$')
FOUR = re.compile(r'^\{ float _s0 = (?:(%s)\.f32\[0\]|sse_f32\(MEM32\((.*?)\)\)); float _s1 = .* xmm_t _d = (%s); _d\.f32\[0\] = '
                  r'\(float\)(?:\(_d\.f32\[0\] ([-+*]) _s0\)|(sse_minf|sse_maxf)\(_d\.f32\[0\], _s0\));' % (X, X))
LOOP = re.compile(r'^\{ xmm_t _s = (.*?); for \(int _k = 0; _k < 4; _k\+\+\) (%s)\.u32\[_k\] = (~?)' % X)
SHUFFLE = re.compile(r'^\{ xmm_t _s = (.*?), _d = (%s); (.*) \}$' % X)
LANE = re.compile(r'^(%s)\.u32\[(\d)\] = _([ds])\.u32\[(\d)\];$' % X)
PREDICATE = re.compile(r'^\{ double _s0 = (%s)\.f32\[0\]; .*? (%s)\.u32\[0\] = sse_cmp_pred\(.*?, _s0, (\d)\);' % (X, X))
MASK = re.compile(r'^(e[a-ds][xpi]) = \(\(uint32_t\)\(\((%s)\.u32\[0\] >> 31\) << 0\)' % X)


def four(source, memory, target, op, call):
    lanes = (['sse_f32(MEM32(%s%s))' % (memory, ' + %d' % (4 * i) if i else '') for i in range(4)] if memory else
             ['%s.f32[%d]' % (source, i) for i in range(4)])
    text = '{ ' + ' '.join('float _s%d = %s;' % (i, lane) for i, lane in enumerate(lanes)) + ' xmm_t _d = %s; ' % target
    for i in range(4):
        text += ('_d.f32[%d] = (float)(_d.f32[%d] %s _s%d); ' % (i, i, op, i) if op else
                 '_d.f32[%d] = (float)%s(_d.f32[%d], _s%d); ' % (i, call, i, i))
    return text + '%s = _d; }' % target


def statement(code):
    """The vector form of one statement, or None."""
    m = FOUR.match(code)
    if m:
        source, memory, target, op, call = m.groups()
        if four(source, memory, target, op, call) != code:
            return None
        operand = 'xmm_ld(%s)' % memory if memory else source
        return '%s = %s(%s, %s);' % (target, ARITH[op] if op else MINMAX[call], target, operand)
    m = LOOP.match(code)
    if m:
        source, target, inverted = m.groups()
        for op, name in LOGIC.items():
            if (code == '{ xmm_t _s = %s; for (int _k = 0; _k < 4; _k++) %s.u32[_k] = %s%s.u32[_k] %s _s.u32[_k]; }' %
                    (source, target, inverted, target, op)) and source != target and (not inverted or op == '&'):
                return ('{ xmm_t _s = %s, _d = %s; for (int _k = 0; _k < 4; _k++) %s = %s(_d, _s); }' %
                        (source, target, target, 'rc_andnps' if inverted else name))
        return None
    m = SHUFFLE.match(code)
    if m:
        source, target, rest = m.groups()
        lanes = [LANE.match(part + ';') for part in rest.rstrip(';').split('; ')]
        if len(lanes) != 4 or any(not l or l[1] != target or int(l[2]) != i for i, l in enumerate(lanes)):
            return None
        return '%s = rc_shuffle(%s, %s, %s);' % (target, target, source,
                                                 ', '.join(str(int(l[4]) + (4 if l[3] == 's' else 0)) for l in lanes))
    m = PREDICATE.match(code)
    if m:
        source, target, p = m[1], m[2], int(m[3])
        text = '{ ' + ' '.join('double _s%d = %s.f32[%d];' % (i, source, i) for i in range(4)) + ' ' + ' '.join(
            '%s.u32[%d] = sse_cmp_pred(%s.f32[%d], _s%d, %d);' % (target, i, target, i, i, p) for i in range(4)) + ' }'
        return '%s = %s(%s, %s);' % (target, COMPARE[p], target, source) if text == code and p in COMPARE else None
    m = MASK.match(code)
    if m:
        text = '%s = (%s);' % (m[1], ' | '.join('(uint32_t)((%s.u32[%d] >> 31) << %d)' % (m[2], i, i) for i in range(4)))
        return '%s = rc_movmskps(%s);' % (m[1], m[2]) if text == code else None
    return None


def convert(body):
    """(text, number of converted statements). Bodies without packed arithmetic stay: their xmm registers are scalars."""
    if not re.search(r'xmm_t _d = _xmm\[\d\]; _d\.f32\[0\] = |, _d = _xmm\[\d\];|sse_cmp_pred\(_xmm\[\d\]\.f32\[3\]', body):
        return body, 0
    lines, count = body.split('\n'), 0
    for i, line in enumerate(lines):
        m = LINE.match(line)
        new = statement(m[2]) if m and '_xmm[' in line else None
        if new:
            lines[i], count = m[1] + new + m[3], count + 1
    return '\n'.join(lines), count
