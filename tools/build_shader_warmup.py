"""Build a library-keyed BS2 warmup seed from Vulkan captures and GLES first-use logs.

Example: python tools/build_shader_warmup.py --learned r10-learned.bin --gles bioshock.log
Repeat --learned, --vulkan, --gles, --journal and --pairs for multiple sessions; --seed keeps the records
of an existing seed in front (a player's session adds the levels it was played in). Journals preserve
insertion order but do not have frame timestamps. Recipes contain hashes and
graphics state, never shader source or bytecode; device mapping and resulting
deduplication are performed by the target runtime.
"""
import argparse
from pathlib import Path
import re
import struct

ROOT = Path(__file__).resolve().parents[1]
RECIPE_SIZE = 1088
MAX_RECORDS = 16384
HEADER = struct.Struct('<4s5IQ')
LEARNED_HEADER = struct.Struct('<8sIIQ')
LEARNED_MAX = 8192
GLES_FIRST_USE = re.compile(rb'GLES first use frame (\d+): vs ([0-9a-fA-F]{16}) ps ([0-9a-fA-F]{16})')


def library_index(path):
    data = path.read_bytes()
    if len(data) < 64:
        raise ValueError('truncated shader library')
    magic, version, count, offset = struct.unpack_from('<8sIII', data)
    key, total = struct.unpack_from('<QI', data, 48)
    if (magic != b'BS10SHL3' or version != 3 or total != len(data) or not key
            or offset % 8 or offset > len(data) or count > (len(data) - offset) // 128):
        raise ValueError('invalid shader library header')
    shaders = set()
    for i in range(count):
        pos = offset + 128 * i
        shader_hash = struct.unpack_from('<Q', data, pos)[0]
        stage = data[pos + 28]
        if not shader_hash or stage > 1:
            raise ValueError(f'invalid shader entry {i}')
        shaders.add((shader_hash, stage))
    return key, shaders


def valid_pair(pair, shaders):
    vs, ps = struct.unpack('<QQ', pair)
    return (vs, 1) in shaders and (not ps or (ps, 0) in shaders)


def read_learned(path, key):
    data = path.read_bytes()
    if len(data) < LEARNED_HEADER.size:
        raise ValueError(f'{path}: truncated learned header')
    magic, version, stride, library = LEARNED_HEADER.unpack_from(data)
    size = len(data) - LEARNED_HEADER.size
    if (magic != b'BS2VKLR\0' or version != 2 or stride != RECIPE_SIZE or library != key
            or not key or size % stride or size // stride > LEARNED_MAX):
        raise ValueError(f'{path}: invalid or incompatible learned recipes')
    return [data[i:i + stride] for i in range(LEARNED_HEADER.size, len(data), stride)]


def read_journal(path, key):
    """r10-es-recipes-v1-<library>.raw of a profile: 16-byte header, then (vs, ps) pairs in first-use order."""
    data = path.read_bytes()
    if len(data) < 16 or data[:8] != b'BS2GLR1\0' or struct.unpack_from('<Q', data, 8)[0] != key or (len(data) - 16) % 16:
        raise ValueError(f'{path}: invalid or incompatible OpenGL ES journal')
    return [data[i:i + 16] for i in range(16, len(data), 16)]


def read_seed(path, key):
    data = path.read_bytes()
    pairs, recipes = validate_seed(data, key)
    at = HEADER.size + pairs * 16
    return ([data[HEADER.size + i * 16:HEADER.size + i * 16 + 16] for i in range(pairs)],
            [data[at + i * RECIPE_SIZE:at + (i + 1) * RECIPE_SIZE] for i in range(recipes)])


def library_inputs(path):
    """Hash of each vertex shader -> the vertex registers it declares (r10_lib_shader.input_mask)."""
    data = path.read_bytes()
    count, offset = struct.unpack_from('<II', data, 12)
    return {struct.unpack_from('<Q', data, at)[0]: struct.unpack_from('<I', data, at + 32)[0]
            for at in range(offset, offset + count * 128, 128) if data[at + 28] == 1}


def one_form(recipe, inputs):
    """The same bytes for recipes that give the same pipeline on every device, as r10_canon.h does while the game runs. Only for
    finding repeats: the seed keeps the recorded state."""
    r = bytearray(recipe)
    enable, mask = struct.unpack_from('<8I', r, 96), r[152:160]
    if not any(e and m for e, m in zip(enable, mask)):          # no blending: the factors
        r[128:152] = bytes(24)
    if not struct.unpack_from('<I', r, 172)[0]:                 # no stencil test: masks and operations
        r[176:212] = bytes(36)
    if not struct.unpack_from('<i', r, 224)[0] and struct.unpack_from('<f', r, 232)[0] == 0.0:     # no depth bias, also -0.0
        r[228:236] = bytes(8)
    r[240:252] = bytes(12)                                      # scissor (dynamic), multisample, line smoothing
    used, elements = inputs.get(struct.unpack_from('<Q', r)[0], 0xFFFFFFFF), []
    for i in range(min(struct.unpack_from('<I', r, 312)[0], 32)):
        element = struct.unpack_from('<6I', r, 320 + i * 24)
        if element[0] < 32 and used >> element[0] & 1:
            elements.append(element[:5] + (0,))
    elements.sort()
    r[320:] = b''.join(struct.pack('<6I', *e) for e in elements).ljust(768, b'\0')
    struct.pack_into('<I', r, 312, len(elements))
    slots = {e[2] for e in elements}
    for slot in range(16):
        if slot not in slots:
            r[28 + slot * 4:32 + slot * 4] = bytes(4)
    return bytes(r)


def read_pairs(path):
    """Only the (vs, ps) pairs of an r10-learned.bin or an OpenGL ES journal. The library of the file may be another one and its
    last record may be cut off (the app was stopped while it wrote): build() checks each hash against the library."""
    data = path.read_bytes()
    if data[:8] == b'BS2GLR1\0':
        start, stride = 16, 16
    elif len(data) >= LEARNED_HEADER.size and LEARNED_HEADER.unpack_from(data)[:3] == (b'BS2VKLR\0', 2, RECIPE_SIZE):
        start, stride = LEARNED_HEADER.size, RECIPE_SIZE
    else:
        raise ValueError(f'{path}: neither learned recipes nor an OpenGL ES journal')
    return [data[i:i + 16] for i in range(start, len(data) - stride + 1, stride)]


def build(vulkan, gles, key, shaders, learned=(), seed=None, journals=(), pair_files=(), inputs=None):
    # Frame numbers have meaning within each capture, not as a shared timeline.
    # Sorting by (frame, capture order, original position) interleaves sessions.
    recipes, pairs = [], []
    if seed is not None:
        seed_pairs, seed_recipes = read_seed(seed, key)
        pairs += [(-1, -1, i, pair) for i, pair in enumerate(seed_pairs)]
        recipes += [(-1, -1, i, recipe) for i, recipe in enumerate(seed_recipes)]
    for source_index, path in enumerate(vulkan):
        data = path.read_bytes()
        stride = 8 + RECIPE_SIZE
        if not data.startswith(b'BS2VKR2\0'):
            raise ValueError(f'{path}: old or invalid Vulkan capture (logical formats required)')
        data = data[8:]
        if not data or len(data) % stride:
            raise ValueError(f'{path}: incomplete or empty Vulkan capture')
        for pos in range(0, len(data), stride):
            frame = struct.unpack_from('<Q', data, pos)[0]
            recipe = data[pos + 8:pos + stride]
            recipes.append((frame, source_index, pos, recipe))
            pairs.append((frame, source_index, pos, recipe[:16]))
    # The journal preserves first-use order, but has no frame timestamps.
    for source_index, path in enumerate(learned, start=len(vulkan)):
        for ordinal, recipe in enumerate(read_learned(path, key)):
            recipes.append((ordinal, source_index, ordinal, recipe))
            pairs.append((ordinal, source_index, ordinal, recipe[:16]))
    for source_index, path in enumerate(gles, start=len(vulkan) + len(learned)):
        matches = list(GLES_FIRST_USE.finditer(path.read_bytes()))
        if not matches:
            raise ValueError(f'{path}: no GLES first-use records')
        for m in matches:
            frame, vs, ps = m.groups()
            pairs.append((int(frame), source_index, m.start(), struct.pack('<QQ', int(vs, 16), int(ps, 16))))
    for source_index, path in enumerate(journals, start=len(vulkan) + len(learned) + len(gles)):
        for ordinal, pair in enumerate(read_journal(path, key)):
            pairs.append((ordinal, source_index, ordinal, pair))
    # Behind everything else, file by file: the background worker of the OpenGL ES backend takes the pairs in this order.
    for source_index, path in enumerate(pair_files):
        for ordinal, pair in enumerate(read_pairs(path)):
            pairs.append((1 << 64, source_index, ordinal, pair))
    recipes.sort(key=lambda x: x[:3])
    pairs.sort(key=lambda x: x[:3])
    seen_recipes, seen_pairs = set(), set()
    ordered_recipes, ordered_pairs = [], []
    rejected_recipes = rejected_pairs = 0
    for _, _, _, recipe in recipes:
        if not valid_pair(recipe[:16], shaders):
            rejected_recipes += 1
            continue
        form = recipe if inputs is None else one_form(recipe, inputs)
        if form not in seen_recipes:
            seen_recipes.add(form)
            ordered_recipes.append(recipe)
    for _, _, _, pair in pairs:
        if not valid_pair(pair, shaders):
            rejected_pairs += 1
        elif pair not in seen_pairs:
            seen_pairs.add(pair)
            ordered_pairs.append(pair)
    if len(ordered_recipes) > MAX_RECORDS or len(ordered_pairs) > MAX_RECORDS:
        raise ValueError(f'seed exceeds {MAX_RECORDS} records per table; split captures')
    if not ordered_pairs and not ordered_recipes:
        raise ValueError('no valid shader pairs or recipes')
    result = HEADER.pack(b'BSWP', 4, len(ordered_pairs), len(ordered_recipes), RECIPE_SIZE, 0, key)
    return result + b''.join(ordered_pairs) + b''.join(ordered_recipes), rejected_pairs, rejected_recipes


def validate_seed(data, key):
    if len(data) < HEADER.size:
        raise ValueError('truncated warmup seed')
    magic, version, pairs, recipes, stride, reserved, seed_key = HEADER.unpack_from(data)
    if (magic != b'BSWP' or version != 4 or reserved or seed_key != key or not key
            or pairs > MAX_RECORDS or recipes > MAX_RECORDS or stride != RECIPE_SIZE
            or len(data) != HEADER.size + pairs * 16 + recipes * stride):
        raise ValueError('invalid, incompatible, or truncated BS2 warmup seed')
    return pairs, recipes


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--vulkan', type=Path, action='append', default=[], help='r10-pipelines.raw; repeat for multiple sessions')
    parser.add_argument('--gles', type=Path, action='append', default=[], help='bioshock.log with first-use records; repeat')
    parser.add_argument('--learned', type=Path, action='append', default=[], help='profile r10-learned.bin; repeat')
    parser.add_argument('--journal', type=Path, action='append', default=[], help='profile r10-es-recipes-v1-*.raw; repeat')
    parser.add_argument('--pairs', type=Path, action='append', default=[],
                        help='r10-learned.bin or r10-es-recipes-v1-*.raw: only its shader pairs, behind the rest; repeat, best first')
    parser.add_argument('--seed', type=Path, help='existing seed whose records stay first')
    parser.add_argument('--library', type=Path, default=ROOT / 'build/render10/bs_shaderlib10.bin')
    parser.add_argument('--output', type=Path, default=ROOT / 'android/render10/bs2_warmup.bin')
    args = parser.parse_args()
    if not args.vulkan and not args.gles and not args.learned and not args.journal and not args.pairs:
        parser.error('supply at least one --vulkan, --gles, --learned, --journal or --pairs capture')
    key, shaders = library_index(args.library)
    data, bad_pairs, bad_recipes = build(args.vulkan, args.gles, key, shaders, args.learned, args.seed, args.journal, args.pairs,
                                         library_inputs(args.library))
    pairs, recipes = validate_seed(data, key)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(data)
    print(f'{args.output}: {pairs} pairs, {recipes} recipes; rejected {bad_pairs} pairs, {bad_recipes} recipes; library {key:016x}')


if __name__ == '__main__':
    main()
