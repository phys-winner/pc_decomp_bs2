#ifdef UT3_ANDROID_APP
#include <jni.h>
#endif
#include "host.h"
#include "input.h"
#ifdef UT3_ANDROID_APP
#include <jni.h>
#endif
#if BS2_BS1_HOOKS
/* Original Flash HUD on screens wider than 4:3.
 *
 * BioShock's gameswf viewport rule (10A658A0, branch 10A65925) stretches every
 * 1280x720 stage onto a screen wider than 4:3 with set_scale(1,1): at
 * 2780x1264 the HUD is 1.237 times too wide (the round reticle, the gauges).
 * Lifted call-site overrides (tools/lift_game.py: 10A78FAD open, 10A749C1
 * resize) call void_bioshock_flash_viewport after the original setup and the
 * movie's own SetRes ran. A movie whose SetRes declares PortAspectLayout (the
 * patched HUDPC/HUDRadial) gets the original 4:3 mechanism generalised: the
 * uniform 720/h scale, the matching mouse scale, and PortHudLayout(width,
 * uiScale, clear) re-anchors its groups to the screen edges. Every other
 * movie, and an unpatched HUD, keeps the original behaviour. */
#include "host.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

extern int void_android_port_setting(const char *key, const char *value, char *out, size_t cap) __attribute__((weak));
extern uint32_t void_bioshock_named_movie(const char *name);

static float port_float(const char *key, float fallback, float minimum, float maximum)
{
    char out[32];
    if (!void_android_port_setting || void_android_port_setting(key, NULL, out, sizeof out)) return fallback;
    float value = strtof(out, NULL);
    return isfinite(value) ? fminf(maximum, fmaxf(minimum, value)) : fallback;
}

typedef struct {
    void_regs regs;
#ifdef RECOMP_X87_WINDOW
    double window[RECOMP_X87_SLOTS];
    int64_t integers[RECOMP_X87_SLOTS];
    int sp;
#endif
} guest_state;

static void state_save(guest_state *s)
{
    void_regs_save(&s->regs);
#ifdef RECOMP_X87_WINDOW
    s->sp = g_fp_sp;
    memcpy(s->window, g_st_win, sizeof s->window);
    memcpy(s->integers, g_st_i64_win, sizeof s->integers);
#endif
}

static void state_load(const guest_state *s)
{
#ifdef RECOMP_X87_WINDOW
    g_fp_sp = s->sp;
    memcpy(g_st_win, s->window, sizeof s->window);
    memcpy(g_st_i64_win, s->integers, sizeof s->integers);
#endif
    void_regs_load(&s->regs);
}

/* QA switches (perf-flags): BIOSHOCK_HUD_ASPECT=0 keeps the original stage
 * scale, BIOSHOCK_HUD_LAYOUT=0 skips PortHudLayout, BIOSHOCK_HUD_TRACE=1 logs
 * layout variables read back from the movie. */
static int hud_flag(const char *name, int fallback)
{
    const char *value = getenv(name);
    return value && *value ? *value == '1' : fallback;
}

/* movie_root vtbl[22] get_variable (10BF6690) as text, or NULL. */
static int hud_variable(uint32_t root, const char *path, char *out, size_t cap)
{
    uint32_t name = void_gstrdup(path);
    if (!name) return 0;
    uint32_t args[1] = {name};
    uint32_t text = void_call_guest_this(0x10BF6690u, root, 1, args);
    void_gfree(name);
    size_t i = 0;
    if (text >= 0x10000u)
        for (; i + 1 < cap && void_vm_readable(text + (uint32_t)i, 1) && MEM8(text + (uint32_t)i); ++i)
            out[i] = (char)MEM8(text + (uint32_t)i);
    out[i] = 0;
    return text >= 0x10000u;
}

static void hud_trace(uint32_t root)
{
    static const char *const paths[] = {"PortStageWidth", "PortHudScale", "PortHudClear", "_visible", "_x",
        "healthBar._x", "healthBar._xscale", "healthBar._visible", "maxHealth", "healthBarWidth", "HealthBGMidStartWidth",
        "healthBar.HealthBGMid._x", "healthBar.HealthBGMid._width", "healthBar.HealthBGMid._xscale",
        "healthBar.HealthBGCapEnd._x", "healthBar.healthBar_mc._x", "healthBar.healthBar_mc._width",
        "healthBar.healthBar_mc._xscale", "bioAmmoBar.BioAmmoBGMid._width", "bioAmmoBar.BioAmmoBGCapEnd._x",
        "_y", "centerBox._x", "centerBox.EnemyType._x", "centerBox.EnemyType._y",
        "centerBox.EnemyType._xscale", "centerBox.EnemyType._yscale", "centerBox.EnemyType._currentframe",
        "WidescreenBars._currentframe", "WidescreenBars._x", "WidescreenBars._y", "WidescreenBars._yscale"};
    char line[2048], value[64];
    int used = snprintf(line, sizeof line, "[flash-aspect] trace");
    for (unsigned i = 0; i < sizeof paths / sizeof *paths && used < (int)sizeof line - 96; ++i) {
        if (!hud_variable(root, paths[i], value, sizeof value)) strcpy(value, "?");
        used += snprintf(line + used, sizeof line - (size_t)used, " %s=%s", paths[i], value);
    }
    void_log("%s", line);
}

/* movie_root vtbl[22] get_variable (10BF6690): "1" only from the patched SetRes. */
static int aspect_aware(uint32_t root)
{
    uint32_t path = void_gstrdup("PortAspectLayout");
    if (!path) return 0;
    uint32_t args[1] = {path};
    uint32_t text = void_call_guest_this(0x10BF6690u, root, 1, args);
    int aware = text >= 0x10000u && void_vm_readable(text, 2) && MEM8(text) == '1' && MEM8(text + 1) == 0;
    void_gfree(path);
    return aware;
}

/* Original movie CallMethod (10A66CD0, cdecl, printf-style argument list). */
static void hud_layout_call(uint32_t movie, const char *width, const char *scale, const char *clear, const char *mode)
{
    uint32_t name = void_gstrdup("PortHudLayout"), format = void_gstrdup("%s,%s,%s,%s");
    uint32_t a = void_gstrdup(width), b = void_gstrdup(scale), c = void_gstrdup(clear), d = void_gstrdup(mode);
    if (name && format && a && b && c && d) {
        uint32_t args[] = {movie, name, format, a, b, c, d};
        (void)void_call_guest(0x10A66CD0u, 7, args, 0);
    }
    if (d) void_gfree(d);
    if (c) void_gfree(c);
    if (b) void_gfree(b);
    if (a) void_gfree(a);
    if (format) void_gfree(format);
    if (name) void_gfree(name);
}

/* Stage geometry of a movie, or 0 when it is not a live aspect-aware stage. */
static int hud_stage(uint32_t movie, uint32_t *root_out, uint32_t *def_out, uint32_t *w_out, uint32_t *h_out)
{
    if (movie < 0x10000u || movie > UINT32_MAX - 272 || !void_vm_readable(movie, 272)) return 0;
    uint32_t root = MEM32(movie + 268), w = MEM32(movie + 104), h = MEM32(movie + 108);
    if (root < 0x10000u || root > UINT32_MAX - 36 || !void_vm_readable(root, 36) || !w || !h || w > 16384 || h > 16384)
        return 0;
    uint32_t def = MEM32(root + 8);
    if (def < 0x10000u || def > UINT32_MAX - 124 || !void_vm_readable(def + 116, 8)) return 0;
    *root_out = root; *def_out = def; *w_out = w; *h_out = h;
    return 1;
}

static void hud_relayout_locked(uint32_t movie, uint32_t w, uint32_t h)
{
    char width[32] = "0", scale[16], clear[16];
    if ((uint64_t)h * 4 < (uint64_t)w * 3) snprintf(width, sizeof width, "%.3f", 720.0 * (double)w / (double)h);
    snprintf(scale, sizeof scale, "%.3f", (double)port_float("uiScale", 1.0f, 1.0f, 1.5f));
    snprintf(clear, sizeof clear, "%.3f", (double)port_float("hudClear", 0.0f, 0.0f, 400.0f));
    /* Mode 1 moves the whole stage for the Pause clearance: the original HUD
     * script measures its gauges' own x, so they keep it. QA overrides:
     * BIOSHOCK_HUD_SCALE, BIOSHOCK_HUD_CLEAR, BIOSHOCK_HUD_SHIFTMODE. */
    const char *mode = hud_flag("BIOSHOCK_HUD_SHIFTMODE", 1) ? "1" : "0";
    const char *value = getenv("BIOSHOCK_HUD_SCALE");
    if (value && *value) snprintf(scale, sizeof scale, "%.3f", strtod(value, NULL));
    value = getenv("BIOSHOCK_HUD_CLEAR");
    if (value && *value) snprintf(clear, sizeof clear, "%.3f", strtod(value, NULL));
    hud_layout_call(movie, width, scale, clear, mode);
}

void void_bioshock_flash_viewport(uint32_t movie)
{
    uint32_t root, def, w, h;
    if (!hud_stage(movie, &root, &def, &w, &h)) return;
    guest_state saved;
    state_save(&saved);
    if (aspect_aware(root)) {
        if ((uint64_t)h * 4 < (uint64_t)w * 3 && hud_flag("BIOSHOCK_HUD_ASPECT", 1)) {
            /* The original wide branch stored set_scale(1,1) and mouse scale
             * 1280/w; generalise its 4:3 set_scale(0.75,1): the visible stage
             * is [0, 720*w/h] at the uniform 720/h scale (16:9 keeps 1.0). */
            float sx = 720.0f * (float)w / (1280.0f * (float)h), mouse;
            memcpy(GPTR(def + 116), &sx, sizeof sx);   /* the field vtbl[18] 10BF64A0 writes */
            memcpy(&mouse, GPTR(movie + 248), sizeof mouse);
            mouse *= sx;                                 /* 1280/w -> 720/h */
            memcpy(GPTR(movie + 248), &mouse, sizeof mouse);
        }
        if (hud_flag("BIOSHOCK_HUD_LAYOUT", 1)) hud_relayout_locked(movie, w, h);
        if (hud_flag("BIOSHOCK_HUD_TRACE", 0)) hud_trace(root);
        static unsigned logged;
        if (logged++ < 8) void_log("[flash-aspect] movie %08X %ux%u: uniform HUD stage, layout applied", movie, w, h);
    }
    state_load(&saved);
}

/* QA: the live HUD's layout and gauge variables, once gameplay shows it. */
void void_bioshock_flash_trace(void)
{
    if (!hud_flag("BIOSHOCK_HUD_TRACE", 0)) return;
    uint32_t movie = void_bioshock_named_movie("HUD"), root, def, w, h;
    if (!hud_stage(movie, &root, &def, &w, &h)) return;
    guest_state saved;
    state_save(&saved);
    hud_trace(root);
    state_load(&saved);
}

/* A UI scale change applies to the live HUD at once (settings bridge). */
void void_bioshock_flash_relayout(void)
{
    uint32_t movie = void_bioshock_named_movie("HUD"), root, def, w, h;
    if (!hud_stage(movie, &root, &def, &w, &h)) return;
    guest_state saved;
    state_save(&saved);
    if (aspect_aware(root)) hud_relayout_locked(movie, w, h);
    state_load(&saved);
}

#else
/* BS2 1.5: the setup seam takes the guest's ordinary wide path rather than
 * changing shared movie definitions or individual animated HUD children.
 * This keeps SetRes and the guest's mouse mapping in the same transform. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

int void_bs2_flash_fill_enabled(void)
{
    const char *value = getenv("BIOSHOCK_FLASH_FILL");
    return !value || strcmp(value, "0") != 0;
}

/* FileName (+44) or PathName (+38), both FString UTF-16. Avoid guest calls,
 * constrain output and replace controls/non-ASCII so this is one log line. */
static void bs2_flash_name(uint32_t movie, char *out, size_t cap)
{
    static const unsigned fields[] = {0x44, 0x38};
    for (unsigned n = 0; n < sizeof fields / sizeof fields[0]; ++n) {
        uint32_t data = MEM32(movie + fields[n]), count = MEM32(movie + fields[n] + 4);
        if (count < 2 || count > 512 || data < 0x10000u ||
            data > UINT32_MAX - count * 2u || !void_vm_readable(data, count * 2u) ||
            MEM16(data + (count - 1) * 2u) != 0) continue;
        size_t i = 0;
        for (; i + 1 < cap && i + 1 < count; ++i) {
            unsigned c = MEM16(data + (uint32_t)i * 2u);
            if (!c) break;
            out[i] = c >= 32 && c <= 126 ? (char)c : '?';
        }
        out[i] = 0;
        if (i && strcmp(out, "NoFileSpecified") != 0) return;
    }
    if (cap) { strncpy(out, "<unknown>", cap - 1); out[cap - 1] = 0; }
}

/* Capture the beginning only for the pause movie; this is later than the
 * input request and earlier than SetRes. */
void void_bs2_pause_trace_flash_begin(uint32_t movie)
{
    extern int void_bs2_pause_trace_enabled(void);
    if (!void_bs2_pause_trace_enabled()) return;
    if (movie < 0x10000u || movie > UINT32_MAX - 292 || !void_vm_readable(movie, 292)) return;
    char name[160];
    bs2_flash_name(movie, name, sizeof name);
    if (strstr(name, "PausePC.swf")) {
        extern void void_bs2_pause_trace_begin(void);
        void_bs2_pause_trace_begin();
    }
}

/* Called once at 10A1F075, before SetRes, after setup's setters/mouse maths.
 * branch: wide ordinary, wide original special, wide fill, or narrow. The
 * definition may be shared: read only and report exactly what the guest set.
 * Offsets in the definition are twips, reported in stage pixels. */
void void_bs2_flash_setup_log(uint32_t movie, float set_w, float set_h, int branch)
{
    static const char *const branches[] = {"wide", "wide-special", "wide-fill", "narrow"};
    if (movie < 0x10000u || movie > UINT32_MAX - 292 || !void_vm_readable(movie, 292)) return;
    char name[160];
    bs2_flash_name(movie, name, sizeof name);
    if (strstr(name, "PausePC.swf")) {
        extern void void_bs2_pause_trace_mark(unsigned);
        void_bs2_pause_trace_mark(1);
    }
    extern void bioshock_mixer_load(int loading);   /* wasapi.c */
    if (strstr(name, "LevelFadeIn.swf")) bioshock_mixer_load(0);
    else if (strstr(name, "Fadeout.swf")) bioshock_mixer_load(1);
    uint32_t root = MEM32(movie + 288), def = 0;
    if (root >= 0x10000u && root <= UINT32_MAX - 12 && void_vm_readable(root, 12))
        def = MEM32(root + 8);
    float sx = NAN, sy = NAN, tx = NAN, ty = NAN;
    if (def >= 0x10000u && def <= UINT32_MAX - 132 && void_vm_readable(def + 116, 16)) {
        sx = MEMF(def + 116); sy = MEMF(def + 120);
        tx = MEMF(def + 124) / 20.0f; ty = MEMF(def + 128) / 20.0f;
    }
    void_log("[flash-fill] movie=%08X name=\"%s\" flag=%u viewport=%ux%u scale=(%.5g,%.5g) offset=(%.5g,%.5g) SetRes=(%.5g,%.5g) branch=%s",
             movie, name, MEM8(movie + 116) & 1u, MEM32(movie + 104), MEM32(movie + 108),
             (double)sx, (double)sy, (double)tx, (double)ty, (double)set_w, (double)set_h,
             branch >= 0 && branch < 4 ? branches[branch] : "unknown");
}

/* Called at 10A1F075 after the wide tail's SetPosition(0,ty)/SetScale(1,sy),
 * before SetRes. The wide tail stretches the 1280x720 stage over the whole
 * viewport (2.2:1 phones: x1.2375, round HUD gauges become ovals). The scale
 * fields are the VISIBLE part of the stage, not a magnification: the original
 * 16:10 branch shows 720*1.11 stage rows with ty = -(sy-1)*360 px. For the HUD
 * movie only, widen the window to 720*w/h stage columns around the centre
 * (2.2:1: x -152..1432; the HUD's own letterbox art spans -158..1444).
 * The guest has no mouse x offset, so its mouse scale stays: the HUD is driven
 * by keys and the pad, and the centre still maps to the centre. Menus keep the guest's
 * mapping because their touch calibration (input.c) assumes it.
 * BIOSHOCK_HUD_UNIFORM=0 restores the stretch. */
static uint32_t bs2_wide_hud;      /* movie root whose window void_bs2_flash_uniform has just widened, until its SetRes ran */
static float bs2_wide_side;        /* extra stage columns on each side */
static uint32_t bs2_hud_movie, bs2_hud_root;      /* the live HUD (HUDRadial.swf) and its movie root */
static int bs2_hud_offset = 5, bs2_hud_left_min;    /* the left groups stay at least this far in (1/1000 of the width): the pause button is in that corner */
static int bs2_hud_placed = -1;   /* setting "hudOffset": percent of the screen width between the groups and the sides */
void void_bs2_flash_uniform(uint32_t movie)
{
    bs2_wide_hud = 0;
    static int enabled = -1;
    if (enabled < 0) { const char *v = getenv("BIOSHOCK_HUD_UNIFORM"); enabled = !v || strcmp(v, "0") != 0; }
    if (!enabled || movie < 0x10000u || movie > UINT32_MAX - 292 || !void_vm_readable(movie, 292)) return;
    char name[160];
    bs2_flash_name(movie, name, sizeof name);
    if (!strstr(name, "HUDRadial.swf")) return;
    uint32_t w = MEM32(movie + 104), h = MEM32(movie + 108);
    uint32_t root = MEM32(movie + 288), def = 0;
    if (!w || !h || (uint64_t)h * 16u >= (uint64_t)w * 9u) {         /* 16:9 or narrower: guest mapping is uniform */
        if (w && h) { bs2_hud_movie = movie; bs2_hud_root = bs2_wide_hud = root; bs2_wide_side = 0; }
        return;
    }
    if (root >= 0x10000u && root <= UINT32_MAX - 12 && void_vm_readable(root, 12)) def = MEM32(root + 8);
    if (def < 0x10000u || def > UINT32_MAX - 132 || !void_vm_readable(def + 116, 16)) return;
    float sx = MEMF(def + 116);
    if (!(sx > 0.99f && sx < 1.01f)) return;                         /* not the plain wide tail (or already applied) */
    float kx = 720.0f * (float)w / (1280.0f * (float)h);          /* > 1 */
    float tx = (1.0f - kx) * 640.0f * 20.0f;
    memcpy(GPTR(def + 116), &kx, sizeof kx);
    memcpy(GPTR(def + 124), &tx, sizeof tx);
    bs2_wide_hud = root; bs2_wide_side = (kx - 1.0f) * 640.0f;
    bs2_hud_movie = movie; bs2_hud_root = root;
    static unsigned logged;
    if (logged++ < 4) void_log("[flash-uniform] %s %ux%u: sx=%.5g tx=%.5g px", name, w, h, (double)kx, (double)(tx / 20.0f));
}

/* Called at 10A1F0C0, right after SetRes (it places the groups for 1280x720). The widened window left the corner
 * groups inside the middle 16:9 part; move them to the real screen edges, unscaled, through the movie's own
 * set_variable (root vtbl[21], 10D75EB0). x = their place in HUDRadial.swf, rightBox = what SetRes gives it. The Little
 * Sister meters and the flip timer stay: at the edge they would lie under the left touch buttons. The middle (reticle,
 * hints, subtitles, letterbox) stays as well. BIOSHOCK_HUD_EDGES=0 leaves everything in the 16:9 part. */
static void bs2_hud_place(uint32_t root)
{
    static const struct { const char *path; float x; int side; } groups[] = {
        {"_root.healthBar._x", 111.0f, -1}, {"_root.bioAmmoBar._x", 116.0f, -1}, {"_root.hypoScrollBar._x", 87.0f, -1},
        {"_root.CurrentAbilityName._x", 240.0f, -1}, {"_root.ammoScrollBar._x", 177.0f, -1}, {"_root.BodyPogAnim._x", 47.0f, -1},
        {"_root.ResearchContainer._x", 109.0f, -1}, {"_root.rightBox._x", 320.0f, 1}, {"_root.PhoneCallIndicator._x", 932.0f, 1},
    };
    int offset = __atomic_load_n(&bs2_hud_offset, __ATOMIC_ACQUIRE);
    /* From the 16:9 place out to the edge, then back by the offset (a share of the visible width). */
    int least = __atomic_load_n(&bs2_hud_left_min, __ATOMIC_ACQUIRE);
    float width = 1280.0f + 2.0f * bs2_wide_side, shift = bs2_wide_side - width * (float)offset / 100.0f;
    float left = bs2_wide_side - width * (float)(offset * 10 > least ? offset * 10 : least) / 1000.0f;
    bs2_hud_placed = offset * 1000 + least;
    const char *v = getenv("BIOSHOCK_HUD_EDGES");
    if ((v && !strcmp(v, "0")) || MEM32(MEM32(root) + 84) != 0x10D75EB0u) return;
    unsigned moved = 0;
    for (unsigned i = 0; i < sizeof groups / sizeof *groups; ++i) {
        char text[24];
        snprintf(text, sizeof text, "%.2f", (double)(groups[i].x + (groups[i].side < 0 ? -left : shift)));
        uint32_t args[2] = {void_gstrdup(groups[i].path), void_gstrdup(text)};
        if (args[0] && args[1]) { (void)void_call_guest_this(0x10D75EB0u, root, 2, args); ++moved; }
        if (args[1]) void_gfree(args[1]);
        if (args[0]) void_gfree(args[0]);
    }
    static unsigned logged;
    if (logged++ < 8) void_log("[flash-edges] %u HUD groups moved by %.4g px, left by %.4g (offset %d %%, left at least %.1f %%)", moved, (double)shift, (double)left, offset, least / 10.0);
}
void void_bs2_flash_edges(uint32_t root)
{
    if (!root || root != bs2_wide_hud) return;
    bs2_wide_hud = 0;
    bs2_hud_place(root);
}

/* Once per message pump of the game (core.c): a changed offset moves the live HUD at once. */
int void_bs2_hud_offset_pending(void)
{
    return bs2_hud_placed >= 0 && bs2_hud_placed != __atomic_load_n(&bs2_hud_offset, __ATOMIC_ACQUIRE) * 1000 +
        __atomic_load_n(&bs2_hud_left_min, __ATOMIC_ACQUIRE);
}
void void_bs2_hud_offset_tick(void)
{
    if (!void_bs2_hud_offset_pending()) return;
    uint32_t movie = bs2_hud_movie, root = bs2_hud_root;
    if (movie < 0x10000u || !void_vm_readable(movie, 292) || !root || MEM32(movie + 288) != root ||
        !void_vm_readable(root, 12)) { bs2_hud_placed = -1; return; }   /* the next HUD is placed by its SetRes */
    char name[160];
    bs2_flash_name(movie, name, sizeof name);
    if (!strstr(name, "HUDRadial.swf")) { bs2_hud_placed = -1; return; }
    bs2_hud_place(root);
}

#ifdef UT3_ANDROID_APP
JNIEXPORT void JNICALL Java_org_bioshock2_port_GameActivity_nativeHudOffset(JNIEnv *env, jclass cls, jint percent, jint left_min)
{
    (void)env; (void)cls;
    if (percent >= 0 && percent <= 15) __atomic_store_n(&bs2_hud_offset, (int)percent, __ATOMIC_RELEASE);
    if (left_min >= 0 && left_min <= 150) __atomic_store_n(&bs2_hud_left_min, (int)left_min, __ATOMIC_RELEASE);
}
#endif

void void_bioshock_flash_viewport(uint32_t movie) { (void)movie; }
void void_bioshock_flash_trace(void) { }
void void_bioshock_flash_relayout(void) { }
#endif

/* tools/build_android.py, 0x10D83467: a sprite instance advanced after its movie definition was released. */
void void_bs2_flash_orphan(uint32_t sprite)
{
    static unsigned seen;
    if (seen++ < 8) void_log("[flash] sprite %08X has no movie definition any more: advance skipped", sprite);
}
