/* The kept observation of the touch layer (BIOSHOCK_TOUCH_OBSERVE, android/host/bioshock_touch_bs2.h) in a made-up guest: names, classes with
 * fields, viewport, input stack, two players, pawns, weapons. A random sequence of guest changes and calls writes everything a caller can see to a
 * file; the runner (test_bs2_touch_observe.py) compares the files of the original reading and of modes 1 and 2.
 * Pages that the guest gave back are really gone here: a read without a check ends the program. */
#include <windows.h>
#undef GPTR
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
static uint8_t *guest;
#define GPTR(a) ((void *)(guest + (uint32_t)(a)))
#define MEM8(a) (*(uint8_t *)GPTR(a))
#define MEM16(a) (*(uint16_t *)GPTR(a))
#define MEM32(a) (*(uint32_t *)GPTR(a))
#define MEMF(a) (*(float *)GPTR(a))
static uint8_t page_of[1 << 20];     /* 0 none, 1 read, 2 read and write */
static uint64_t now_ns = 5000000000ull;
static int marks, fov[2] = {75, 60}, quiet;
static FILE *trace;
static int range(uint32_t at, uint32_t size, int least)
{
    uint64_t end = (uint64_t)at + size;
    if (end > 0xFFFF0000u) return 0;
    for (uint32_t p = at >> 12; p <= (uint32_t)((end - 1) >> 12); ++p) if (page_of[p] < least) return 0;
    return 1;
}
int void_vm_readable(uint32_t at, uint32_t size) { return range(at, size, 1); }
int void_vm_writable(uint32_t at, uint32_t size) { return range(at, size, 2); }
int void_machine_is_owned(void) { return 1; }
int void_bioshock_fov(int foreground) { return fov[foreground]; }
uint64_t void_monotonic_ns(void) { return now_ns; }
void void_bs2_pause_trace_mark(unsigned event) { marks |= 1 << event; }
static char last_different[300], last_state[300];
void void_log(const char *f, ...)
{
    char text[1200];
    va_list a; va_start(a, f); vsnprintf(text, sizeof text, f, a); va_end(a);
    if (!strncmp(text, "[touch-observe]", 15)) { if (strstr(text, "DIFFERENT")) snprintf(last_different, sizeof last_different, "%s", text); else snprintf(last_state, sizeof last_state, "%s", text); return; }
    if (!quiet) fprintf(trace, "log %s\n", text);
}
uint32_t void_galloc(uint32_t size) { return 0; }
void void_gfree(uint32_t at) { }
int void_utf8_to_gw(const char *s, uint32_t at, int size) { return 0; }
uint32_t void_call_guest_this(uint32_t va, uint32_t self, int n, const uint32_t *args) { return 0; }
const char *void_data_dir(void) { return NULL; }
int void_bs2_steady_look(void) { return 0; }
typedef struct { int none; } void_regs;
void void_regs_save(void_regs *r) { }
void void_regs_load(const void_regs *r) { }
int void_input_bs2_move(float out[2], uint64_t *released) { return 0; }
int void_input_key_state_peek(int vk) { return 0; }
int void_port_menu_layout;
#include "bioshock_touch_bs2.h"

static uint64_t seed_state;
static uint32_t rnd(uint32_t n) { seed_state ^= seed_state << 13; seed_state ^= seed_state >> 7; seed_state ^= seed_state << 17; return (uint32_t)(seed_state >> 32) % n; }

/* ---- the guest */
#define HEAP 0x20000000u
static uint32_t heap = HEAP;
static void commit(uint32_t at, uint32_t size)
{
    VirtualAlloc(GPTR(at & ~4095u), (at & 4095u) + size, MEM_COMMIT, PAGE_READWRITE);
    for (uint32_t p = at >> 12; p <= (at + size - 1) >> 12; ++p) page_of[p] = 2;
}
static uint32_t make(uint32_t size, int apart)
{
    if (apart) heap = (heap + 4095u) & ~4095u;
    uint32_t at = heap;
    heap += (size + 15u) & ~15u;
    if (apart) heap = (heap + 4095u) & ~4095u;
    commit(at, size);
    return at;
}
#define NAMES 400
static uint32_t names, name_count;
static uint32_t name_entry(const char *text)
{
    uint32_t size = 0x10 + 2 * (uint32_t)strlen(text) + 2, at;
    if (!rnd(6) || strstr(text, "Player")) heap = ((heap + 4095u) & ~4095u) + 4096u - 0x10 - 2 * rnd((uint32_t)strlen(text) + 1);  /* the text crosses a page */
    at = make(size, 0);
    for (uint32_t i = 0; i <= strlen(text); ++i) MEM16(at + 0x10 + 2 * i) = (uint8_t)text[i];
    if (strstr(text, "Player")) heap = (heap + 4095u) & ~4095u;    /* and has its last page for itself */
    return at;
}
static uint32_t name(const char *text)
{
    static const char *known[NAMES];            /* the guest's own texts change and their pages go away */
    for (uint32_t i = 0; i < name_count; ++i) if (!strcmp(known[i], text)) return i;
    known[name_count] = text;
    MEM32(names + 4 * name_count) = name_entry(text);
    MEM32(0x119AD36Cu) = name_count + 1;
    return name_count++;
}
static uint32_t class_class;
static uint32_t object(uint32_t cls, const char *text, uint32_t size, int apart)
{
    uint32_t at = make(size, apart);
    MEM32(at + 0x1C) = name(text); MEM32(at + 0x24) = cls;
    return at;
}
static uint32_t type_class(const char *type)
{
    static struct { const char *type; uint32_t cls; } known[16];
    unsigned i = 0;
    for (; known[i].type; ++i) if (!strcmp(known[i].type, type)) return known[i].cls;
    known[i].type = type;
    return known[i].cls = object(class_class, type, 0xC0, 0);
}
static uint32_t new_class(const char *text, uint32_t super, int apart)
{
    uint32_t at = object(class_class, text, 0xC0, apart);
    MEM32(at + 0x38) = super;
    return at;
}
static uint32_t add_field(uint32_t cls, const char *text, const char *type, uint32_t offset, uint32_t mask)
{
    uint32_t at = object(type_class(type), text, 0xA0, 0);
    MEM32(at + 0x18) = cls; MEM32(at + 0x44) = 1; MEM32(at + 0x6C) = offset; MEM32(at + 0x94) = mask;
    MEM32(at + 0x3C) = MEM32(cls + 0x54); MEM32(cls + 0x54) = at;
    return at;
}
enum { USE = 0x100, HACK = 0x104, PAWN = 0x108, FOV = 0x110, HEALTH = 0x200, HELD = 0x204, PENDING = 0x208, ABILITY = 0x20C, HOLDABLES = 0x210, ABILITIES = 0x21C,
       DIARY = 0x228, JOURNAL = 0x22C, QUEUE = 0x238, KIND = 0x244, PLAYING = 0x24C, ZOOM = 0x140, ACTOR = 0x90, GUI = 0x94, MOVIES = 0x60 };
static uint32_t engine, client, views, view[2], input[2], stacks[2], gui, movies, movie, movie_vt, player[3], pawn[2], held[4], spare[2];
static uint32_t cls_player, cls_player2, cls_other, cls_pawn, cls_weapon, cls_tool, cls_bare, field_health, field_zoom, field_use;
static const char *const contexts[] = {
    "Default", "Default", "Default", "Default", "Default", "Default", "Default", "Default", "NullInput", "NullInput", "MovementOnly", "OnlyMedHypoAndMovement_Southpaw", "ContainerUIActive", "PauseUIActive", "PauseUIActive",
    "PreludeUIActive", "PreludeUIActive", "MapsUIActive", "ComboLockUIActive", "BathysphereUIActive", "PlasmidEquipUIActive", "InResurrectionStation", "NoJump_Legacy", "LoadingUIActive",
    "Default_SouthpawLegacy", "GathererChoice", "", "X", "NoMovement_TriggerSwap", "Defaulu", "PauseUIActivf" };
#define CONTEXTS (sizeof contexts / sizeof *contexts)
static void world(void)
{
    guest = VirtualAlloc(NULL, (size_t)1 << 32, MEM_RESERVE, PAGE_NOACCESS);
    if (!guest) { fprintf(stderr, "no address space\n"); exit(3); }
    commit(0x1183F600u, 4); commit(0x119AD368u, 8);
    names = make(4 * NAMES, 1); MEM32(0x119AD368u) = names;
    class_class = make(0xC0, 0); MEM32(class_class + 0x1C) = name("Class"); MEM32(class_class + 0x24) = class_class;
    uint32_t root = new_class("Object", 0, 0), actor = new_class("Actor", root, 0), controller = new_class("Controller", actor, 0);
    uint32_t pc = new_class("PlayerController", controller, 1);
    cls_player = new_class("ShockPlayerController", pc, 0); cls_player2 = new_class("ShockPlayerControllerDLC", cls_player, 1); cls_other = new_class("ShockAIController", controller, 0);
    static const char *const fovs[6] = {"DefaultFOV", "DesiredFOV", "FovAngle", "DefaultForegroundFOV", "DesiredForegroundFOV", "ForegroundFovAngle"};
    for (uint32_t i = 0; i < 6; ++i) add_field(pc, fovs[i], "FloatProperty", FOV + 4 * i, 0);
    add_field(controller, "Pawn", "ObjectProperty", PAWN, 0);
    field_use = add_field(cls_player, "CurrentUseFocus", "ObjectProperty", USE, 0);
    add_field(cls_player, "CurrentHackFocus", "ObjectProperty", HACK, 0);
    uint32_t base = new_class("Pawn", actor, 0);
    cls_pawn = new_class("ShockPlayer", new_class("ShockPawn", base, 0), 0);
    field_health = add_field(base, "Health", "FloatProperty", HEALTH, 0);
    add_field(cls_pawn, "ActiveHoldable", "ObjectProperty", HELD, 0); add_field(cls_pawn, "PendingHoldable", "ObjectProperty", PENDING, 0);
    add_field(cls_pawn, "ActiveAbility", "ClassProperty", ABILITY, 0); add_field(cls_pawn, "Holdables", "ArrayProperty", HOLDABLES, 0);
    add_field(cls_pawn, "AvailableAbilities", "ArrayProperty", ABILITIES, 0); add_field(cls_pawn, "UnplayedJournalEntryIndex", "IntProperty", DIARY, 0);
    add_field(cls_pawn, "JournalEntries", "ArrayProperty", JOURNAL, 0); add_field(cls_pawn, "QueuedJournalEntries", "ArrayProperty", QUEUE, 0);
    add_field(cls_pawn, "CurrentlyPlayingLogType", "NameProperty", KIND, 0); add_field(cls_pawn, "CurrentlyPlayingLogName", "NameProperty", PLAYING, 0);
    uint32_t holdable = new_class("Holdable", actor, 0), weapon = new_class("PlayerWeapon", holdable, 0);
    field_zoom = add_field(weapon, "CanBeZoomed", "BoolProperty", ZOOM, 4);
    add_field(holdable, "Slot", "IntProperty", 0x150, 0);
    cls_weapon = new_class("RivetGun", weapon, 0); cls_tool = new_class("Drill", weapon, 1); cls_bare = new_class("ElectroBolt", holdable, 0);
    uint32_t vc = new_class("WindowsViewport", new_class("Viewport", root, 0), 0);
    add_field(vc, "Actor", "ObjectProperty", ACTOR, 0); add_field(vc, "GUIController", "ObjectProperty", GUI, 0);
    uint32_t gc = new_class("FlashGUIController", root, 0);
    add_field(gc, "PlayingMovies", "ArrayProperty", MOVIES, 0);
    engine = object(new_class("ShockGameEngine", root, 0), "Engine0", 0x100, 1);
    client = object(new_class("WindowsClient", root, 0), "Client0", 0x100, 1);
    MEM32(0x1183F600u) = engine; MEM32(engine + 0x44) = client;
    views = make(16, 0); MEM32(client + 0x3C) = views; MEM32(client + 0x40) = 1;
    for (int i = 0; i < 2; ++i) {
        view[i] = object(vc, "View", 0x100, 1); input[i] = make(0x7D0, 1); stacks[i] = make(64 * 8, 1);
        MEM32(view[i] + 0x7C) = input[i]; MEM32(input[i] + 0x7C0) = stacks[i]; MEM32(input[i] + 0x7C4) = 1;
        MEM32(stacks[i]) = name("Default");
    }
    MEM32(views) = view[0];
    gui = object(gc, "Gui0", 0x80, 0); movies = make(16, 0); movie = make(0x130, 1); movie_vt = make(0x100, 0);
    MEM32(view[0] + GUI) = gui; MEM32(gui + MOVIES) = movies; MEM32(gui + MOVIES + 4) = 1; MEM32(movies) = movie; MEM32(movie) = movie_vt;
    MEM32(movie_vt + 0xF8) = 0x10A1F120u; MEM32(movie + 0x68) = 1280; MEM32(movie + 0x6C) = 720; MEM32(movie + 0x100) = 5; MEM32(movie + 0x104) = 7;
    MEMF(movie + 0x108) = MEMF(movie + 0x10C) = 1;
    for (int i = 0; i < 3; ++i) {
        player[i] = object(i == 2 ? cls_other : i ? cls_player2 : cls_player, "Player", 0x140, 1);
        for (int k = 0; k < 6; ++k) MEMF(player[i] + FOV + 4 * k) = k < 3 ? 75 : 60;
    }
    for (int i = 0; i < 4; ++i) held[i] = object(i == 3 ? cls_bare : i == 2 ? cls_tool : cls_weapon, "Held", 0x160, i & 1);
    for (int i = 0; i < 2; ++i) {
        pawn[i] = object(cls_pawn, "Pawn", 0x260, 1); spare[i] = make(64, 0);
        MEMF(pawn[i] + HEALTH) = 100; MEM32(pawn[i] + HELD) = held[i]; MEM32(pawn[i] + DIARY) = 0xFFFFFFFFu;
        uint32_t list = make(32, 0), able = make(32, 0);
        for (int k = 0; k < 3; ++k) { MEM32(list + 4 * k) = held[k]; MEM32(able + 4 * k) = k ? cls_bare : cls_tool; }
        MEM32(pawn[i] + HOLDABLES) = list; MEM32(pawn[i] + HOLDABLES + 4) = 3; MEM32(pawn[i] + ABILITIES) = able; MEM32(pawn[i] + ABILITIES + 4) = 2;
        uint32_t journal = make(32, 0), queue = make(32, 0);
        MEM32(journal) = MEM32(queue + 8) = cls_bare; MEM32(journal + 8) = MEM32(queue) = cls_tool;
        MEM32(pawn[i] + JOURNAL) = journal; MEM32(pawn[i] + JOURNAL + 4) = 2; MEM32(pawn[i] + QUEUE) = queue; MEM32(pawn[i] + KIND) = name("Radio");
    }
    MEM32(view[0] + ACTOR) = MEM32(view[1] + ACTOR) = player[0]; MEM32(player[0] + PAWN) = pawn[0]; MEM32(player[1] + PAWN) = pawn[1];
    for (unsigned i = 0; i < CONTEXTS; ++i) name(contexts[i]);
    name("Log"); name("Radio"); name("DiaryA"); name("DiaryB");
    heap = (heap + 4095u) & ~4095u;
}

/* ---- changes of the guest; few values each, so that most of them come back to an earlier one */
static struct { uint32_t page; uint8_t bytes[4096]; } gone[3];
static void give_page(int i)
{
    VirtualAlloc(GPTR(gone[i].page << 12), 4096, MEM_COMMIT, PAGE_READWRITE);
    memcpy(GPTR(gone[i].page << 12), gone[i].bytes, 4096);
    page_of[gone[i].page] = 2; gone[i].page = 0;
}
static uint32_t undo_at, undo_value;
static void set(uint32_t at, uint32_t value)
{
    if (!range(at, 4, 2)) return;
    undo_at = at; undo_value = MEM32(at);
    MEM32(at) = value;
}
static void setf(uint32_t at, float value) { uint32_t v; memcpy(&v, &value, 4); set(at, v); }
static uint32_t live_player(void) { uint32_t p = MEM32(view[0] + ACTOR); return p == player[1] ? p : player[0]; }
static uint32_t some_name(void)        /* half of the time one that decides something */
{
    static const char *const vital[] = {"PlayerController", "PlayerWeapon", "ShockPlayerController", "RivetGun", "Default", "PauseUIActive", "Pawn", "FloatProperty"};
    return MEM32(names + 4 * (rnd(2) ? name(vital[rnd(8)]) : rnd(name_count)));
}
static void change(void)
{
    static const float fovs[] = {75, 75, 60, 90, 100, 40, 3, 200, NAN}, health[] = {100, 100, 50, 0, -1, NAN, INFINITY};
    static const int wanted[] = {75, 75, 90, 60, 100};
    const uint32_t v = page_of[views >> 12] ? MEM32(views) == view[1] : 0, p = page_of[view[0] >> 12] ? live_player() : player[0], w = pawn[rnd(2)], h = held[rnd(4)];
    static const uint8_t play[] = {0, 5, 8, 9, 10, 11, 12, 14, 15, 16, 17, 19, 19, 20, 21, 22, 32, 32, 32, 33, 33, 33, 33};      /* what happens in a game */
    switch (rnd(5) ? play[rnd(sizeof play)] : rnd(34)) {
    case 0: case 1: case 2: {                                      /* push or replace the input context */
        uint32_t n = range(input[v], 0x7D0, 1) ? MEM32(input[v] + 0x7C4) : 1, top = rnd(3) ? rnd(6) + 1 : n % 60;
        if (range(stacks[v], 512, 2) && top) { MEM32(stacks[v] + 8 * (top - 1)) = name(contexts[rnd(CONTEXTS)]); MEM32(stacks[v] + 8 * (top - 1) + 4) = rnd(8) ? 0 : rnd(3); }
        set(input[v] + 0x7C4, top); break; }
    case 3: case 4: set(input[v] + 0x7C4, rnd(20) ? rnd(6) + 1 : rnd(2) ? 0 : 5000); break;    /* pop */
    case 5: set(stacks[v] + 8 * rnd(6) + 4 * rnd(2), rnd(3) ? name(contexts[rnd(CONTEXTS)]) : rnd(2) ? 0 : 1u << 30); break;
    case 6: set(view[rnd(2)] + ACTOR, rnd(6) ? player[rnd(3)] : 0); break;
    case 7: set(player[rnd(3)] + PAWN, rnd(4) ? pawn[rnd(2)] : 0); break;
    case 8: case 9: case 10: setf(p + FOV + 4 * rnd(6), fovs[rnd(9)]); break;
    case 11: fov[0] = wanted[rnd(5)]; fov[1] = wanted[rnd(5)]; break;
    case 12: case 13: setf(w + HEALTH, health[rnd(7)]); break;
    case 14: set(p + USE, rnd(3) ? h : 0); break;
    case 15: set(p + HACK, rnd(3) ? h : 0); break;
    case 16: set(w + HELD, rnd(5) ? h : 0); break;
    case 17: set(h + ZOOM, rnd(8)); break;
    case 18: set(h + 0x24, (uint32_t[]){cls_weapon, cls_tool, cls_bare, 0, cls_weapon}[rnd(5)]); break;
    case 19: set(w + DIARY, rnd(3) - 1); break;
    case 20: set(w + (rnd(2) ? PENDING : ABILITY), rnd(2) ? cls_bare : h); break;
    case 21: set(w + (rnd(2) ? HOLDABLES : ABILITIES) + 4, rnd(5)); break;
    case 22: {                                                      /* another text, or one letter, in a name entry */
        uint32_t e = some_name(), length = 0;
        if (!range(e, 0x10, 2)) break;
        while (length < 60 && range(e + 0x10 + 2 * length, 2, 2) && MEM16(e + 0x10 + 2 * length)) ++length;
        if (!length || length == 60 || !range(e + 0x10, 2 * length + 4, 2)) break;
        uint32_t at = e + 0x10 + 2 * rnd(length + 1);
        undo_at = at & ~3u; undo_value = MEM32(undo_at);
        MEM16(at) = (uint16_t)(rnd(4) ? 'a' + rnd(26) : rnd(2) ? 300 : 0); break; }
    case 23: set(names + 4 * rnd(name_count), MEM32(names + 4 * rnd(name_count))); break;
    case 24: set((uint32_t[]){cls_player, cls_player2, cls_weapon, cls_tool, cls_pawn}[rnd(5)] + 0x38, rnd(3) ? cls_other : 0); break;
    case 25: set((uint32_t[]){field_health, field_zoom, field_use}[rnd(3)] + 0x6C, (uint32_t[]){HEALTH, ZOOM, USE, 0x22, 0x10, HELD}[rnd(6)]); break;
    case 26: set(field_zoom + 0x94, (uint32_t[]){4, 1, 6, 0, 2}[rnd(5)]); break;
    case 27: set(views, view[rnd(2)]); break;
    case 28: set(client + (rnd(2) ? 0x3C : 0x40), rnd(3) ? 0 : 1); break;
    case 29: case 30: {                                             /* a page goes away for a while, or is read only */
        int i = (int)rnd(3);
        if (gone[i].page) { give_page(i); break; }
        uint32_t at = (uint32_t[]){p, w, h, view[v], input[v], stacks[v], cls_player2, cls_tool, client, engine, some_name() + 0x10, some_name() + 0x30}[rnd(12)] >> 12;
        if (page_of[at] != 2) break;
        if (rnd(4) == 0) { page_of[at] = 1; gone[i].page = at; memcpy(gone[i].bytes, GPTR(at << 12), 4096); break; }
        gone[i].page = at; memcpy(gone[i].bytes, GPTR(at << 12), 4096);
        VirtualFree(GPTR(at << 12), 4096, MEM_DECOMMIT); page_of[at] = 0; break; }
    case 31: set(p + 0x24, (uint32_t[]){cls_player, cls_player2, cls_other, 0}[rnd(4)]); break;
    case 32: {                                                      /* a diary or the radio speaks, ends, or something waits for the radio */
        int what = rnd(4);
        if (what == 3) { set(w + QUEUE + 4, rnd(3)); break; }
        if (what) set(w + KIND, name(what == 1 ? "Log" : "Radio"));
        set(w + PLAYING, rnd(3) ? name(rnd(2) ? "DiaryA" : "DiaryB") : 0); break; }
    default: if (undo_at && range(undo_at, 4, 2)) MEM32(undo_at) = undo_value; break;        /* back to what it was */
    }
}
static uint8_t *first;          /* the world as it was built */
static void settle(void)        /* that world again, or after a while nothing playable would be left */
{
    for (int i = 0; i < 3; ++i) if (gone[i].page) give_page(i);
    if (!first) { first = calloc(heap - HEAP, 1); for (uint32_t p = HEAP >> 12; p < heap >> 12; ++p) if (page_of[p]) memcpy(first + ((p << 12) - HEAP), GPTR(p << 12), 4096); return; }
    for (uint32_t p = HEAP >> 12; p < heap >> 12; ++p) if (page_of[p]) memcpy(GPTR(p << 12), first + ((p << 12) - HEAP), 4096);
    if (!rnd(3)) MEM32(player[0] + PAWN) = 0;
    if (!rnd(3)) MEM32(stacks[0]) = name("PauseUIActive");
}
static void visible(void)
{
    char text[640]; float scale[2] = {0}, y = 0;
    void_touch_loadout(text, sizeof text);
    int combo = void_bioshock_combo_fit(scale, &y);
    uint32_t sum = 0;
    for (int i = 0; i < 3; ++i) if (range(player[i], 0x140, 1)) for (uint32_t k = 0; k < 6; ++k) sum = sum * 16777619u ^ MEM32(player[i] + FOV + 4 * k);
    fprintf(trace, " | skip %d flags %d context %llX loot %d combo %d marks %X | %s | fov %08X\n", void_bioshock_movie_skip(), void_bioshock_menu_input_flags(),
            (unsigned long long)void_bioshock_menu_input_context(), touch_container_active, combo, marks, text, sum);
    marks = 0;
}
static void call(unsigned which)
{
    uint32_t a[4] = {9, 9, 9, 9}, d[2] = {7, 7};
    if (which < 6) {                                               /* touch_observe_game */
        int result = void_touch_game_read(a), more = result > 0 ? void_touch_game_details(d) : -1;
        fprintf(trace, "observe %d %d: %u %u %u %08X, %08X %08X", result, more, a[0], a[1], a[2], a[3], d[0], d[1]);
    } else if (which == 6) fprintf(trace, "scene %d", void_bioshock_scripted_scene());
    else if (which == 7) { int result = void_touch_game_read(a); fprintf(trace, "read %d: %u %u %u %08X", result, a[0], a[1], a[2], a[3]); }
    else { int result = void_touch_game_details(d); fprintf(trace, "details %d: %08X %08X", result, d[0], d[1]); }
    visible();
}
static double seconds(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + 1e-9 * (double)t.tv_nsec; }

int main(int argc, char **argv)     /* MODE SEED ROUNDS TRACE, or MODE bench 0 TRACE */
{
    static char setting[64];
    snprintf(setting, sizeof setting, "BIOSHOCK_TOUCH_OBSERVE=%s", argv[1]);
    putenv(setting);
    int bench = !strcmp(argv[2], "bench");
    seed_state = 0x9E3779B97F4A7C15ull * (bench ? 1 : strtoull(argv[2], NULL, 10) + 1);
    trace = fopen(argv[4], "wb");
    setvbuf(trace, NULL, _IOFBF, 1 << 20);
    world();
    if (bench) for (int turn = 0; turn < 10; ++turn) {             /* the first turns only warm the processor up */
        static const char *const what[] = {"no pawn, nothing changes", "a pawn, nothing changes", "the health changes every time", "the input context changes every time", "warming up"};
        const int state = turn < 6 ? 4 : turn - 6, n = 300000;
        const uint32_t other[2] = {name("Default"), name("NoJump")};
        uint32_t a[4], d[2];
        MEM32(player[0] + PAWN) = state ? pawn[0] : 0;
        const double t = seconds();
        for (int i = 0; i < n; ++i) {
            if (state == 2) MEMF(pawn[0] + HEALTH) = (float)(50 + (i & 1));
            if (state == 3) MEM32(stacks[0]) = other[i & 1];
            void_touch_game_read(a); void_touch_game_details(d);
        }
        if (state < 4) printf("mode %s, %s: %.0f ns for one observation\n", argv[1], what[state], 1e9 * (seconds() - t) / n);
    }
    long rounds = strtol(argv[3], NULL, 10);
    settle();
    for (long i = 0; i < rounds; ++i) {
        fprintf(trace, "%ld ", i);
        for (unsigned n = (uint32_t[]){0, 0, 0, 1, 1, 2, 5}[rnd(7)]; n; --n) change();
        if (!rnd(20)) settle();
        now_ns += (uint64_t[]){0, 0, 1000000, 9000000, 60000000, 199999999, 200000000, 999999999, 1000000000, 4000000001u}[rnd(10)];
        call(rnd(9));
    }
    for (int i = 0; i < 3; ++i) if (gone[i].page) give_page(i);
    fclose(trace);
#ifdef TOUCH_SEEN
    if (rounds) printf("mode %s: snapshots %u, kept %u; read again %u; different %u\n", argv[1], touch_observed.calls, touch_observed.kept, touch_observed.read, touch_observed.different);
    if (rounds) printf("%s\n", last_state);
    if (touch_observed.different) { printf("%s\n", last_different); return 2; }
#endif
    return 0;
}
