"""Rows R32-R47 of the playtest: small faults found while checking. Needs node, javac, zig (Windows) and, for the options hub, the built pausePC.swf."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import patch_native_settings as movie  # noqa: E402

JAVA = Path(os.environ.get("JAVA_HOME", "C:/Program Files/Java/jdk-24")) / "bin"
PORT = ROOT / "android/app/src/org/bioshock2/port"
read = lambda path: (ROOT / path).read_text(encoding="utf-8")


def between(text, start, end, last=False):
    first = text.index(start)
    stop = text.index(end, first)
    return text[first:stop + (len(end) if last else 0)]


def run_c(out, name, source):
    path = out / f"{name}.c"
    path.write_text(source, encoding="utf-8")
    subprocess.run(["zig", "cc", "-target", "x86_64-windows-gnu", "-std=gnu11", "-O1", "-UNDEBUG", "-Wall", "-Wno-unused",
                    str(path), "-o", str(out / f"{name}.exe")], check=True, env={**os.environ, "ZIG_LOCAL_CACHE_DIR": str(out / "zig")})
    subprocess.run([str(out / f"{name}.exe")], check=True)


HUB = r"""
const fs = require("fs"), assert = require("assert"), base = process.argv[2];
const read = n => fs.readFileSync(base + "/" + n, "utf8");
const block = (text, name) => { const at = text.indexOf("function " + name + "("); assert(at >= 0, name);
  let i = text.indexOf("{", at), depth = 0; for (;; i++) { if (text[i] === "{") depth++; if (text[i] === "}" && !--depth) return text.slice(at, i + 1); } };
const hub = read("frame_6/DoAction.as"), common = read("frame_1/DoAction_3.as");
const CREAM = 16777164, LIT = 8121586;
const root = {_currentframe: 6, ScrollBar0: {}, SlotHolder: {}, UpDownMovementKiller: {_currentframe: 1, gotoAndPlay() {}},
  SaveScreen: 3, PauseLoadScreen: 4, bScrollableList: false, UIHighlightUpSpecialCode() {}, UIHighlightDownSpecialCode() {}, AcceptOrSelect() {}};
for (let i = 0; i < 5; i++) root.SlotHolder["Slot" + i] = {frame: 1, _visible: true, Selectable: true, _y: i, gotoAndStop(n) { this.frame = n; }};
root.SlotHolder.Slot4.OptionTextColor = {textColor: CREAM};
for (let i = 0; i < 11; i++) root["Gatherer" + i] = {};
root.GathererLabel = {}; root.accept_mc = {};
const names = ["SelectSlot"], hubNames = ["PortHubColor", "UIHighlightUp", "UIHighlightDown"];
new Function("_root", "fscommand", "trace", names.map(n => block(common, n)).join("\n") + hubNames.map(n => block(hub, n)).join("\n") +
  [...names, ...hubNames].map(n => `_root.${n} = ${n};`).join(""))(root, () => {}, () => {});
root.maxSelections = 5; root.selectorPos = 0; root.SlotHolder.Slot0.gotoAndStop(2); root.PortHubColor();
const check = want => { assert.strictEqual(root.selectorPos, want);
  for (let i = 0; i < 5; i++) assert.strictEqual(root.SlotHolder["Slot" + i].frame, i === want ? 2 : 1);
  assert.strictEqual(root.SlotHolder.Slot4.OptionTextColor.textColor, want === 4 ? LIT : CREAM); };
check(0);
for (const want of [1, 2, 3, 4, 0]) { root.UIHighlightDown(); check(want); }
for (const want of [4, 3, 4]) { want === 4 ? root.selectorPos === 3 ? root.UIHighlightDown() : root.UIHighlightUp() : root.UIHighlightUp(); check(want); }
root.SelectSlot(1); check(1); root.SelectSlot(4); check(4); root.SelectSlot(0); check(0);
console.log("options hub: ok");
"""


def options_hub(out):
    """R32: the port's row keeps its text when it is chosen and takes the colour of the other rows."""
    if not movie.OUTPUT.exists():
        return print("options hub: skipped, build/native-settings/pausePC.swf is not built")
    movie.ffdec("-swf2xml", movie.OUTPUT, out / "hub.xml")
    movie.ffdec("-export", "script", out / "hub", movie.OUTPUT)
    import xml.etree.ElementTree as ET
    root = ET.parse(out / "hub.xml").getroot()
    slots = [node for holder in root.iter("item") if holder.get("type") == "DefineSpriteTag"
             for node in holder.iter("item") if node.get("name") == "Slot4" and node.find("matrix").get("translateY") == str(round(507.2 * 20))]
    assert len(slots) == 1
    slot = next(node for node in root.iter("item") if node.get("spriteId") == slots[0].get("characterId"))
    steps = [(node.get("type"), node.get("depth"), node.get("name")) for node in slot.find("subTags")]
    assert steps == [("DoActionTag", None, None), ("PlaceObject2Tag", "1", None), ("PlaceObject2Tag", "2", "OptionTextColor"),
                     ("ShowFrameTag", None, None), ("ShowFrameTag", None, None)], steps
    face = next(node for node in root.iter("item") if node.get("characterID") == next(
        step.get("characterId") for step in slot.find("subTags") if step.get("name") == "OptionTextColor"))
    colour = face.find("textColor")
    assert [colour.get(part) for part in ("red", "green", "blue")] == ["255"] * 3, "R47: textColor is multiplied by this colour"
    (out / "hub.js").write_text(HUB, encoding="utf-8")
    subprocess.run([shutil.which("node"), str(out / "hub.js"), str(out / "hub/scripts")], check=True)


def arrows(out, source):
    """R33: keyboard arrows in the menus; a key keeps its meaning until it goes up."""
    run_c(out, "arrows", "#include <stdint.h>\n#include <assert.h>\n#include <stdio.h>\n" +
          between(source, "enum { MENU_KEYS_PAGE", "static pthread_mutex_t menu_arrow_lock") + r"""
int main(void)
{
    const int all = 64 | 128 | 256 | 512; const char want[] = "AWDS";
    for (uint32_t i = 0; i < 4; ++i) {
        assert(void_menu_arrow(0x25 + i, 1, all, 1) == (uint32_t)want[i]);
        assert(void_menu_arrow(0x25 + i, 1, 0, 0) == (uint32_t)want[i]);      /* repeat before the pump saw the menu close */
        assert(!void_menu_arrow_over(all));
        assert(void_menu_arrow_over(0) == (uint32_t)want[i] && !void_menu_arrow_over(0)); /* R43: released once */
        assert(void_menu_arrow(0x25 + i, 1, 0, 0) == 0 && void_menu_arrow(0x25 + i, 1, all, 1) == 0); /* still held: over */
        assert(void_menu_arrow(0x25 + i, 0, 0, 0) == (uint32_t)want[i]);
        assert(void_menu_arrow(0x25 + i, 0, all, 1) == 0x25 + i);             /* an UP without its DOWN */
        assert(void_menu_arrow(0x25 + i, 1, 0, 0) == 0x25 + i);               /* play: the player's own binding */
        assert(!void_menu_arrow_over(0));                                     /* a real arrow in play is left alone */
        assert(void_menu_arrow(0x25 + i, 0, all, 1) == 0x25 + i);
        assert(void_menu_arrow(0x25 + i, 1, all, 11) == 0x25 + i);            /* the page that binds keys */
        assert(void_menu_arrow(0x25 + i, 0, all, 11) == 0x25 + i);
        assert(void_menu_arrow(0x25 + i, 1, 512 | 4096, 0) == 0x25 + i);      /* combination lock: no menu keys */
        void_menu_arrow(0x25 + i, 0, 0, 0);
    }
    assert(void_menu_arrow(0x25, 1, 64 | 128 | 512, 0) == 0x25); void_menu_arrow(0x25, 0, 0, 0); /* up and down only */
    assert(void_menu_arrow(0x26, 1, 64 | 128 | 512, 0) == 'W'); void_menu_arrow(0x26, 0, 0, 0);
    assert(void_menu_arrow('W', 1, all, 1) == 'W');
    puts("menu arrows: ok");
}
""")


def mouse_release(out, source):
    """R40: a click read from the queue, the mouse unplugged, then the delivery."""
    pump = between(source, "post_pending:;", "    uint32_t hwnd = void_window_main();").replace("post_pending:;", "")
    run_c(out, "mouse", r"""#include <stdint.h>
#include <assert.h>
#include <stdio.h>
typedef struct { uint32_t msg, wparam, lparam; int touch; uint64_t context; } pending_t;
#define BS2_BS1_HOOKS 0
#define pthread_mutex_lock(x) before_lock()
#define pthread_mutex_unlock(x) ((void)0)
static pending_t pending[512]; static int pending_count, ui_wait_physical, ui_waiting, ui_button_physical, ui_button_waiting;
static struct { int active; } physical_steer;
static uint8_t mouse_buttons[8], physical_buttons[8], touch_buttons[8], ui_mouse_buttons[8], mouse_latched[8];
static unsigned physical_mouse_target_buttons, physical_mouse_seen_buttons; static float physical_mouse_x_fraction, physical_mouse_y_fraction;
static int physical_mouse_look_x, physical_mouse_look_y, physical_mouse_dx, physical_mouse_dy, touch_game_active = 1, pointer_seen;
static uint64_t physical_mouse_context, physical_mouse_ns, pointer_moved_ns, touch_cursor_context = 7;
static const uint16_t mouse_down_message[5] = {0x201, 0x204, 0x207, 0x20B, 0x20B}, mouse_up_message[5] = {0x202, 0x205, 0x208, 0x20C, 0x20C};
static int pointer_ui_message(pending_t e) { return e.msg == 0x201 || e.msg == 0x202; }
static void clamp_cursor_locked(int x, int y) {}
static uint64_t void_monotonic_ns(void) { return 1; }
static void mouse_wheel_state_locked(int d) {}
static uint32_t mouse_wparam_locked(void) { return mouse_buttons[0] ? 1 : 0; }
static void mouse_button_state_locked(int b, int down) { mouse_buttons[b] = down ? 0x80 : 0; }
static void mouse_button_locked(int b, int down) { mouse_button_state_locked(b, down); }
static int physical_button_state_locked(int b, int down) { if (physical_buttons[b] == down) return 0; physical_buttons[b] = (uint8_t)down; return !touch_buttons[b]; }
static int unplug; static void physical_mouse_release_locked(void);
static void before_lock(void) { if (unplug) { unplug = 0; physical_mouse_release_locked(); } }
""" + between(source, "static int queued_physical_pointer(", "void void_input_physical_release(int keyboard)") + r"""
static int deliver(unsigned releases, pending_t *local, int n) {
""" + pump + r"""
    return local[0].msg != 0;
}
int main(void)
{
    pending_t down = {0x201, 1, 0, 0, 7}, up = {0x202, 0, 0, 0, 7}, e = down;
    assert(deliver(physical_mouse_releases, &e, 1) && mouse_buttons[0]);
    e = up; assert(deliver(physical_mouse_releases, &e, 1) && !mouse_buttons[0]);
    e = down; unplug = 1; assert(!deliver(physical_mouse_releases, &e, 1) && !mouse_buttons[0] && !physical_buttons[0]);
    e = down; assert(deliver(physical_mouse_releases, &e, 1) && mouse_buttons[0]);
    puts("mouse release: ok");
}
""")
    assert "unsigned releases = physical_mouse_releases;" in between(source, "void void_input_pump(void)", "post_pending:;")
    assert "if (!local[i].msg ||" in source


def gles_discard(out):
    """R36: no memory for the next storage: the old one is written only after the draws that read it."""
    source = read("android/render10/r10_gles.c")
    run_c(out, "discard", r"""#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
typedef unsigned GLuint, GLenum; typedef void *GLsync; typedef intptr_t GLsizeiptr;
enum { DYN_TURNS = 3, GL_COPY_WRITE_BUFFER, GL_DYNAMIC_DRAW, GL_SYNC_GPU_COMMANDS_COMPLETE, GL_SYNC_FLUSH_COMMANDS_BIT, GL_TIMEOUT_EXPIRED, GL_WAIT_FAILED };
struct dyn_store { GLuint id[3]; GLsync fence[3]; void *map[3]; uint64_t used[3]; uint32_t bytes, slot; int fallback, rounds; struct { int count; } written; };
typedef struct { struct dyn_store *dyn; GLuint id; int stale, gpu_bound; } gl_res;
static struct { uint64_t done; } pictures; static void *r10_dev; static uint64_t dyn_bytes;
static char log_[64]; static int memory;
#define R10_LOG(...) ((void)0)
static void glDeleteSync(GLsync s) {} static GLsync glFenceSync(GLenum a, int b) { return &pictures; }
static GLenum glClientWaitSync(GLsync s, int f, unsigned long long t) { strcat(log_, "W"); return 0; }
static void glFinish(void) { strcat(log_, "F"); } static void glBindBuffer(int a, GLuint b) {} static void glBufferData(int a, GLsizeiptr b, const void *c, int d) {}
static void pictures_wait(void *d, uint64_t n) {}
static int dyn_alloc(struct dyn_store *s, uint32_t slot, const void *d) { if (memory) s->id[slot] = slot + 1; return memory; }
static uint32_t dyn_write(struct dyn_store *s, uint32_t slot, uint32_t at, uint32_t n, const void *d) { char c[2] = {(char)('0' + slot), 0}; strcat(log_, c); return 0; }
""" + between(source, "static void dyn_rotate(", "int r10_gles_buffer_persist(") + r"""
int main(void)
{
    struct dyn_store s = {.id = {1}, .bytes = 16}; gl_res g = {.dyn = &s, .id = 1, .stale = 1};
    dyn_rotate(&g, "x"); assert(!strcmp(log_, "F0") && s.slot == 0 && g.id == 1);
    *log_ = 0; dyn_rotate(&g, NULL); assert(!strcmp(log_, "F") && s.slot == 0);
    *log_ = 0; memory = 1; dyn_rotate(&g, "x"); assert(!*log_ && s.slot == 1 && g.id == 2);
    puts("discard without memory: ok");
}
""")


def java_rules(out):
    """R34: what is stored for a rate, and that it finds its mode again. R39: a waiting swipe ends with its scene."""
    activity = (PORT / "GameActivity.java").read_text(encoding="utf-8")
    (out / "Rates.java").write_text("class Rates {\n static final float DEFAULT_FPS = 60f, RATE_TOLERANCE = 0.5f;\n" +
        between(activity, "    static float resolveFps(", "    /** What is stored") + between(activity, "    static float savedFps(", "    private float fpsLimit()") + """
 static void same(float a, float b) { if (a != b) throw new AssertionError(a + " != " + b); }
 public static void main(String[] x) {
  float[] rates = {30.000002f, 45f, 60.000004f, 90f, 120.00001f};
  for (float rate : rates) { same(savedFps(rate), Math.round(rate)); same(resolveFps(rates, savedFps(rate)), rate); }
  same(savedFps(59.94006f), 59.94006f); same(savedFps(82.5f), 82.5f); same(savedFps(0), 0); same(resolveFps(rates, 0), 0);
  System.out.println("stored rate: ok");
 }
}
""", encoding="utf-8")
    subprocess.run([str(JAVA / "javac.exe"), "-encoding", "UTF-8", "-d", str(out), str(out / "Rates.java")], check=True)
    subprocess.run([str(JAVA / "java.exe"), "-cp", str(out), "Rates"], check=True)
    assert "preferences.put(key, savedFps(selected));" in activity
    controls = (PORT / "GameControls.java").read_text(encoding="utf-8")
    scene = between(controls, "if(context!=cursorContext||nowCovered!=covered) {", "layoutDirty=true;updateGyro();invalidate();")
    assert "if(!playing){removeCallbacks(swipeSend);slots.dropPending();}" in scene
    print("waiting swipe: ok")


def default_keys(out):
    """R46: the files the key page's "Defaults" button reads carry the port's own bindings."""
    profile = read("android/app/src/org/bioshock2/port/NativeProfile.java")
    (out / "Defaults.java").write_text("""
import java.io.*; import java.nio.*; import java.nio.charset.*; import java.nio.file.*; import java.util.*;
final class AssignableActions { static final int KEY_EVE = 1, KEY_FOV = 2, KEY_CONTAINER = 4; }
public class Defaults {
""" + between(profile, "    static void applyDefaultBindings(", "    private static void requireWithinProfile(") + """
    public static void main(String[] args) throws Exception {
        File folder = new File(args[0]);
        String game = "[Default]\\r\\nT=ZoomCycle\\r\\nF6=EquipAbility6\\r\\nF9=\\r\\nF10=\\r\\n[ContainerUIActive]\\r\\nF6=EquipAbility6\\r\\nF9=\\r\\n";
        String port = "[Default]\\r\\nT=ZoomCycle\\r\\nF6=EquipAbility6\\r\\nF9=InjectBioAmmo\\r\\nF10=SetFOV 105\\r\\n[ContainerUIActive]\\r\\nF6=CollectContainerItemInSlot 0\\r\\nF9=\\r\\n";
        Path user = folder.toPath().resolve("DefUser_int.ini"), other = folder.toPath().resolve("Default.ini");
        Files.writeString(user, game); Files.writeString(other, game);
        for (int i = 0; i < 2; ++i) { applyDefaultBindings(folder, false, false, 7); if (!Files.readString(user).equals(port)) throw new Error(Files.readString(user)); }
        if (!Files.readString(other).equals(game) || folder.list().length != 2) throw new Error("another file changed");
        applyDefaultBindings(folder, false, false, 0);
        if (!Files.readString(user).equals(game)) throw new Error("switched off");
        System.out.println("key defaults: ok");
    }
}
""", encoding="utf-8")
    folder = out / "binaries"
    folder.mkdir()
    subprocess.run([str(JAVA / "javac.exe"), "-encoding", "UTF-8", "-d", str(out), str(out / "Defaults.java")], check=True)
    subprocess.run([str(JAVA / "java.exe"), "-cp", str(out), "Defaults", str(folder)], check=True)


work = ROOT / "build/known-problems-test"
work.mkdir(parents=True, exist_ok=True)
with tempfile.TemporaryDirectory(dir=work) as temporary:
    out, source = Path(temporary), read("android/host/input.c")
    arrows(out, source)
    mouse_release(out, source)
    gles_discard(out)
    java_rules(out)
    default_keys(out)
    options_hub(out)
