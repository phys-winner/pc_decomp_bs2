"""Small hot bodies in reach of the inliner: copies of them in the sources that call them.

Lifted functions are spread over 1,200 sources, so a call of a ten-instruction accessor stays a call. After the rewrite of
tools/state_rewrite.py (register interface) every source gets, for each small trained body of another source that it calls,
a copy as `extern inline` with gnu_inline: the compiler may inline it, never emits it, and a call it keeps goes to the one
real body. The copy carries the name of the original, hence its training profile."""
from collections import Counter, defaultdict
from pathlib import Path
import re

LINES = 40              # statements of a copied body, flag bookkeeping not counted
CALLED = 20000          # calls of the copied body in the training run
CALLER = 2000           # calls of the calling body
BODY = re.compile(r'^rc_ret RC_CC (sub_[0-9A-F]{8})\([^;{]*\) \{\r?\n.*?^\}\r?\n', re.S | re.M)
PROTOTYPE = re.compile(r'^(?:rc_ret RC_CC|void) (sub_[0-9A-F]{8}(?:_v)?)\([^;{]*\);\r?\n', re.M)
CALLEE = re.compile(r'\bRC_RCALL\((sub_[0-9A-F]{8}),|(?:\breturn|\b_t =) (sub_[0-9A-F]{8})\(')
NAME = re.compile(r'\bsub_[0-9A-F]{8}(?:_v)?\b')
COMMENT = re.compile(r'/\*.*?\*/')
# an indirect call has a cache per site, a kept form reads the globals: such bodies are not copied
REFUSED = re.compile(r'RC_RICALL|RC_RITAIL|RC_GTAIL|RC_CALL|RC_ICALL|RC_TAIL|RC_ITAIL|RECOMP_BACKEDGE|\bstatic\b|void_lift_trap\(\w+, "(?!end of)')
BOOKKEEPING = re.compile(r'^\s*(?:_flag_|_cf\b|uint32_t _|int _df|\(void\)|L_[0-9A-F]{8}:|\{?$|\}$|void_lift_trap|(?:uint32_t|uint8_t \*) ?l_|X87_CHECK)')


def small(text):
    body = COMMENT.sub('', text)
    return not REFUSED.search(body) and sum(1 for line in body.splitlines()[1:] if not BOOKKEEPING.match(line)) <= LINES


def add_copies(sources, calls, folder, root, log=print):
    """sources: {original: rewritten copy}; calls: {name: entries in the training run}. Returns the new mapping."""
    texts = {source: path.read_text(encoding='utf-8', errors='surrogateescape', newline='') for source, path in sources.items()}
    bodies, prototypes = {}, {}
    for source, text in texts.items():
        prototypes.update((m[1], m[0]) for m in PROTOTYPE.finditer(text))
        for m in BODY.finditer(text):
            if calls.get(m[1], 0) >= CALLED and small(m[0]):
                bodies[m[1]] = (source, m[0])
    mapping, total, sites = {}, 0, 0
    for source, text in texts.items():
        wanted = Counter()
        for m in BODY.finditer(text):
            if calls.get(m[1], 0) >= CALLER:
                wanted.update(a or b for a, b in CALLEE.findall(m[0]))
        names = sorted(n for n in wanted if n in bodies and bodies[n][0] != source)
        if names:
            copies = ''.join(bodies[n][1] for n in names)
            declared = {m[1] for m in PROTOTYPE.finditer(text)}
            missing = sorted(n for n in set(NAME.findall(COMMENT.sub('', copies))) - declared if n in prototypes)
            first = BODY.search(text).start()
            text = (text[:first] + ''.join(prototypes[n] for n in missing) +
                    ''.join('extern inline __attribute__((gnu_inline)) ' + bodies[n][1] for n in names) + text[first:])
            if re.search(r'\brc_(?:shuffle|movmskps|[a-z]+ps)\(', copies) and '#include "guest_packed.h"' not in text:
                text = '#include "guest_packed.h"\n' + text
            total += len(names)
            sites += sum(wanted[n] for n in names)
        target = folder / Path(sources[source]).relative_to(root)
        data = text.encode('utf-8', errors='surrogateescape')
        if not target.is_file() or target.read_bytes() != data:
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(data)
        mapping[source] = target
    log(f'inline copies: {len(bodies)} small hot bodies, {total} copies for {sites} call sites')
    return mapping
