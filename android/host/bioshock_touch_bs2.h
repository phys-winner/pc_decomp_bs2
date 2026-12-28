/* BS2 Classic 1.5: W42b verified UObject layout. Only called by the VM owner.
 * Reflection caches are keyed by class; no BS1 addresses or guest calls. */
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "touch_tap.h"
#include "touch_menu_state.h"
extern int void_machine_is_owned(void);
extern int void_bioshock_fov(int foreground);

/* BIOSHOCK_TOUCH_OBSERVE: 0 = the observation reads everything at every call. 1 (default) = a part of it whose every read would return
 * what it returned last time keeps its result. 2 = as 1, but the part is read as well and compared.
 * The pump observes at every PeekMessage, and the engine polls about 200 000 times around a level load (10AA73A0, the progress call of
 * its shader loop) without anything changing in between; most of the cost are class names, compared one character after the other.
 * There is no age limit and no guess about what may change: a list holds every word the last reading looked at, names included, and
 * the result stays only while all of them are the same. Never kept: a reading that wrote something (FOV), that met an unreadable or read-only page,
 * that did not fit the list, or whose answer depends on the clock. Only the owner of the machine comes here, as before. */
#define TOUCH_SEEN 768
#define TOUCH_SEEN_PAGES 128
typedef struct {
    int valid, broken;
    unsigned count, pages;
    struct { uint32_t address, value; } seen[TOUCH_SEEN];
    uint32_t page[TOUCH_SEEN_PAGES];
} touch_memo;
static touch_memo *touch_recording;
static struct { unsigned calls, kept, read, different, words; } touch_observed;
static int touch_observe_mode(void)
{
    static int mode = -1;
    if (mode < 0) {
        const char *value = getenv("BIOSHOCK_TOUCH_OBSERVE");
        mode = value && *value >= '0' && *value <= '2' ? *value - '0' : 1;
    }
    return mode;
}
static void touch_unsure(void) { if (touch_recording) touch_recording->broken = 1; }
static void touch_note(uint32_t address)
{
    touch_memo *m = touch_recording;
    if (m->broken) return;
    if (m->count == TOUCH_SEEN) { m->broken = 1; return; }
    m->seen[m->count].address = address;
    m->seen[m->count++].value = MEM32(address);
    for (uint32_t page = address >> 12; page <= (address + 3) >> 12; ++page) {
        unsigned i = m->pages;
        while (i && m->page[i - 1] != page) --i;
        if (i) continue;
        if (m->pages == TOUCH_SEEN_PAGES) { m->broken = 1; return; }
        m->page[m->pages++] = page;
    }
}
static void touch_record(touch_memo *m)
{
    m->valid = m->broken = 0;
    m->count = m->pages = 0;
    touch_recording = touch_observe_mode() ? m : NULL;
}
static void touch_record_end(touch_memo *m)
{
    m->valid = touch_recording == m && !m->broken;
    touch_recording = NULL;
}
static int touch_unchanged(const touch_memo *m)
{
    if (!m->valid) return 0;
    for (unsigned i = 0; i < m->pages; ++i)
        if (!void_vm_readable(m->page[i] << 12, 4096)) return 0;
    for (unsigned i = 0; i < m->count; ++i)
        if (MEM32(m->seen[i].address) != m->seen[i].value) return 0;
    return 1;
}
static void touch_differs(const char *part, uint32_t was, uint32_t is)
{
    if (touch_observed.different++ < 32) void_log("[touch-observe] DIFFERENT %s: kept %08X, read %08X", part, was, is);
}

static int touch_member(uint32_t object, uint32_t offset)
{
    if (object < 0x10000u || offset > 65536u || object > UINT32_MAX - offset - 4u) return 0;
    if (!void_vm_readable(object + offset, 4)) { touch_unsure(); return 0; }
    if (touch_recording) touch_note(object + offset); /* every caller reads this word next */
    return 1;
}
static uint32_t touch_get(uint32_t object, uint32_t offset)
{
    return touch_member(object, offset) ? MEM32(object + offset) : 0;
}
static uint32_t touch_class(uint32_t object) { return touch_get(object, 0x24); }
static char *touch_name(uint32_t index)
{
    uint32_t table = touch_get(0x119AD368u, 0), count = touch_get(0x119AD36Cu, 0);
    if (!table || table > UINT32_MAX - 4u || index >= count || index > (UINT32_MAX - table - 4u) / 4u) return NULL;
    uint32_t entry = touch_get(table + index * 4u, 0);
    if (!touch_member(entry, 0x10)) return NULL;
    /* Names used here are ASCII. Bound and guard every UTF-16 read, including NUL. */
    char name[256];
    for (unsigned i = 0; i < sizeof name; ++i) {
        uint32_t offset = 0x10 + i * 2;
        if (entry > UINT32_MAX - offset - 2 || !void_vm_readable(entry + offset, 2)) { touch_unsure(); return NULL; }
        uint16_t c = MEM16(entry + offset);
        /* Two characters are one word; the first two were read with the check above. */
        if (touch_recording && i > 1 && ((i & 1) || !c || c > 127)) touch_note(entry + offset - 2);
        if (c > 127) return NULL;
        name[i] = (char)c;
        if (!c) return strdup(name);
    }
    return NULL;
}
static char *touch_object_name(uint32_t object)
{
    return touch_member(object, 0x1C) ? touch_name(MEM32(object + 0x1C)) : NULL;
}
static char *touch_class_name(uint32_t object) { return touch_object_name(touch_class(object)); }
static int touch_is_a(uint32_t cls, const char *expected)
{
    for (unsigned depth = 0; cls && depth < 16; ++depth) {
        char *name = touch_object_name(cls);
        int match = name && !strcmp(name, expected);
        free(name);
        if (match) return 1;
        uint32_t next = touch_get(cls, 0x38);
        if (next == cls) break;
        cls = next;
    }
    return 0;
}
static uint32_t touch_typed_field(uint32_t cls, const char *expected, const char *expected_type)
{
    for (unsigned depth = 0; cls && depth < 16; ++depth) {
        uint32_t field = touch_get(cls, 0x54);
        for (unsigned i = 0; field && i < 4096; ++i) {
            char *name = touch_object_name(field), *type = touch_class_name(field);
            int match = name && type && !strcmp(name, expected) && !strcmp(type, expected_type);
            free(name); free(type);
            /* Owner and scalar dimension protect writes from malformed metadata. */
            if (match && touch_get(field, 0x18) == cls &&
                (!strcmp(expected_type, "Function") || touch_get(field, 0x44) == 1)) return field;
            uint32_t next = touch_get(field, 0x3C);
            if (next == field) break;
            field = next;
        }
        uint32_t next = touch_get(cls, 0x38);
        if (next == cls) break;
        cls = next;
    }
    return 0;
}
typedef struct { uint32_t cls, field; const char *name, *type; } touch_field_cache;
static uint32_t touch_field(uint32_t cls, const char *name, const char *type)
{
    static touch_field_cache cache[128];
    static unsigned used;
    if (!cls) return 0;
    for (unsigned i = 0; i < used; ++i)
        if (cache[i].cls == cls && !strcmp(cache[i].name, name) && !strcmp(cache[i].type, type))
            return cache[i].field;
    uint32_t field = touch_typed_field(cls, name, type);
    if (field && used < sizeof cache / sizeof *cache) {
        cache[used++] = (touch_field_cache){cls, field, name, type};
        char *owner = touch_object_name(cls);
        void_log("[touch-prop] %s.%s %s offset=0x%X mask=0x%X%s", owner ? owner : "?", name,
            type, touch_get(field, 0x6C), !strcmp(type, "BoolProperty") ? touch_get(field, 0x94) : 0,
            field ? "" : " unresolved");
        free(owner);
    }
    return field;
}
static uint32_t touch_typed_property(uint32_t cls, const char *name, const char *type)
{
    uint32_t offset = touch_get(touch_field(cls, name, type), 0x6C);
    return offset >= 0x28 && offset <= 65532 && !(offset & 3) ? offset : 0;
}
static uint32_t touch_property(uint32_t cls, const char *name)
{
    return touch_typed_property(cls, name, "ObjectProperty");
}
static uint32_t touch_object_property(uint32_t object, const char *name)
{
    uint32_t offset = touch_property(touch_class(object), name);
    return offset ? touch_get(object, offset) : 0;
}
uint32_t void_bioshock_find_function(uint32_t object, const char *name)
{
    return void_machine_is_owned() ? touch_typed_field(touch_class(object), name, "Function") : 0;
}
char *void_bioshock_touch_object_name(uint32_t object)
{
    return void_machine_is_owned() ? touch_object_name(object) : NULL;
}
char *void_bioshock_touch_class_name(uint32_t object)
{
    return void_machine_is_owned() ? touch_class_name(object) : NULL;
}
uint32_t void_bioshock_touch_property_offset(uint32_t object, const char *name, const char *type)
{
    /* Public names may be temporary strings: do not retain them in the cache. */
    return void_machine_is_owned() ? touch_get(touch_typed_field(touch_class(object), name, type), 0x6C) : 0;
}
int void_bioshock_is_a(uint32_t object, const char *name)
{
    return void_machine_is_owned() && touch_is_a(touch_class(object), name);
}

typedef struct { uint32_t engine, viewport, player, pawn; int input, use_focus; /* touch_use_needs_focus */ } touch_snapshot;
/* PreludeUIActive is the skippable Bink (Escape = CancelOrExit). Bit 12 is the
 * NullInput stack AFTER that movie and must not count as a skip window. */
static int movie_skip_active;
/* Probe flags shared with UiTouchInput: menu keys, wheel, horizontal, vertical.
 * Only contexts whose shipped bindings navigate Flash may synthesize keys. */
static int menu_input_flags;
static int touch_container_active;
static int touch_pause_context;
/* ComboLock (UiTouchInput.COMBO_LOCK 4096): the JNI arrow lookup in android_main.c
 * never reads guest memory, so the VM owner publishes the top movie's live mouse
 * fit, stage px = viewport px * scale + offset (movie +108/+10C/+110). Seqlock. */
static struct { unsigned sequence; float scale[2], offset_y; } combo_fit;
int void_bioshock_combo_fit(float scale[2], float *offset_y)
{
    for (int i = 0; i < 8; ++i) {
        unsigned seen = __atomic_load_n(&combo_fit.sequence, __ATOMIC_ACQUIRE);
        if (!seen || (seen & 1u)) continue;
        scale[0] = combo_fit.scale[0]; scale[1] = combo_fit.scale[1]; *offset_y = combo_fit.offset_y;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (seen == __atomic_load_n(&combo_fit.sequence, __ATOMIC_ACQUIRE)) return 1;
    }
    return 0;
}
static void combo_fit_publish(const float scale[2], float offset_y)
{
    unsigned seen = __atomic_load_n(&combo_fit.sequence, __ATOMIC_RELAXED);
    __atomic_store_n(&combo_fit.sequence, seen + 1, __ATOMIC_RELAXED);
    combo_fit.scale[0] = scale[0]; combo_fit.scale[1] = scale[1]; combo_fit.offset_y = offset_y;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    __atomic_store_n(&combo_fit.sequence, seen + 2, __ATOMIC_RELEASE);
}
static uint64_t menu_input_context;
int void_bioshock_menu_input_flags(void)
{
    return __atomic_load_n(&menu_input_flags, __ATOMIC_ACQUIRE);
}
uint64_t void_bioshock_menu_input_context(void)
{
    return __atomic_load_n(&menu_input_context, __ATOMIC_ACQUIRE);
}
int void_bioshock_movie_skip(void)
{
    return __atomic_load_n(&movie_skip_active, __ATOMIC_ACQUIRE);
}
/* The contexts of DefUser.ini that are played like Default: look, F=Use and mostly movement are bound. Without them
 * here the controls vanish: after a death InResurrectionStation waits for "F - open the doors", and
 * NullAllInputExceptHarvestRelease ends the harvest when the finger on Use is cancelled. The other contexts are UI. */
static int touch_context_among(const char *name, const char *const *list) /* list ends with NULL; a stick layout is a suffix */
{
    static const char *const variants[] = {"", "_Southpaw", "_TriggerSwap", "_SouthpawTriggerSwap", "_Legacy", "_SouthpawLegacy"};
    for (size_t v = 0; v < sizeof variants / sizeof *variants; ++v) {
        size_t base = strlen(name), tail = strlen(variants[v]);
        if (base <= tail || strcmp(name + base - tail, variants[v])) continue;
        base -= tail;
        for (const char *const *item = list; *item; ++item)
            if (strlen(*item) == base && !strncmp(name, *item, base)) return 1;
    }
    return 0;
}
static int touch_context_mode(const char *name)
{
    static const char *const play[] = {
        "Default", "NoJump", "ContainerUIActive", "InResurrectionStation", "NoMovement", "NoPlasmids",
        "SpecialCameraOnlyMode", "EverythingExceptWeaponAndPlasmids", "GathererChoice", "RescueVentChoice",
        "ChoiceUIActive", "TelekinesisManipulation", "LittleSisterMode", "HackPrototype",
        "NullAllInputExceptHarvestRelease", NULL,
    };
    static const char *const walk[] = {"MovementOnly", "OnlyMedHypoAndMovement", NULL};
    if (!strcmp(name, "NullInput")) return 1;
    return touch_context_among(name, walk) ? 2 : touch_context_among(name, play) ? 0 : 3;
}
/* Contexts of play where F does nothing without a prompt: DefUser_int.ini binds "F=Use" there and nothing else, and
 * ShockPlayerController.Use() returns at once while CurrentUseFocus is None. Not in the list, because F has work of its own or answers a
 * choice: ContainerUIActive (CollectAllContainerItems), HackPrototype (HackAction), NullAllInputExceptHarvestRelease and RescueVentChoice
 * (UseStopped), LittleSisterMode, GathererChoice, ChoiceUIActive, TelekinesisManipulation, InResurrectionStation ("F - open the doors"). */
static int touch_use_needs_focus(const char *name)
{
    static const char *const list[] = {"Default", "NoJump", "NoMovement", "NoPlasmids", "SpecialCameraOnlyMode",
        "EverythingExceptWeaponAndPlasmids", NULL};
    return touch_context_among(name, list);
}
/* -1 invalid, 0 normal, 1 NullInput, 2 MovementOnly, 3 another named context (UI). */
static int touch_scene_input_mode(uint32_t viewport, int *use_focus)
{
    __atomic_store_n(&movie_skip_active, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&menu_input_flags, 0, __ATOMIC_RELEASE);
    uint32_t input = touch_get(viewport, 0x7C), data = touch_get(input, 0x7C0);
    int32_t count = (int32_t)touch_get(input, 0x7C4);
    if (count < 1 || count > 4096 || !data || data > UINT32_MAX - (uint32_t)count * 8u) return -1;
    uint32_t top = data + ((uint32_t)count - 1) * 8u;
    if (!touch_member(top, 0) || !touch_member(top, 4)) return -1;
    char *name = touch_name(MEM32(top));
    if (!name) return -1;
    __atomic_store_n(&menu_input_context, (uint64_t)MEM32(top) | ((uint64_t)MEM32(top+4)<<32), __ATOMIC_RELEASE);
    int menu_flags=0;
    __atomic_store_n(&touch_pause_context, !strcmp(name,"PauseUIActive"), __ATOMIC_RELEASE);    /* also read by the UI thread */
    if (touch_pause_context) {
        extern void void_bs2_pause_trace_mark(unsigned);
        void_bs2_pause_trace_mark(12);
    }
    if (!strcmp(name,"PauseUIActive") || !strcmp(name,"CalibrationUIActive") ||
        !strcmp(name,"DLC4UIActive") || !strcmp(name,"CraftingUIActive") ||
        !strcmp(name,"InGameManualUIActive")) menu_flags=64|128|256|512;
    else if (!strcmp(name,"BathysphereUIActive")) menu_flags=64|128|512;
    else if (!strcmp(name,"PlasmidEquipUIActive") || !strcmp(name,"VendingMachineUIActive") ||
        !strcmp(name,"HackingUIActive") ||
        !strcmp(name,"ResearchUIActive") || !strcmp(name,"CharacterUIActive") ||
        !strcmp(name,"WeaponStationUIActive") ||
        !strcmp(name,"WarningUIActive")) menu_flags=64|256|512;
    /* Maps (maps_*.swf): the same menu keys plus UiTouchInput.MAP_DRAG 8192: one finger holds the
     * movie's own drag button, two fingers click its zoom button (android_main.c map_hit). */
    else if (!strcmp(name,"MapsUIActive")) menu_flags=64|256|512|8192;
    /* ComboLock: the console movie's dial arrows take mouse clicks (UiTouchInput
     * COMBO_LOCK queues one DOWN/UP per tap or swipe step). Its A/D/W/S bindings
     * never reach the movie: no MENU_KEYS/HOVER, no HORIZONTAL. */
    else if (!strcmp(name,"ComboLockUIActive")) menu_flags=512|4096;
    __atomic_store_n(&menu_input_flags, menu_flags, __ATOMIC_RELEASE);
    int mode = 3;
    if (!strcmp(name, "PreludeUIActive")) __atomic_store_n(&movie_skip_active, 1, __ATOMIC_RELEASE);
    if (!MEM32(top + 4)) {
        mode = touch_context_mode(name);
        *use_focus = touch_use_needs_focus(name);
        /* Container is a HUD overlay: MouseX/Y still drive aMouseX/Y, F
         * collects all. Flash HOME/ABS input here rotates the player. */
    }
    static int previous = -2, was_container;
    int container = !strcmp(name, "ContainerUIActive");
    touch_container_active = container;
    if (container != was_container) {
        void_log("[gen14] loot=%d route=gameplay no-flash-home", container);
        was_container = container;
    }
    static unsigned logs;
    if (mode != previous && logs++ < 64) void_log("[touch-input] %s number=%u mode=%d", name, MEM32(top + 4), mode);
    previous = mode;
    free(name);
    return mode;
}
static int touch_snapshot_full(touch_snapshot *s)
{
    memset(s, 0, sizeof *s);
    s->engine = touch_get(0x1183F600u, 0);
    uint32_t client = touch_get(s->engine, 0x44), data = touch_get(client, 0x3C);
    int32_t count = (int32_t)touch_get(client, 0x40);
    if (count < 1 || count > 64 || !(s->viewport = touch_get(data, 0))) return 0;
    s->input = touch_scene_input_mode(s->viewport, &s->use_focus);
    if (s->input < 0) return 0;
    static int tested;
    if (!tested && touch_class(s->engine)) {
        uint32_t offset = touch_property(touch_class(s->engine), "Client");
        char *name = touch_class_name(s->engine);
        void_log("[touch-selftest] GEngine class=%s Client=0x%X expected=0x44", name ? name : "?", offset);
        free(name); tested = 1;
    }
    s->player = touch_object_property(s->viewport, "Actor");
    if (!touch_is_a(touch_class(s->player), "PlayerController")) s->player = 0;
    s->pawn = touch_object_property(s->player, "Pawn");
    return 1;
}
/* touch_scene_input_mode is only called from here, so what it published (movie_skip_active, menu_input_flags, menu_input_context,
 * touch_container_active) belongs to the kept snapshot as well. */
static int touch_snapshot_read(touch_snapshot *s)
{
    static touch_memo memo;
    static touch_snapshot last;
    if (!void_machine_is_owned()) { memset(s, 0, sizeof *s); return 0; }
    ++touch_observed.calls;
    int kept = touch_unchanged(&memo);
    if (kept) {
        ++touch_observed.kept;
        if (touch_pause_context) {
            extern void void_bs2_pause_trace_mark(unsigned);
            void_bs2_pause_trace_mark(12);
        }
        *s = last;
        if (touch_observe_mode() != 2) return 1;
    }
    int skip = movie_skip_active, flags = menu_input_flags, container = touch_container_active;
    uint64_t context = menu_input_context;
    touch_record(&memo);
    int result = touch_snapshot_full(s);
    touch_record_end(&memo);
    memo.valid &= result;
    touch_observed.words = memo.count;
    if (kept) {
        if (!result || memcmp(s, &last, sizeof last)) touch_differs("snapshot", last.player, s->player);
        if (skip != movie_skip_active || flags != menu_input_flags || container != touch_container_active || context != menu_input_context)
            touch_differs("context", (uint32_t)context, (uint32_t)menu_input_context);
    }
    last = *s;
    return result;
}

int void_bioshock_tap_sample(void_tap_sample *out)
{
    memset(out, 0, sizeof *out);
    out->gain[0] = out->gain[1] = 1;
    if (!void_machine_is_owned()) return 0;
    uint32_t engine = touch_get(0x1183F600u, 0), client = touch_get(engine, 0x44);
    if (touch_is_a(touch_class(client), "WindowsClient") && touch_member(client, 0xE0)) {
        float gx = MEMF(client + 0xDC), gy = MEMF(client + 0xE0);
        if (!gx) gx = 1; if (!gy) gy = 1; /* 1093FC50 zero-gain defaults. */
        if (isfinite(gx) && isfinite(gy) && fabsf(gx) >= .001f && fabsf(gy) >= .001f &&
            fabsf(gx) <= 1024 && fabsf(gy) <= 1024) {
            out->gain[0] = gx; out->gain[1] = gy; out->gain_known = 1;
        }
    }
    uint32_t data = touch_get(client, 0x3C), count = touch_get(client, 0x40);
    if (!count || count > 64) return 0;
    uint32_t viewport = touch_get(data, 0);
    uint32_t gui = touch_object_property(viewport, "GUIController");
    if (!touch_is_a(touch_class(gui), "FlashGUIController")) return 0;
    uint32_t offset = touch_typed_property(touch_class(gui), "PlayingMovies", "ArrayProperty");
    if (!offset) return 0;
    data = touch_get(gui, offset); count = touch_get(gui, offset + 4);
    if (!count || count > 64 || !touch_member(data, (count - 1) * 4)) return 0;
    uint32_t movie = touch_get(data, (count - 1) * 4), vt = touch_get(movie, 0);
    if (touch_get(vt, 0xF8) != 0x10A1F120u || !touch_member(movie, 0x110)) return 0;
    int w = (int)touch_get(movie, 0x68), h = (int)touch_get(movie, 0x6C);
    int x = (int)touch_get(movie, 0x100), y = (int)touch_get(movie, 0x104);
    if (w < 8 || h < 8 || w > 32768 || h > 32768 || x < 0 || y < 0 || x > w || y > h) return 0;
    out->movie = movie; out->width = w; out->height = h; out->x = x; out->y = y;
    out->stage_scale[0] = MEMF(movie + 0x108); out->stage_scale[1] = MEMF(movie + 0x10C);
    out->stage_y_offset = MEMF(movie + 0x110);
    if (isfinite(out->stage_scale[0]) && isfinite(out->stage_scale[1]) && isfinite(out->stage_y_offset) &&
        out->stage_scale[0] > 0 && out->stage_scale[0] <= 64 && out->stage_scale[1] > 0 &&
        out->stage_scale[1] <= 64 && fabsf(out->stage_y_offset) <= 32768)
        combo_fit_publish(out->stage_scale, out->stage_y_offset);
    /* Notify saves the PREVIOUS point at +38/+3C before Advance. Matching
     * that point proves the requested hover survived an original UI update. */
    out->hover_ready = -1;
    uint32_t root = touch_get(movie, 0x120);
    if (touch_get(root, 0) == 0x114EC82Cu && touch_member(root, 112) &&
        isfinite(out->stage_scale[0]) && isfinite(out->stage_scale[1]) &&
        isfinite(out->stage_y_offset) && out->stage_scale[0] > 0 && out->stage_scale[0] <= 64 &&
        out->stage_scale[1] > 0 && out->stage_scale[1] <= 64 && fabsf(out->stage_y_offset) <= 32768)
        out->hover_ready = (int)touch_get(root, 56) == (int)((double)x * out->stage_scale[0]) &&
            (int)touch_get(root, 60) == (int)((double)y * out->stage_scale[1] + out->stage_y_offset);
    return 1;
}

int void_touch_ui_button_state(void)
{
    void_tap_sample tap;
    if (!void_bioshock_tap_sample(&tap)) return -1;
    uint32_t root = touch_get(tap.movie, 0x120);
    if (touch_get(root, 0) != 0x114EC82Cu || !touch_member(root, 112)) return -1;
    /* Advance/10D9AD30 stores processed LMB here, not the Notify request. */
    unsigned down = MEM8(root + 112);
    return down <= 1 ? (int)down : -1;
}
#include "touch_menu_read_bs2.h"
int void_bioshock_scripted_scene(void)
{
    touch_snapshot s;
    return touch_snapshot_read(&s) && s.input == 1;
}
static int touch_writable(uint32_t address)
{
    if (void_vm_writable(address, 4)) return 1;
    touch_unsure();
    return 0;
}
static unsigned touch_fov_writes;
static void touch_apply_fov_full(uint32_t player, int resumed)
{
    static const char *const names[6] = {"DefaultFOV", "DesiredFOV", "FovAngle",
        "DefaultForegroundFOV", "DesiredForegroundFOV", "ForegroundFovAngle"};
    uint32_t cls = touch_class(player), offsets[6];
    for (unsigned i = 0; i < 6; ++i) offsets[i] = touch_typed_property(cls, names[i], "FloatProperty");
    static unsigned logs;
    static uint32_t owner;
    static float original[2];
    if (owner != player) { owner = player; original[0] = original[1] = 0; }
    for (unsigned first = 0; first < 6; first += 3) {
        uint32_t offset = offsets[first];
        float wanted = (float)void_bioshock_fov(first != 0);
        if (!offset || !touch_member(player, offset) || !touch_writable(player + offset)) continue;
        float previous = MEMF(player + offset);
        if (!isfinite(previous) || previous < 5 || previous > 170) continue;
        unsigned group = first / 3;
        if (!original[group]) original[group] = previous;
        if (previous != wanted) {
            touch_unsure(); ++touch_fov_writes;
            MEMF(player + offset) = wanted;
            if (logs++ < 64) void_log("[touch-fov] %s +0x%X %g -> %g readback=%g", names[first], offset,
                (double)previous, (double)wanted, (double)MEMF(player + offset));
        }
        for (unsigned i = first + 1; i < first + 3; ++i) {
            offset = offsets[i];
            if (!offset || !touch_member(player, offset) || !touch_writable(player + offset) ||
                (MEMF(player + offset) != previous && !(resumed && MEMF(player + offset) == original[group])) ||
                MEMF(player + offset) == wanted) continue;
            touch_unsure(); ++touch_fov_writes;
            MEMF(player + offset) = wanted;
            if (logs++ < 64) void_log("[touch-fov] %s +0x%X readback=%g", names[i], offset, (double)MEMF(player + offset));
        }
    }
}
/* Kept is only that there was nothing to write (then there is nothing to write without "resumed" either, which only adds cases). */
static void touch_apply_fov(uint32_t player, int resumed)
{
    static touch_memo memo;
    static struct { uint32_t player; int wanted[2]; } last;
    int wanted[2] = {void_bioshock_fov(0), void_bioshock_fov(1)};
    int kept = !resumed && last.player == player && last.wanted[0] == wanted[0] && last.wanted[1] == wanted[1] && touch_unchanged(&memo);
    if (kept && touch_observe_mode() != 2) return;
    unsigned writes = touch_fov_writes;
    touch_record(&memo);
    touch_apply_fov_full(player, resumed);
    if (kept && writes != touch_fov_writes) touch_differs("fov", 0, touch_fov_writes - writes);
    touch_record_end(&memo);
    last.player = player; last.wanted[0] = wanted[0]; last.wanted[1] = wanted[1];
}
int void_touch_game_read(uint32_t out[4])
{
    if (!out) return 0;
    if (!void_machine_is_owned()) return -1;
    touch_snapshot s;
    if (!touch_snapshot_read(&s)) return 0;
    int playing = s.player && s.pawn && s.input != 3;
    static int was_cinematic;
    if (s.input == 1) was_cinematic = 1;
    if (playing && s.input == 0) { touch_apply_fov(s.player, was_cinematic); was_cinematic = 0; }
    static uint32_t previous, epoch = 1;
    static uint64_t previous_binding;
    static int previous_loot;
    uint32_t owner = s.player ? s.player : s.viewport;
    uint64_t binding = void_bioshock_menu_input_context();
    if (owner != previous || touch_container_active != previous_loot) {
        previous = owner; previous_loot = touch_container_active; ++epoch;
    }
    if (binding != previous_binding) {
        previous_binding = binding;
        void_tap_sample tap;
        int known = void_bioshock_tap_sample(&tap);
        void_log("[gen14] input mode=%d epoch=%u viewport=%08X movie=%08X point=%d,%d",
            s.input, epoch, s.viewport, known ? tap.movie : 0, known ? tap.x : -1, known ? tap.y : -1);
    }
    out[0] = playing || s.input == 1 || s.input == 2 ? 1 : 2;
    out[1] = epoch; out[2] = 0; out[3] = owner;
    return 1;
}
/* Original ShockPlayerController exec functions each take one FString.
 * Dispatch only a movement edge; no keyboard ownership or per-frame allocation. */
static int touch_move_effect(uint32_t player, int moving)
{
    /* AShockPlayerController constructors install 115009B4; slot +0C is
     * Actor::ProcessEvent 10977060, present in generated/dispatch.c. */
    uint32_t vtable = touch_get(player, 0), process_event = touch_get(vtable, 0x0C);
    const char *name = moving ? "HACK_TriggerEffectEvent" : "HACK_UnTriggerEffectEvent";
    /* Resolve callback metadata afresh on each bounded edge attempt. A loading
     * transition or transient allocation/lookup failure must remain retryable. */
    uint32_t function = touch_typed_field(touch_class(player), name, "Function");
    uint32_t parm = function ? touch_typed_field(function, "EffectEvent", "StrProperty") : 0;
    if (vtable != 0x115009B4u || process_event != 0x10977060u || !parm ||
        !touch_member(function, 0xA4) || MEM16(function + 0x9C) ||
        MEM8(function + 0xA1) != 1 || MEM16(function + 0xA2) != 12 ||
        touch_get(parm, 0x6C) != 0 || !(touch_get(parm, 0x4C) & 0x80u)) {
        static int logged;
        if (!logged) { logged = 1; void_log("[gen14] PlayerMoved not dispatched"); }
        return 0;
    }
    uint32_t params = void_galloc(36);
    if (!params) return 0;
    MEM32(params) = params + 12; MEM32(params + 4) = MEM32(params + 8) = 12;
    void_utf8_to_gw("PlayerMoved", params + 12, 12);
    uint32_t args[3] = {function, params, 0};
    (void)void_call_guest_this(process_event, player, 3, args);
    void_gfree(params);
    void_log("[gen14] PlayerMoved request=%d player=%08X", moving, player);
    return 1;
}
/* The central perf-flags whitelist lives outside this task's allowed files.
 * Accept this one diagnostic key from the same profile file as well as from
 * the process environment; do not reinterpret or modify any other flag. */
static int touch_move_trace_enabled(void)
{
    const char *env = getenv("BIOSHOCK_MOVE_TRACE");
    if (env) return !strcmp(env, "1");
    const char *dir = void_data_dir();
    if (!dir || !*dir) return 0;
    char path[1100], line[1024];
    int n = snprintf(path, sizeof path, "%s/perf-flags.env", dir);
    if (n < 0 || (size_t)n >= sizeof path) return 0;
    FILE *f = fopen(path, "r");
    int enabled = 0;
    while (f && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        const char *key = "BIOSHOCK_MOVE_TRACE=";
        size_t len = strlen(key);
        if (!strncmp(line, key, len)) enabled = !strcmp(line + len, "1");
    }
    if (f) fclose(f);
    return enabled;
}
/* Player setting "steadyLook" (bioshock_tweaks.c). Touch look and the mouse reach the game as one record per frame and axis, and
 * the script PlayerInput.SmoothMouse (MouseSmoothingMode 1) multiplies it by frame time / MouseSamplingTime while the frame is
 * shorter than two sampling times, else by 1. The sampling time adapts while playing (0.00833 at the start, 0.01475 in the
 * dump of a real session), so the same swipe turned the view x1.9 at 36 FPS, x1.4 at 48, x1.15 at 59 and x1 below 34. Mode 0
 * of the game's own switch returns the value unchanged. Only the live object is changed, never the saved configuration; the
 * BioShock port does the same (bioshock_touch.c). */
static void touch_steady_look(uint32_t input)
{
    extern int void_bs2_steady_look(void);
    static uint32_t owner_class, input_field, smooth_class, smooth_field, changed;
    static uint8_t original;
    int wanted = void_bs2_steady_look();
    if (!wanted && !changed) return;
    uint32_t viewport = touch_get(input, 0x688), player = viewport ? touch_get(viewport, 0x40) : 0;
    uint32_t cls = player ? touch_class(player) : 0;
    if (!cls) return;
    if (cls != owner_class) {
        owner_class = cls;
        input_field = touch_typed_property(cls, "PlayerInput", "ObjectProperty");
    }
    uint32_t object = input_field && touch_member(player, input_field) ? MEM32(player + input_field) : 0;
    uint32_t object_class = object ? touch_class(object) : 0;
    if (!object_class) return;
    if (object_class != smooth_class) {
        smooth_class = object_class;
        smooth_field = touch_typed_property(object_class, "MouseSmoothingMode", "ByteProperty");
    }
    if (!smooth_field || smooth_field > 65535u || !touch_member(object, smooth_field & ~3u) ||
        !void_vm_writable(object + smooth_field, 1)) return;
    unsigned mode = MEM8(object + smooth_field);
    if (wanted && mode) {
        original = (uint8_t)mode;
        MEM8(object + smooth_field) = 0;
        if (changed != object) void_log("[touch] look smoothing %u -> 0 (PlayerInput %08X)", mode, object);
        changed = object;
    } else if (!wanted) {
        if (changed == object && !mode) {
            MEM8(object + smooth_field) = original;
            void_log("[touch] look smoothing 0 -> %u (PlayerInput %08X)", original, object);
        }
        changed = 0;
    }
}
/* Read-only movement diagnostic. 1098D7B0 compares Actor+476 for Location
 * and Actor+500 for Velocity before looking up those named properties; refuse
 * to interpret metadata that disagrees with the lifted executable. */
static void touch_move_trace(const touch_snapshot *s, uint32_t input, float dt,
                             const float move[2], int delivered, uint64_t now)
{
    uint32_t cls = touch_class(s->pawn);
    uint32_t loc = touch_typed_property(cls, "Location", "StructProperty");
    uint32_t vel = touch_typed_property(cls, "Velocity", "StructProperty");
    int valid = touch_is_a(cls, "Pawn") && loc == 476 && vel == 500 &&
        touch_member(s->pawn, loc + 8) && touch_member(s->pawn, vel + 8) &&
        void_vm_readable(s->pawn + loc, 12) && void_vm_readable(s->pawn + vel, 12);
    float p[3] = {NAN, NAN, NAN}, v[3] = {NAN, NAN, NAN};
    if (valid) for (unsigned i = 0; i < 3; ++i) {
        p[i] = MEMF(s->pawn + loc + 4 * i);
        v[i] = MEMF(s->pawn + vel + 4 * i);
    }
    uint32_t ax = touch_typed_property(touch_class(s->player), "aStrafe", "FloatProperty");
    uint32_t ay = touch_typed_property(touch_class(s->player), "aBaseY", "FloatProperty");
    float x = ax && touch_member(s->player, ax) ? MEMF(s->player + ax) : NAN;
    float y = ay && touch_member(s->player, ay) ? MEMF(s->player + ay) : NAN;
    uint32_t rotation = touch_typed_property(touch_class(s->player), "Rotation", "StructProperty");
    int turned = rotation && touch_member(s->player, rotation + 4);
    void_log("[look-trace] ns=%llu pitch=%d yaw=%d", (unsigned long long)now,
        turned ? (int)MEM32(s->player + rotation) : 0, turned ? (int)MEM32(s->player + rotation + 4) : 0);
    const unsigned keys[5] = {'W', 'A', 'S', 'D', 0x10};
    unsigned guest = 0, host = 0;
    for (unsigned i = 0; i < 5; ++i) {
        if (touch_member(input, 0x698 + keys[i]) && MEM8(input + 0x698 + keys[i])) guest |= 1u << i;
        if (void_input_key_state_peek(keys[i]) < 0) host |= 1u << i;
    }
    void_log("[move-trace] ns=%llu player=%08X pawn=%08X mode=%d valid=%d locOff=%X velOff=%X "
        "pos=%g,%g,%g vel=%g,%g,%g inject=%g,%g delivered=%d axes=%g,%g dt=%g keysWASDShift=%02X host=%02X",
        (unsigned long long)now, s->player, s->pawn, s->input, valid, loc, vel,
        (double)p[0], (double)p[1], (double)p[2], (double)v[0], (double)v[1], (double)v[2],
        (double)move[0], (double)move[1], delivered, (double)x, (double)y, (double)dt, guest, host);
}
/* 10B12E30's non-reset ReadInput branch visits held keyboard aliases every
 * tick; 10B11660 executes the alias with its literal Speed=1200. With
 * SpeedBase=1, 10B11D40 adds that literal, NOT literal * DeltaTime. Inject
 * once at 10B12E94, after that loop, with the same parameters and scaling.
 * The 10940280 viewport poll occurs at a different cadence; doing this there
 * and multiplying by its dt made a full stick much smaller than W. */
void void_bs2_touch_move(uint32_t input, float dt)
{
    extern int void_input_bs2_move(float out[2], uint64_t *released);
    extern void void_bs2_aim_tick(uint32_t input) __attribute__((weak)); /* bioshock_aim_bs2.h; a test of this file alone has none */
    touch_steady_look(input);
    if (void_bs2_aim_tick) void_bs2_aim_tick(input);
    float move[2];
    touch_snapshot s;
    uint64_t released;
    int active = void_input_bs2_move(move, &released);
    /* Track axis gestures independently of callback acknowledgements. Each
     * completed dispatched gesture owes one stop, even during callback failure.
     * Observe input edges BEFORE validation; never retain a live player pointer. */
    static uint64_t last_release, retry_at, pending_stops;
    static uint32_t effect_owner; /* equality only; never dereferenced */
    static int motion, effect_started, idle;
    if (motion && (!active || released != last_release)) {
        ++pending_stops;
        motion = effect_started = 0;
        effect_owner = 0;
    }
    last_release = released;
    static int trace_enabled = -1;
    static uint64_t trace_at;
    if (trace_enabled < 0) trace_enabled = touch_move_trace_enabled();
    uint64_t now = trace_enabled ? void_monotonic_ns() : 0;
    int trace_due = trace_enabled && now >= trace_at;
    if (!active && idle && !pending_stops && !trace_due) return;
    if (!active && pending_stops && !trace_due && void_monotonic_ns() < retry_at) return;
    if (!isfinite(dt) || dt < 0 || dt > 10 || !touch_snapshot_read(&s) ||
        !s.player) return;
    int moving = active && s.pawn && (s.input == 0 || s.input == 2) && (move[0] || move[1]);
    /* Exact ownership chain used by 10B11D47..DD5; never cache live objects. */
    if (touch_get(s.viewport, 0x7C) != input || touch_get(input, 0x688) != s.viewport ||
        touch_get(s.viewport, 0x40) != s.player) return;
    /* Map the radial stick to keyboard's square axes without changing angle.
     * A full diagonal is (1,1), like W+D; preserve radial magnitude at partial
     * deflection. The original game still owns its movement normalization. */
    float radius = hypotf(move[0], move[1]);
    float largest = fmaxf(fabsf(move[0]), fabsf(move[1]));
    if (largest > 0) {
        float square = fminf(radius, 1.0f) / largest;
        move[0] *= square; move[1] *= square;
    }
    if (motion && (!moving || effect_owner != s.player)) {
        ++pending_stops;
        motion = effect_started = 0;
        effect_owner = 0;
    }
    const char *names[2] = {"aStrafe", "aBaseY"};
    uint32_t fields[2] = {0, 0};
    int axes_ready = moving;
    for (unsigned i = 0; moving && i < 2; ++i) {
        fields[i] = touch_field(touch_class(s.player), names[i], "FloatProperty");
        if (!fields[i] || !touch_member(fields[i], 0x20)) axes_ready = 0;
    }
    /* Call the existing accumulator, preserving register/FP state at the seam. */
    void_regs saved;
    void_regs_save(&saved);
#ifdef RECOMP_X87_WINDOW
    double window[RECOMP_X87_SLOTS];
    int64_t integers[RECOMP_X87_SLOTS];
    int sp = g_fp_sp;
    memcpy(window, g_st_win, sizeof window);
    memcpy(integers, g_st_i64_win, sizeof integers);
#endif
    /* Drain at most one stop per poll, in order, before any callback restart.
     * Failed attempts retry at most 10 Hz. Axis delivery never waits for these
     * optional effects; acknowledging an old stop cannot clear newer motion. */
    if (pending_stops) {
        uint64_t now = void_monotonic_ns();
        if (now >= retry_at) {
            if (touch_move_effect(s.player, 0)) {
                --pending_stops;
                retry_at = 0;
            } else retry_at = now + UINT64_C(100000000);
        }
    }
    if (axes_ready && !pending_stops && !effect_started) {
        uint64_t now = void_monotonic_ns();
        if (now >= retry_at) {
            if (touch_move_effect(s.player, 1)) {
                effect_started = 1;
                retry_at = 0;
            } else retry_at = now + UINT64_C(100000000);
        }
    }
    for (unsigned i = 0; axes_ready && i < 2; ++i) {
        float delta = move[i];
        uint32_t args[6] = {0, 0x3F800000u, 0, 1200,
            touch_get(fields[i], 0x1C), touch_get(fields[i], 0x20)};
        memcpy(&args[0], &delta, 4);
        (void)void_call_guest_this(0x10B11D40u, input, 6, args);
        motion = 1;
        effect_owner = s.player;
    }
#ifdef RECOMP_X87_WINDOW
    g_fp_sp = sp;
    memcpy(g_st_win, window, sizeof window);
    memcpy(g_st_i64_win, integers, sizeof integers);
#endif
    void_regs_load(&saved);
    idle = !active && !motion && !pending_stops;
    if (trace_due) {
        trace_at = now + UINT64_C(200000000);
        touch_move_trace(&s, input, dt, move, axes_ready, now);
    }
    static unsigned logs;
    if ((move[0] || move[1]) && logs++ < 32)
        void_log("[gen14] move axes=%g,%g dt=%g via=aStrafe,aBaseY",
            (double)move[0], (double)move[1], (double)dt);
}
/* The Java gyro's aim modes consume CONTEXT_AIMING (bit 10). Use the same
 * reflected BS2 camera fields as touch_apply_fov; no BS1 zoom offsets. */
static int touch_player_zoomed(uint32_t player)
{
    uint32_t cls = touch_class(player);
    uint32_t base = touch_typed_property(cls, "DefaultFOV", "FloatProperty");
    if (!base || !touch_member(player, base)) return 0;
    float normal = MEMF(player + base);
    if (!isfinite(normal) || normal < 5 || normal > 170) return 0;
    const char *names[] = {"DesiredFOV", "FovAngle"};
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t offset = touch_typed_property(cls, names[i], "FloatProperty");
        if (!offset || !touch_member(player, offset)) continue;
        float current = MEMF(player + offset);
        if (isfinite(current) && current >= 5 && current < normal - .5f) return 1;
    }
    return 0;
}
/* A freshly picked up audio diary: AddLogEntry sets ShockPlayer.UnplayedJournalEntryIndex exactly when the game shows
 * its "unread log" hint. Nothing ever sets the index back; PlayLogEntry names the playing one in CurrentlyPlayingLogName
 * and its kind in CurrentlyPlayingLogType, or, while the radio speaks, appends it to QueuedJournalEntries (then the key
 * has done its work too). Bit 0: new, bit 1: the game has taken it (one second each).
 * A new pawn (load, travel) only sets the baseline, also while its saved values still arrive. */
static uint32_t touch_diary_playing(uint32_t pawn)
{
    uint32_t cls = touch_class(pawn), at = touch_typed_property(cls, "CurrentlyPlayingLogName", "NameProperty");
    uint32_t kind = touch_typed_property(cls, "CurrentlyPlayingLogType", "NameProperty");
    uint32_t name = at && kind ? touch_get(pawn, at) : 0;
    char *type = name ? touch_name(touch_get(pawn, kind)) : NULL;
    int diary = type && !strcmp(type, "Log");
    free(type);
    return diary ? name : 0;
}
static int touch_diary_queued(uint32_t pawn, uint32_t index)
{
    uint32_t cls = touch_class(pawn), journal = touch_typed_property(cls, "JournalEntries", "ArrayProperty");
    uint32_t queue = touch_typed_property(cls, "QueuedJournalEntries", "ArrayProperty");
    uint32_t count = journal && queue ? touch_get(pawn, queue + 4) : 0;
    if (!count || count > 256 || index >= touch_get(pawn, journal + 4)) return 0;
    uint32_t wanted = touch_get(touch_get(pawn, journal) + 8u * index, 0), data = touch_get(pawn, queue);
    for (uint32_t i = 0; wanted && i < count; ++i) if (touch_get(data + 8u * i, 0) == wanted) return 1;
    return 0;
}
static int touch_diary_new(uint32_t pawn)
{
    static uint32_t known, last, before; /* before: the diary that spoke at the pickup */
    static int waiting;
    static uint64_t known_at, signal_at, played_at;
    if (!pawn) return 0;
    uint32_t field = touch_field(touch_class(pawn), "UnplayedJournalEntryIndex", "IntProperty");
    uint32_t offset = touch_get(field, 0x6C);
    if (offset < 0x28 || (offset & 3) || !touch_member(pawn, offset)) return 0;
    uint64_t now = void_monotonic_ns();
    uint32_t index = MEM32(pawn + offset);
    if (pawn != known) { known = pawn; known_at = now; signal_at = played_at = 0; last = index; waiting = 0; }
    if (index != last) {
        waiting = 0;
        if ((int32_t)index >= 0 && now - known_at > UINT64_C(4000000000)) {
            signal_at = now; played_at = 0; waiting = 1;
            before = touch_diary_playing(pawn);
            void_log("[touch-diary] new diary %d -> %d", (int)last, (int)index);
        }
        last = index;
    } else if (waiting) {
        uint32_t playing = touch_diary_playing(pawn);
        if (!playing) before = 0;
        int plays = playing && playing != before;
        if (plays || touch_diary_queued(pawn, index)) {
            waiting = 0; played_at = now; signal_at = 0;
            void_log("[touch-diary] diary %d %s", (int)index, plays ? "is played" : "waits for the radio");
        }
    }
    return (signal_at && now - signal_at < UINT64_C(1000000000) ? 1 : 0) |
           (played_at && now - played_at < UINT64_C(1000000000) ? 2 : 0);
}
/* What the player carries, for the touch buttons, their wheels and hints: "Drill,RivetGun*|ElectroBolt*" (weapon
 * classes in the order of the keys 1-8, plasmid classes in the order of F1-F8, * = in hand). Empty without a player.
 * Read by the VM owner five times a second; Java takes copies. */
static pthread_mutex_t loadout_lock = PTHREAD_MUTEX_INITIALIZER;
static char loadout_text[640];
static void touch_loadout_update(uint32_t pawn)
{
    static uint64_t next;
    uint64_t now = void_monotonic_ns();
    if (now < next) return;
    next = now + UINT64_C(200000000);
    char text[sizeof loadout_text];
    size_t n = 0;
    uint32_t cls = touch_class(pawn);
    uint32_t held = cls ? touch_object_property(pawn, "PendingHoldable") : 0;
    if (cls && !touch_class(held)) held = touch_object_property(pawn, "ActiveHoldable");
    uint32_t offset = cls ? touch_typed_property(cls, "ActiveAbility", "ClassProperty") : 0;
    uint32_t ability = offset ? touch_get(pawn, offset) : 0;
    for (int kind = 0; cls && kind < 2; ++kind) {
        offset = touch_typed_property(cls, kind ? "AvailableAbilities" : "Holdables", "ArrayProperty");
        if (!offset) { n = 0; break; }
        uint32_t data = touch_get(pawn, offset), count = touch_get(pawn, offset + 4);
        if (count > 16) count = 0;
        if (kind) text[n++] = '|';
        for (uint32_t i = 0, shown = 0; i < count && n < sizeof text - 72; ++i) {
            uint32_t entry = touch_get(data, i * 4);
            char *name = kind ? touch_object_name(entry) : touch_class_name(entry);
            if (shown++) text[n++] = ',';
            for (const char *c = name && *name ? name : "None"; *c && n < sizeof text - 8; ++c)
                if ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '_') text[n++] = *c;
            if (entry && entry == (kind ? ability : held)) text[n++] = '*';
            free(name);
        }
    }
    text[n] = 0;
    pthread_mutex_lock(&loadout_lock);
    int changed = strcmp(loadout_text, text) != 0;
    if (changed) memcpy(loadout_text, text, n + 1);
    pthread_mutex_unlock(&loadout_lock);
    static unsigned logs;
    if (changed && logs++ < 40) void_log("[touch-loadout] %s", text);
}
void void_touch_loadout(char *out, size_t size)
{
    pthread_mutex_lock(&loadout_lock);
    snprintf(out, size, "%s", loadout_text);
    pthread_mutex_unlock(&loadout_lock);
}
/* ShockGame's TK shield is a modifier of AltFire while holding an object.
 * Follow GetHands().GetCurrentAbility() to the live instance. ActiveAbility
 * is only a class and does not tell us whether the grab has succeeded.
 * Read the containing word so a state transition invalidates the touch memo. */
static int touch_can_shield(uint32_t pawn)
{
    uint32_t hands = touch_object_property(pawn, "Hands");
    uint32_t left = touch_object_property(hands, "LeftHand");
    uint32_t ability = touch_object_property(left, "CurrentAbility");
    uint32_t cls = touch_class(ability);
    if (!touch_is_a(cls, "TelekinesisAbility")) return 0;
    uint32_t state = touch_field(cls, "State", "ByteProperty");
    uint32_t offset = touch_get(state, 0x6C);
    if (offset < 0x28 || offset > 65535) return 0;
    uint32_t word = touch_get(ability, offset & ~3u);
    return ((word >> (8u * (offset & 3u))) & 255u) == 2; /* ETelekinesisState.kHOLDING */
}
static void touch_details_full(touch_snapshot s, uint32_t out[2])
{
    if (s.input == 1) out[1] |= 1u << 12;
    if (s.input == 2) out[1] |= 1u << 14;
    if (s.player && s.pawn) {
        if (s.input == 0 && touch_player_zoomed(s.player)) out[1] |= 1u << 10;
        if (s.input == 0 && touch_can_shield(s.pawn)) out[1] |= 1u << 19;
        uint32_t cls = touch_class(s.pawn), offset = touch_typed_property(cls, "Health", "FloatProperty");
        if (offset && touch_member(s.pawn, offset) && isfinite(MEMF(s.pawn + offset))) {
            out[0] |= 1u << 20;
            if (MEMF(s.pawn + offset) > 0) out[1] |= 1u << 13;
        }
        uint32_t use = touch_object_property(s.player, "CurrentUseFocus");
        uint32_t hack = touch_object_property(s.player, "CurrentHackFocus");
        if (touch_class(use)) out[1] |= 1u << 4;
        if (touch_class(hack)) out[1] |= 1u << 5;
        /* Bit 9: without the bits 4 and 5 there is no prompt, F would do nothing (TouchVisibility.VALID). Unknown stays 0. */
        cls = touch_class(s.player);
        if (s.input == 0 && s.use_focus && touch_property(cls, "CurrentUseFocus") && touch_property(cls, "CurrentHackFocus")) out[1] |= 1u << 9;
        uint32_t held = touch_object_property(s.pawn, "ActiveHoldable");
        uint32_t held_cls = touch_class(held);
        if (held_cls) {
            out[0] |= 1u << 16;
            if (touch_is_a(held_cls, "PlayerWeapon")) out[0] |= 1u << 17;
            uint32_t field = touch_field(held_cls, "CanBeZoomed", "BoolProperty");
            offset = touch_get(field, 0x6C);
            uint32_t mask = touch_get(field, 0x94);
            if (offset >= 0x28 && !(offset & 3) && mask && !(mask & (mask - 1)) &&
                touch_member(held, offset) && (MEM32(held + offset) & mask)) out[1] |= 1u << 11;
        }
    }
    if (s.input == 1 || s.input == 2) out[1] &= ~0x1F0u;
    int diary = touch_diary_new(s.pawn);
    if (diary & 1) out[1] |= 1u << 16;
    if (diary & 2) out[1] |= 1u << 18;
    static uint32_t hands = UINT32_MAX, context = UINT32_MAX;
    static unsigned logs;
    if ((hands != out[0] || context != out[1]) && logs++ < 128)
        void_log("[touch-ctx] hands=0x%X ctx=0x%X player=%08X pawn=%08X", out[0], out[1], s.player, s.pawn);
    hands = out[0]; context = out[1];
}
int void_touch_game_details(uint32_t out[2])
{
    static touch_memo memo;
    static touch_snapshot last;
    static uint32_t result[2];
    if (!out) return 0;
    out[0] = out[1] = 0;
    touch_snapshot s;
    if (!touch_snapshot_read(&s)) return 0;
    touch_loadout_update(s.player && s.pawn ? s.pawn : 0); /* has its own clock */
    int kept = !memcmp(&last, &s, sizeof s) && touch_unchanged(&memo);
    if (!kept || touch_observe_mode() == 2) {
        touch_record(&memo);
        touch_details_full(s, out);
        touch_record_end(&memo);
        if (out[1] & (1u << 16 | 1u << 18)) memo.valid = 0; /* the diary signal ends by the clock */
        if (kept && (out[0] != result[0] || out[1] != result[1])) touch_differs("details", result[0] ^ result[1], out[0] ^ out[1]);
        last = s; result[0] = out[0]; result[1] = out[1];
        ++touch_observed.read;
        touch_observed.read -= (unsigned)kept;
    } else { out[0] = result[0]; out[1] = result[1]; }
    static unsigned count, next = 1000;
    if (touch_observe_mode() && ++count == next) {
        next = next < 100000 ? next * 10 : next + 100000;
        void_log("[touch-observe] mode=%d snapshots %u kept %u; details %u read again %u; words %u + %u; different %u", touch_observe_mode(),
            touch_observed.calls, touch_observed.kept, count, touch_observed.read, touch_observed.words, memo.count, touch_observed.different);
    }
    return 1;
}
#include "bioshock_cheats_bs2.h"
#include "bioshock_obj_cost_bs2.h"
