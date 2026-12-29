"""The port's page in the pause menu: one table for the movie, the Android page and the touch code. Needs node, javac and zig (or CC)."""
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import patch_native_settings as movie  # noqa: E402

JAVA = Path(os.environ.get("JAVA_HOME", "C:/Program Files/Java/jdk-24")) / "bin"
SOURCES = ROOT / "android/app/src/org/bioshock2/port"
ANDROID = Path(os.environ["LOCALAPPDATA"]) / "Android/Sdk/platforms/android-37.2/android.jar"
read = lambda path: Path(path).read_text(encoding="utf-8")
script, page, activity = read(movie.SCRIPT), read(SOURCES / "ControlsSettings.java"), read(SOURCES / "GameActivity.java")


def between(text, start, end):
    first = text.index(start)
    return text[first:text.index(end, first)]


def settings():
    """key: (default, needs a restart) as the Android page has it."""
    result = {}
    for key, value, restart in re.findall(r'page\.toggle\(.*?, "(\w+)", (true|false)(, true)?\);', page):
        result[key] = (1 if value == "true" else 0, bool(restart))
    for key, value in re.findall(r'page\.slider\(.*?, "(\w+)", \d+, \d+, (\d+)\);', page):
        result[key] = (int(value), False)
    for key, value, divisor in re.findall(r'page\.number\(.*?, "(\w+)", \d+, \d+, (\d+), (\d+), "', page):
        result[key] = (int(value) / int(divisor), False)
    for key in ("touchGyro", "touchStickVisibility", "touchDuckMode", "touchAimMode", "touchPreset", "touchButtonCount",
                "touchSwitch", "touchFireCamera"):
        value, restart = re.search(rf'page\.prefs\.getInt\("{key}", (\d+)\)+, (true|false)\);', page).groups()
        result[key] = (int(value), restart == "true")
    result["anisotropy"] = (int(re.search(r'getInt\("anisotropy", (\d+)\)', page)[1]), True)
    result["renderResolution"] = (int(re.search(r"RENDER_DEFAULT = (\d+);", (ROOT / "android/app/src/org/bioshock2/port/NativeProfile.java").read_text("utf-8"))[1]), True)
    assert '"helmetMode"' in page and 'page.prefs.helmetMode(), false' in page
    result["helmetMode"] = (0, False)
    result["fpsLimit"] = (0, False)
    result["renderScale"], result["upscaler"] = (100, False), (0, False)
    for slot in range(1, 4):
        result[f"touchButton{slot}"] = (0, False)
    return result


android = settings()
del android["nativeMenu"]  # the switch of this very page: only on the Android page
actions = {"editLayout", "resetLayout", "openSettings"}
shown = [key for line in re.findall(r"if\(Page == \d\) return (\[.*?\]);|return (\[\"physics60.*?\]);", script)
         for key in re.findall(r'"(\w+)"', "".join(line))]
assert len(shown) == len(set(shown)) and set(shown) - actions == set(android), set(shown) ^ set(android)
restart = set(re.findall(r'Key == "(\w+)"', between(script, "function PortRestart(Key)", "}")))
assert restart == {key for key, value in android.items() if value[1]}, restart
for key, low, high, divisor, value in re.findall(r'if\(Key == "(\w+)"\) return \[(\d+),(\d+),(\d+),(\d+)\];', script):
    assert abs(int(value) / int(divisor) - android[key][0]) < 1e-6, key
    java = re.search(rf'add\("{key}", \w+, ([\d.]+)f?, ([\d.]+)f?, ([\d.]+)f?\);', read(SOURCES / "PortMenu.java"))
    assert [round(float(x) * int(divisor)) for x in java.groups()] == [int(low), int(high), int(value)], key
cases = {name.lower() for name in re.findall(r'case "(\w+)":', between(activity, "private String portSettingValue(", "Display gameDisplay()"))}

# The aim assist of a gamepad is on unless the player switched it off: the value the native side gets.
assert android["padAimAssist"][0] in (1, "1", "1.0", "true"), android["padAimAssist"]
assert 'GameActivity.nativePadAim(p==null||p.getBoolean("padAimAssist",true));' in read(SOURCES / "GameControls.java")

# The script of the page: the tab of the first and of a later opening, rows, sliders, gamepad (undefined is 0 in a SWF 6 comparison).
if movie.SOURCE.exists():
    assert movie.SOURCE.read_bytes()[3] == 6, "SWF version of the pause movie"
subprocess.run([shutil.which("node"), str(ROOT / "tests/test_native_settings.js")], check=True)

work = ROOT / "build/port-menu-test"
work.mkdir(parents=True, exist_ok=True)
with tempfile.TemporaryDirectory(dir=work) as temporary:
    out = Path(temporary)
    subprocess.run([str(JAVA / "javac.exe"), "-Xlint:-options", "--release", "8", "-encoding", "UTF-8", "-cp", str(ANDROID), "-d", str(out),
                    *(str(SOURCES / f"{name}.java") for name in ("PortMenu", "PortPreferences", "AssignableActions", "TouchInput")),
                    str(ROOT / "tests/PortMenuHarness.java")], check=True)
    subprocess.run([str(JAVA / "java.exe"), "-Dstdout.encoding=UTF-8", "-cp", str(out), "org.bioshock2.port.PortMenuHarness", str(out),
                    *(f"{key}={value[0]}={int(key.lower() in cases)}" for key, value in android.items())], check=True)

    (out / "menu_capture.inc").write_text(between(read(ROOT / "android/host/input.c"), "/* Pump-owned capture:",
                                                  "void void_input_menu_geometry("), encoding="utf-8")
    (out / "settings.inc").write_text(between(read(ROOT / "android/host/bioshock_settings.c"), "#include <errno.h>\n#include <sys/syscall.h>",
                                              "void void_bioshock_settings_poll(void) {").replace("#include <sys/syscall.h>\n", "")
                                      .replace("#include <unistd.h>\n", "").replace("__attribute__((weak))", ""), encoding="utf-8")
    rows = []
    for count in (7, 8, 9, 11, 12):
        split = -(-count // 2)
        for row in range(count):
            rows.append((count, row, movie.COLUMNS[row >= split], movie.ROW_TOP + movie.ROW_PITCH * (row if row < split else row - split),
                         movie.ROW_WIDTH, movie.ROW_HEIGHT))
    rows += [(7, 12 + tab, 641 + (tab - 2) * movie.TAB_PITCH, movie.TAB_Y, movie.TAB_WIDTH, movie.TAB_HEIGHT) for tab in range(5)]
    back = next(item for item in movie.BACKDROP if item[1] == "200")
    rows.append((7, 17, back[2], back[3], 146, 32))
    assert movie.FRAME == 25 and movie.ROWS == 12
    (out / "expected.inc").write_text("".join("{%d,%d,%.2ff,%.2ff,%.2ff,%.2ff},\n" % row for row in rows))
    compiler = os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang")
    command = [compiler] if compiler else [shutil.which("zig"), "cc"]
    subprocess.run([*command, "-std=gnu11", "-Wall", "-Wextra", "-Wno-unused-function", "-Wno-pointer-bool-conversion", "-O1", "-UNDEBUG", "-I", str(out), "-I", str(ROOT / "android/host"),
                    str(ROOT / "tests/test_port_menu_host.c"), "-o", str(out / "test.exe"), "-lm"], check=True)
    subprocess.run([str(out / "test.exe")], check=True)
print(f"port menu: ok ({len(android)} settings, {len(restart)} need a restart)")
