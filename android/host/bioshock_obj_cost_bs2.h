/* QA only (built with BS2_OBJ_COST=1): what each object class and each script function costs on the game thread.
 * tools/build_android.py wraps the lifted functions; a normal build never calls this file. Runs only with the
 * environment BIOSHOCK_OBJ_COST=<output file>. Times exclude waits for the machine lock. VM owner only. */
enum { COST_TICK, COST_EVENT, COST_CALL, COST_PHASE, COST_KINDS };
typedef struct {
    uint32_t key, kind, depth;
    uint64_t calls, unseen, far, hidden;
    double incl, excl, unseen_ns;
} cost_entry;
typedef struct { cost_entry *e; double start, child; uint32_t esp, unseen; } cost_frame;
#define COST_SLOTS 8192u
static cost_entry cost_table[COST_SLOTS];
static __thread cost_frame cost_stack[256];
static __thread int cost_top;
static const char *cost_path;
static int cost_state = -1;
static double cost_window, cost_scale;
static uint32_t cost_frames, cost_windows, cost_last_render, cost_hidden, cost_hidden_mask, cost_location, cost_pawn;

static double cost_now(void)
{
    uint64_t count;
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(count));
    return (double)count * cost_scale - (double)void_lock_wait_ns();
}
static int cost_on(void)
{
    if (cost_state >= 0) return cost_state;
    uint64_t frequency;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
    cost_scale = 1e9 / (double)frequency;
    cost_path = getenv("BIOSHOCK_OBJ_COST");
    cost_state = cost_path && *cost_path == '/';
    if (cost_state) void_log("[obj-cost] on, file %s", cost_path);
    return cost_state;
}
static cost_entry *cost_find(uint32_t kind, uint32_t key)
{
    uint32_t slot = (key * 2654435761u >> 16 ^ kind * 977u) % COST_SLOTS;
    for (unsigned i = 0; i < 64; ++i, slot = (slot + 1) % COST_SLOTS) {
        cost_entry *e = &cost_table[slot];
        if (!e->key) { e->key = key; e->kind = kind; return e; }
        if (e->key == key && e->kind == kind) return e;
    }
    return NULL;
}
static int cost_enter(uint32_t kind, uint32_t key, uint32_t unseen)
{
    /* A guest exception may have skipped leaves: their frames lie below the current stack pointer. */
    while (cost_top > 0 && cost_stack[cost_top - 1].esp < g_esp) {
        cost_entry *lost = cost_stack[--cost_top].e;
        if (lost->depth) --lost->depth;
    }
    if (!key || cost_top >= 256) return -1;
    cost_entry *e = cost_find(kind, key);
    if (!e) return -1;
    ++e->calls; ++e->depth;
    cost_stack[cost_top] = (cost_frame){e, cost_now(), 0, g_esp, unseen};
    return cost_top++;
}
static void cost_dump(double now);
void void_obj_cost_leave(int token)
{
    if (token < 0 || token >= cost_top) return;
    cost_top = token;
    cost_frame *f = &cost_stack[token];
    double now = cost_now(), spent = now - f->start;
    cost_entry *e = f->e;
    if (e->depth) --e->depth;
    if (!e->depth) e->incl += spent;
    e->excl += spent - f->child;
    if (f->unseen) e->unseen_ns += spent;
    if (token) cost_stack[token - 1].child += spent;
    if (e->kind == COST_PHASE && e->key == 0x10B58E20u) {
        ++cost_frames;
        if (!cost_window) cost_window = now;
        else if (now - cost_window > 10e9 && !token) cost_dump(now);
    }
}
/* where: 0 ProcessEvent, 1 CallFunction, anything else = the address of a phase. */
int void_obj_cost_function(uint32_t where)
{
    if (!cost_on()) return -1;
    if (where == 0) return cost_enter(COST_EVENT, MEM32(g_esp + 4), 0);
    if (where == 1) return cost_enter(COST_CALL, MEM32(g_esp + 12), 0);
    return cost_enter(COST_PHASE, where, 0);
}
int void_obj_cost_tick(uint32_t actor)
{
    if (!cost_on() || !actor) return -1;
    uint32_t cls = MEM32(actor + 0x24), unseen = 0;
    if (!cost_last_render) {
        cost_last_render = touch_get(touch_typed_field(cls, "LastRenderTime", "FloatProperty"), 0x6C);
        uint32_t hidden = touch_typed_field(cls, "bHidden", "BoolProperty");
        cost_hidden = touch_get(hidden, 0x6C); cost_hidden_mask = touch_get(hidden, 0x94);
        cost_location = touch_get(touch_typed_field(cls, "Location", "StructProperty"), 0x6C);
        void_log("[obj-cost] LastRenderTime +%X bHidden +%X/%X Location +%X", cost_last_render, cost_hidden,
            cost_hidden_mask, cost_location);
        if (!cost_last_render) cost_last_render = 1;
    }
    uint32_t info = MEM32(actor + 0xFC);
    if (info && cost_last_render > 1) unseen = MEMF(info + 1356) - MEMF(actor + cost_last_render) > 1.0f;
    int token = cost_enter(COST_TICK, cls, unseen);
    if (token >= 0) {
        cost_entry *e = cost_stack[token].e;
        e->unseen += unseen;
        if (cost_hidden) e->hidden += (MEM32(actor + cost_hidden) & cost_hidden_mask) != 0;
        if (cost_pawn && cost_location) {
            float dx = MEMF(actor + cost_location) - MEMF(cost_pawn + cost_location);
            float dy = MEMF(actor + cost_location + 4) - MEMF(cost_pawn + cost_location + 4);
            e->far += dx * dx + dy * dy > 3000.0f * 3000.0f;
        }
    }
    return token;
}
static int cost_order(const void *a, const void *b)
{
    const cost_entry *x = *(cost_entry *const *)a, *y = *(cost_entry *const *)b;
    if (x->kind != y->kind) return x->kind < y->kind ? -1 : 1;
    return x->incl < y->incl ? 1 : x->incl > y->incl ? -1 : 0;
}
static void cost_census(FILE *out)
{
    typedef struct { uint32_t cls, count; } row;
    static row rows[2048];
    unsigned used = 0;
    uint32_t data = touch_get(0x119A29D4u, 0), count = touch_get(0x119A29D8u, 0), live = 0;
    for (uint32_t i = 0; i < count && i < 1000000u; ++i) {
        uint32_t object = touch_get(data + i * 4u, 0), cls = object ? touch_class(object) : 0;
        if (!cls) continue;
        ++live;
        unsigned k = 0;
        while (k < used && rows[k].cls != cls) ++k;
        if (k == used) { if (used == 2048) continue; rows[used++] = (row){cls, 0}; }
        ++rows[k].count;
        if (k && rows[k].count > rows[k - 1].count) { row t = rows[k]; rows[k] = rows[k - 1]; rows[k - 1] = t; }
    }
    fprintf(out, "census\tslots %u\tlive %u\tclasses %u\n", count, live, used);
    for (unsigned k = 0; k < used; ++k) {
        char *name = touch_object_name(rows[k].cls);
        fprintf(out, "object\t%s\t%u\n", name ? name : "?", rows[k].count);
        free(name);
    }
}
static void cost_dump(double now)
{
    static cost_entry *list[COST_SLOTS];
    static const char *const kinds[] = {"tick", "event", "call", "phase"};
    unsigned n = 0;
    for (unsigned i = 0; i < COST_SLOTS; ++i) if (cost_table[i].key) list[n++] = &cost_table[i];
    qsort(list, n, sizeof *list, cost_order);
    FILE *out = fopen(cost_path, "a");
    if (out) {
        double frames = cost_frames ? cost_frames : 1;
        fprintf(out, "window\t%u\tframes %u\tseconds %.2f\n", ++cost_windows, cost_frames, (now - cost_window) / 1e9);
        fprintf(out, "#kind\tname\tcalls/frame\tincl us/frame\tself us/frame\tunseen %%\tunseen us/frame\tfar %%\thidden %%\tflags\tnative\n");
        for (unsigned i = 0; i < n; ++i) {
            cost_entry *e = list[i];
            char *name = e->kind == COST_PHASE ? NULL : touch_object_name(e->key);
            char *owner = e->kind == COST_EVENT || e->kind == COST_CALL ? touch_object_name(touch_get(e->key, 0x18)) : NULL;
            char text[160];
            if (e->kind == COST_PHASE) snprintf(text, sizeof text, "%08X", e->key);
            else snprintf(text, sizeof text, "%s%s%s", owner ? owner : "", owner ? "." : "", name ? name : "?");
            int function = e->kind == COST_EVENT || e->kind == COST_CALL;
            fprintf(out, "%s\t%s\t%.2f\t%.1f\t%.1f\t%.0f\t%.1f\t%.0f\t%.0f\t%X\t%X\n", kinds[e->kind], text,
                e->calls / frames, e->incl / 1e3 / frames, e->excl / 1e3 / frames, 100.0 * e->unseen / e->calls,
                e->unseen_ns / 1e3 / frames, 100.0 * e->far / e->calls, 100.0 * e->hidden / e->calls,
                function ? touch_get(e->key, 152) : 0, function ? touch_get(e->key, 168) : 0);
            free(name); free(owner);
        }
        if (cost_windows == 1) cost_census(out);
        fclose(out);
        void_log("[obj-cost] window %u written: %u frames, %u rows", cost_windows, cost_frames, n);
    }
    memset(cost_table, 0, sizeof cost_table);
    touch_snapshot s;
    cost_pawn = touch_snapshot_read(&s) ? s.pawn : 0;
    cost_frames = 0; cost_window = cost_now();
}
