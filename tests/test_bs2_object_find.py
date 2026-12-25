"""Object lookup by name (android/host/bioshock_object_find.c behind its seams of tools/build_android.py) against the lifted 10CF8C40.

    python tests/test_bs2_object_find.py [--generated generated] [--seeds 4] [--rounds 60000] [--no-mistakes]

Needs zig (Windows). generated/ is only read. Two builds: guest registers in globals, and in locals as in the APK. Then the same test with mistakes put into
the native file, one at a time: each must be found."""
import sys
from test_bs2_list_find import main

# what, old text, new text, mode
MISTAKES = [
    ('off by default', "*value - '0' : 1;", "*value - '0' : 0;", 1),
    ('name not looked at', 'MEM32(object + O_NAME) == name && ', '', 2),
    ('number not looked at', 'MEM32(object + O_NUMBER) == number &&', '', 2),
    ('name skipped too much', 'MEM32(object + O_NAME) == name &&', 'MEM32(object + O_NAME) == name && name != 3u &&', 1),
    ('excluded flags not looked at', '(MEM32(object + O_FLAGS) & without) | ', '', 2),
    ('high half of the flags not looked at', ' | (MEM32(object + O_FLAGS + 4u) & without_high)', '', 2),
    ('excluded flags the wrong way round', '!((MEM32(object + O_FLAGS)', '((MEM32(object + O_FLAGS)', 1),
    ('high half from the low one', 'O_FLAGS + 4u', 'O_FLAGS', 1),
    ('no outer means any', '(!outer && any_outer)', '!outer', 2),
    ('any outer not seen', '((!outer && any_outer) || MEM32(object + O_OUTER) == outer)', '(MEM32(object + O_OUTER) == outer)', 1),
    ('any outer although one is given', '(!outer && any_outer)', '(any_outer)', 2),
    ('any outer only for the value 1', '(!outer && any_outer)', '(!outer && any_outer == 1u)', 1),
    ('head left out', 'for (; object; object = MEM32(object + O_NEXT)) {', 'for (object = object ? MEM32(object + O_NEXT) : 0; object; object = MEM32(object + O_NEXT)) {', 1),
    ('goes on at the one behind', '            return object;\n        if (steps', '            return MEM32(object + O_NEXT);\n        if (steps', 1),
    ('stops with nothing after 40', 'if (steps == WALK_LIMIT) return object;', 'if (steps == 40u) return 0;', 1),
    ('walks along the remembered addresses', 'if (--left >= AHEAD) find_ahead(hint[left - AHEAD]);', 'if (--left >= AHEAD) { find_ahead(hint[left - AHEAD]); object = hint[left - 1u]; }', 1),
    ('reads the remembered addresses', 'if (--left >= AHEAD) find_ahead(hint[left - AHEAD]);', 'if (--left >= AHEAD) (void)*(volatile uint32_t *)GPTR(hint[left - AHEAD] + O_NEXT);', 1),
    ('number of remembered addresses believed', 'if (hints > HINTS) hints = HINTS;', '', 1),
    ('mode 2: last match expected', 'find_expect.at = find_walk(head,', 'find_expect.at = find_walk(head ? MEM32(head + O_NEXT) : 0,', 2),
]
VARIANTS = [
    ('32 remembered addresses per chain, chains are longer', '#define HINTS 256u', '#define HINTS 32u'),
    ('8 remembered addresses, fewer than are asked for ahead', '#define HINTS 256u', '#define HINTS 8u'),
    ('stops after 25 objects and leaves the rest to the original', '#define WALK_LIMIT 1000000u', '#define WALK_LIMIT 25u'),
]

if __name__ == '__main__':
    sys.exit(main(__doc__, 'object_find', '10CF8C40,10CF9280', '', '10CF8C40', MISTAKES, 100000, VARIANTS))
