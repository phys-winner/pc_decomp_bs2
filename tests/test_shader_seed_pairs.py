"""tools/build_shader_warmup.py --pairs: only the shader pairs of other lists, behind the seed's own, in the order of the files."""
from pathlib import Path
import struct
import sys

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import build_shader_warmup as seed

KEY, OTHER = 0x1111, 0x2222
SHADERS = {(1, 1), (2, 1), (10, 0), (11, 0), (12, 0)}


def pair(vs, ps):
    return struct.pack("<QQ", vs, ps)


def recipe(vs, ps, fill=0):
    return pair(vs, ps) + bytes([fill]) * (seed.RECIPE_SIZE - 16)


def learned(path, key, recipes, cut=0):
    data = seed.LEARNED_HEADER.pack(b"BS2VKLR\0", 2, seed.RECIPE_SIZE, key) + b"".join(recipes)
    path.write_bytes(data[:len(data) - cut])
    return path


def journal(path, key, pairs):
    path.write_bytes(b"BS2GLR1\0" + struct.pack("<Q", key) + b"".join(pairs))
    return path


def test_pairs_come_last_in_file_order_without_recipes(tmp_path):
    old = tmp_path / "seed.bin"
    data, _, _ = seed.build([], [], KEY, SHADERS, [learned(tmp_path / "a", KEY, [recipe(1, 10)])])
    old.write_bytes(data)
    first = journal(tmp_path / "j", OTHER, [pair(2, 12), pair(1, 10), pair(9, 10)])        # 9 is not in the library
    second = learned(tmp_path / "b", OTHER, [recipe(1, 11), recipe(1, 11, 1), recipe(2, 10)], cut=5)
    data, bad_pairs, bad_recipes = seed.build([], [], KEY, SHADERS, (), old, (), [first, second])
    assert seed.validate_seed(data, KEY) == (3, 1)
    at = seed.HEADER.size
    assert [data[at + 16 * i:at + 16 * i + 16] for i in range(3)] == [pair(1, 10), pair(2, 12), pair(1, 11)]
    assert data[at + 48:] == recipe(1, 10)
    assert (bad_pairs, bad_recipes) == (1, 0)


def test_other_files_are_refused(tmp_path):
    path = tmp_path / "x"
    path.write_bytes(b"something else entirely, long enough")
    with pytest.raises(ValueError):
        seed.read_pairs(path)
