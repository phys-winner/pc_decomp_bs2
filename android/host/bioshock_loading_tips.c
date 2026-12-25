/* BioShock 2's loading screen is a gameswf::movie_root, NOT the regular
 * UFlashMovie used by 10A20930. Only the Flash Progress thread may invoke it. */
#include "host.h"
#include <pthread.h>
#ifdef UT3_ANDROID_APP
#include <jni.h>
#endif

#define LOADING_TIP_TIMEOUT UINT64_C(1000000000)
#define LOADING_TIP_POLL_NS UINT64_C(100000000)
/* 128 request records plus at most 72 spontaneous-change records per epoch. */
#define LOADING_TIP_NATURAL_LOGS 72
static pthread_mutex_t tip_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t tip_seen, tip_generation;
static uint32_t tip_movie;
static int tip_pending;
/* Only the Flash Progress thread accesses these, reset on a new epoch. */
static uint64_t tip_last_poll;
static int tip_last_index = -1;
static unsigned tip_natural_logs;

/* movie_root vtable +88 -> sprite get_variable (10D84720). An unqualified
 * name searches the root, then the ActionScript global object (10D88F80).
 * The returned guest string is transient: parse it before the next call. */
static int tip_read_number(uint32_t movie, const char *name)
{
    uint32_t key = void_gstrdup(name);
    if (!key) return -1;
    uint32_t ptr = void_call_guest_this(0x10D75ED0u, movie, 1, &key);
    int value = 0, digits = 0, valid = 0;
    for (unsigned i = 0; ptr && i < 10 && ptr <= UINT32_MAX - i; ++i) {
        uint32_t p = ptr + i;
        if (!void_vm_readable(p, 1)) break;
        unsigned char c = *(unsigned char *)ADDR(p);
        if (!c) { valid = digits != 0; break; }
        if (c < '0' || c > '9' || value > 1000000) break;
        value = value * 10 + c - '0';
        ++digits;
    }
    void_gfree(key);
    return valid ? value : -1;
}

static void tip_log_natural(int index, int max, uint64_t now)
{
    if (index >= 0 && tip_last_index >= 0 && index != tip_last_index &&
        tip_natural_logs < LOADING_TIP_NATURAL_LOGS) {
        void_log("[loading-tip] dir=natural index %d->%d of %d t=%llu",
                 tip_last_index, index, max, (unsigned long long)(now / 1000000));
        ++tip_natural_logs;
    }
    if (index >= 0) tip_last_index = index;
}

static void tip_expire(uint64_t now)
{
    if (tip_seen && (now < tip_seen || now - tip_seen > LOADING_TIP_TIMEOUT)) {
        tip_seen = 0;
        tip_movie = 0;
        tip_pending = 0;
    }
}

static int tip_live(void)
{
    pthread_mutex_lock(&tip_lock);
    tip_expire(void_monotonic_ns());
    int live = tip_seen != 0;
    pthread_mutex_unlock(&tip_lock);
    return live;
}

static void tip_post(int direction)
{
    pthread_mutex_lock(&tip_lock);
    tip_expire(void_monotonic_ns());
    if (tip_seen && (direction == -1 || direction == 1)) {
        /* Net queued steps; one is replayed per loading frame. */
        int next = tip_pending + direction;
        if (next >= -8 && next <= 8) tip_pending = next;
    }
    pthread_mutex_unlock(&tip_lock);
}

/* At 10C0EF40, loading thread holds FFlashLoadingMovie's movie lock,
 * no player call is active, and the original Advance immediately follows. */
void void_bs2_loading_tip_frame(uint32_t movie)
{
    uint64_t now = void_monotonic_ns();
    int direction;
    pthread_mutex_lock(&tip_lock);
    tip_expire(now);
    if (!movie || !void_vm_readable(movie, 16) || MEM32(movie) != 0x114EC82Cu ||
        !void_vm_readable(movie + 12, 4) || !MEM32(movie + 12)) {
        tip_seen = 0; tip_movie = 0; tip_pending = 0;
        pthread_mutex_unlock(&tip_lock);
        return;
    }
    if (!tip_seen || movie != tip_movie) {
        ++tip_generation; tip_movie = movie; tip_pending = 0;
        tip_last_poll = 0; tip_last_index = -1; tip_natural_logs = 0;
    }
    tip_seen = now ? now : 1;
    direction = (tip_pending > 0) - (tip_pending < 0);
    tip_pending -= direction;
    pthread_mutex_unlock(&tip_lock);
    if (!direction && tip_last_poll && now >= tip_last_poll &&
        now - tip_last_poll < LOADING_TIP_POLL_NS) return;
    tip_last_poll = now ? now : 1;

    void_regs saved;
    void_regs_save(&saved);
#ifdef RECOMP_X87_WINDOW
    double window[RECOMP_X87_SLOTS];
    int64_t integers[RECOMP_X87_SLOTS];
    int sp = g_fp_sp;
    memcpy(window, g_st_win, sizeof window);
    memcpy(integers, g_st_i64_win, sizeof integers);
#endif
    int before = tip_read_number(movie, "TipsIndex");
    int max_before = tip_read_number(movie, "MaxTips");
    tip_log_natural(before, max_before, now);
    if (direction) {
        uint32_t method = void_gstrdup(direction < 0 ? "UIGenericLeft" : "UIGenericRight");
        uint32_t format = void_gstrdup("");
        if (method && format) {
            uint32_t args[] = {movie, method, format};
            /* gameswf::movie_root vtable +92, cdecl (movie, method, format,...). */
            (void)void_call_guest(0x10D857A0u, 3, args, 0);
        }
        if (format) void_gfree(format);
        if (method) void_gfree(method);
        int after = tip_read_number(movie, "TipsIndex");
        int max_after = tip_read_number(movie, "MaxTips");
        if (max_before == max_after)
            void_log("[loading-tip] dir=%s index %d->%d of %d t=%llu generation=%llu",
                     direction < 0 ? "left" : "right", before, after, max_after,
                     (unsigned long long)(void_monotonic_ns() / 1000000),
                     (unsigned long long)tip_generation);
        else
            void_log("[loading-tip] dir=%s index %d->%d of %d->%d t=%llu generation=%llu",
                     direction < 0 ? "left" : "right", before, after, max_before, max_after,
                     (unsigned long long)(void_monotonic_ns() / 1000000),
                     (unsigned long long)tip_generation);
        /* Do not invent a change if either read failed. -1 means unavailable. */
        tip_last_index = after;
    }
#ifdef RECOMP_X87_WINDOW
    g_fp_sp = sp;
    memcpy(g_st_win, window, sizeof window);
    memcpy(g_st_i64_win, integers, sizeof integers);
#endif
    void_regs_load(&saved);
}

/* Before CleanupMovie/release. Never expose a pointer to Java. */
void void_bs2_loading_tip_destroy(void)
{
    pthread_mutex_lock(&tip_lock);
    tip_seen = 0; tip_movie = 0; tip_pending = 0;
    pthread_mutex_unlock(&tip_lock);
}

#ifdef UT3_ANDROID_APP
JNIEXPORT jboolean JNICALL Java_org_bioshock2_port_LoadingTips_live(JNIEnv *env, jclass cls)
{ (void)env; (void)cls; return tip_live() ? JNI_TRUE : JNI_FALSE; }
JNIEXPORT void JNICALL Java_org_bioshock2_port_LoadingTips_post(JNIEnv *env, jclass cls, jint direction)
{ (void)env; (void)cls; tip_post(direction); }
#endif
