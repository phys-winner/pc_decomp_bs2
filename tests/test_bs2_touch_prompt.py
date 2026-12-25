"""The Use button and the game's own prompt: the bits of void_touch_game_details (android/host/bioshock_touch_bs2.h) for every input context of the
game's DefUser_int.ini, put through the rule of the overlay (TouchVisibility.java). Needs zig (Windows), a JDK and the owner's game data."""
import os, re, subprocess, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
INI = ROOT / 'gamedata/gog/SP/Builds/Binaries/DefUser_int.ini'
JAVA = ROOT / 'android/app/src/org/bioshock2/port/TouchVisibility.java'
USE, HACK, VALID = 1 << 4, 1 << 5, 1 << 9
# Played like Default, but F does something without a focus or answers a choice there: the button must stay.
F_ALWAYS = ('ContainerUIActive', 'HackPrototype', 'NullAllInputExceptHarvestRelease', 'RescueVentChoice', 'LittleSisterMode', 'GathererChoice', 'ChoiceUIActive',
            'TelekinesisManipulation', 'InResurrectionStation')
PROBE = """package org.bioshock2.port;
public class PromptProbe {
    public static void main(String[] a) {
        for (String s : a) {
            int flags = Integer.parseInt(s);
            // 5000 ms: the prompt went away at 1000 ms, or was never there
            System.out.println((TouchVisibility.showUse(flags, false, false, TouchVisibility.keepUseUntil(0, 0, 1000), 5000) ? 1 : 0)
                + " " + (TouchVisibility.showUse(flags, false, false, TouchVisibility.keepUseUntil(TouchVisibility.USE | TouchVisibility.VALID, 0, 1000), 1100) ? 1 : 0));
        }
    }
}
"""


def base(name):
    return re.sub(r'_(SouthpawTriggerSwap|SouthpawLegacy|Southpaw|TriggerSwap|Legacy)$', '', name)


text = INI.read_bytes()
text = text.decode('utf-16' if text[:2] in (b'\xff\xfe', b'\xfe\xff') else 'latin-1')
keys, section = {}, None
for line in text.splitlines():
    if line.startswith('['):
        section = line.strip()[1:-1]
    elif section and line.startswith('F='):
        keys[section] = line[2:].strip()
out = ROOT / 'out/touch_prompt'
out.mkdir(parents=True, exist_ok=True)
for name in ('bioshock_touch_bs2.h',):
    (out / name).write_bytes((ROOT / 'android/host' / name).read_bytes())
for name in ('bioshock_cheats_bs2.h', 'bioshock_obj_cost_bs2.h'):       # not needed here, and they want the whole host
    (out / name).write_text('')
exe = out / 'test.exe'
subprocess.run(['zig', 'cc', '-target', 'x86_64-windows-gnu', '-O1', '-UNDEBUG', '-w', '-fno-strict-aliasing', '-fwrapv', '-fno-sanitize=all', '-std=gnu11',
                '-I' + str(out), '-I' + str(ROOT / 'android/host'), '-I' + str(ROOT / 'tests'), str(ROOT / 'tests/test_bs2_touch_prompt.c'), '-o', str(exe), '-lwinpthread'],
               check=True, env={**os.environ, 'ZIG_LOCAL_CACHE_DIR': str(out / 'zig-local')})
rows = [line.split() for line in subprocess.run([str(exe), *keys], check=True, capture_output=True, text=True).stdout.splitlines()]
rows = [(name, int(a), int(b), int(c)) for name, a, b, c in rows]
with tempfile.TemporaryDirectory() as folder:
    probe = Path(folder) / 'PromptProbe.java'
    probe.write_text(PROBE)
    subprocess.run(['javac', '-nowarn', '-encoding', 'UTF-8', '-d', folder, str(JAVA), str(probe)], check=True)
    flags = [flag for row in rows for flag in row[1:]]
    answers = subprocess.run(['java', '-cp', folder, 'org.bioshock2.port.PromptProbe', *map(str, flags)], check=True, capture_output=True, text=True).stdout.split()
later, soon = [a == '1' for a in answers[0::2]], [a == '1' for a in answers[1::2]]

failed, known = [], []
for i, (name, none, use, hack) in enumerate(rows):
    shown, at_once = later[3 * i:3 * i + 3], soon[3 * i]
    if name.startswith('('):
        ok = none == 0 and shown[0]                                     # nothing known about the player: the button stays
    elif none & VALID:
        known.append(name)
        ok = keys[name] == 'Use' and base(name) not in F_ALWAYS and none == VALID and use == VALID | USE and hack == VALID | HACK and \
            shown == [False, True, True] and at_once                    # hidden without a prompt, but not in the first 200 ms
    else:
        ok = none == 0 and shown[0]
    if not ok:
        failed.append((name, keys.get(name), none, use, hack, shown, at_once))
bases = {base(name) for name in known}
for wanted in ('Default', 'NoJump', 'NoMovement', 'NoPlasmids'):
    if wanted not in bases:
        failed.append((wanted, 'the button never hides there'))
for row in failed:
    print('FAILED', *row)
print('touch prompt: %s, %d contexts of the game, the button needs a prompt in %d: %s' % ('FAILED' if failed else 'ok', len(keys), len(known), ', '.join(sorted(bases))))
raise SystemExit(bool(failed))
