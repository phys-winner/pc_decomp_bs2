"""Order of the lifted functions in .text: hot code together.

The linker's call graph sort (-ffunction-sections and the training profile) puts callers beside their callees, but
warm functions lie between the hot ones. This keeps its order and sorts it into tiers by heat, i.e. executed blocks
per byte in the training profile. Functions the training never entered stay behind, in the linker's order.
"""
import math
import re
import subprocess

BODY = re.compile(r'sub_[0-9A-F]{8}$')
TIER = 16


def profile_heat(profdata_tool, profile, blocks=True):
    """name -> executed blocks in the training run (blocks=False: only how often the function was entered)."""
    text = subprocess.run([str(profdata_tool), 'show', '--all-functions', '--counts', str(profile)],
                          check=True, capture_output=True, text=True).stdout
    heat, name = {}, None
    for line in text.splitlines():
        if line.startswith('    Function count:'):
            heat[name] = heat.get(name, 0) + int(line.rpartition(':')[2])
        elif blocks and line.startswith('    Block counts:'):
            heat[name] = heat.get(name, 0) + sum(map(int, re.findall(r'\d+', line.partition(':')[2])))
        elif line.startswith('  ') and line.endswith(':') and line[2] != ' ':
            name = line.strip()[:-1]
    return heat


def linked_bodies(nm_tool, library):
    """[(name, size)] of the lifted bodies in the order of a first link."""
    text = subprocess.run([str(nm_tool), '--defined-only', '--print-size', '--numeric-sort', str(library)],
                          check=True, capture_output=True, text=True).stdout
    rows = (line.split() for line in text.splitlines())
    return [(row[3], int(row[1], 16)) for row in rows if len(row) == 4 and row[2] in 'tT' and BODY.match(row[3])]


def tiers(bodies, heat):
    """The names the training entered, hottest tier first."""
    ranked = [(-math.floor(math.log(heat[name] / max(size, 1), TIER)), index, name)
              for index, (name, size) in enumerate(bodies) if heat.get(name)]
    return [name for _, _, name in sorted(ranked)]


def write_order(tools, library, profile, output):
    """`tools`: the folder of the LLVM tools. Returns the number of names in the order file `output`."""
    suffix = '.exe' if (tools / 'llvm-nm.exe').is_file() else ''
    names = tiers(linked_bodies(tools / ('llvm-nm' + suffix), library),
                  profile_heat(tools / ('llvm-profdata' + suffix), profile))
    output.write_text(''.join(name + '\n' for name in names), encoding='ascii', newline='\n')
    return len(names)
