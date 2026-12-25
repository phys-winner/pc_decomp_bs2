#include "com.h"
#include <sys/resource.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static const uint8_t IID_IUnknown_WASAPI[16] = {0,0,0,0,0,0,0,0,0xC0,0,0,0,0,0,0,0x46};
static const uint8_t IID_IMMDeviceEnumerator[16] = {0xD2,0x64,0x56,0xA9,0x14,0x96,0x35,0x4F,0xA7,0x46,0xDE,0x8D,0xB6,0x36,0x17,0xE6};
static const uint8_t IID_IAudioClient[16] = {0x4C,0xAD,0xB9,0x1C,0xFA,0xDB,0x32,0x4C,0xB1,0x78,0xC2,0xF5,0x68,0xA7,0x03,0xB2};
static const uint8_t IID_IAudioRenderClient[16] = {0xFC,0xAC,0x94,0xF2,0x46,0x31,0x83,0x44,0xA7,0xBF,0xAD,0xDC,0xA7,0xC2,0x60,0xE2};

static const uint8_t IID_IMMEndpoint[16] = {0x88,0x97,0xE0,0x1B,0x94,0x68,0x89,0x40,0x85,0x86,0x9A,0x2A,0x6C,0x26,0x5A,0xC5};
static const uint8_t IID_IMMDevice[16] = {0x3F,0x06,0x66,0xD6,0x87,0x15,0x43,0x4E,0x81,0xF1,0xB9,0x48,0xE8,0x07,0x36,0x3F};
static const uint8_t IID_IMMDeviceCollection[16] = {0xBE,0xA1,0xD7,0x0B,0x1A,0x7A,0xDB,0x44,0x83,0x97,0xCC,0x53,0x92,0x38,0x7B,0x5E};
static const uint8_t IID_IPropertyStore[16] = {0xEB,0x8E,0x6D,0x88,0xF2,0x8C,0x46,0x44,0x8D,0x02,0xCD,0xBA,0x1D,0xBD,0xCF,0x99};

extern void void_audio_output(const int16_t *frames, uint32_t count);

static uint32_t unknown_query(uint32_t this_ptr, uint32_t riid, uint32_t out, const uint8_t *iid)
{
    if (!out) return E_POINTER_;
    if (void_guid_equal(riid, IID_IUnknown_WASAPI) || (iid && void_guid_equal(riid, iid))) {
        void_com_addref((void_com_object *)void_com_host(this_ptr));
        MEM32(out) = this_ptr;
        return S_OK_;
    }
    MEM32(out) = 0;
    return E_NOINTERFACE_;
}

/* ------------------------------------------------------------ enumerator */
COM_METHOD(mme, QueryInterface, 3) { return unknown_query(THIS_, ARG(1), ARG(2), IID_IMMDeviceEnumerator); }
COM_METHOD(mme, AddRef, 1) { return void_com_addref((void_com_object *)void_com_host(THIS_)); }
COM_METHOD(mme, Release, 1) { return void_com_release((void_com_object *)void_com_host(THIS_)); }
COM_METHOD(mme, GetDefaultAudioEndpoint, 4)
{
    extern uint32_t bioshock_wasapi_device_create(void);
    void_log("[wasapi] GetDefaultAudioEndpoint flow=%u role=%u out=%08X", ARG(1), ARG(2), ARG(3));
    if (!ARG(3)) return E_POINTER_;
    MEM32(ARG(3)) = 0;
    if (ARG(1) != 0) return 0x80070490u; /* render-only: ERROR_NOT_FOUND for capture */
    MEM32(ARG(3)) = bioshock_wasapi_device_create();
    void_log("[wasapi] endpoint=%08X", MEM32(ARG(3)));
    return MEM32(ARG(3)) ? S_OK_ : E_OUTOFMEMORY_;
}
COM_METHOD(mme, EnumAudioEndpoints, 4)
{
    extern uint32_t bioshock_wasapi_collection_create(uint32_t count);
    void_log("[wasapi] EnumAudioEndpoints out=%08X", ARG(3));
    if (!ARG(3)) return E_POINTER_;
    MEM32(ARG(3)) = bioshock_wasapi_collection_create(ARG(1) == 1 ? 0 : 1);
    void_log("[wasapi] collection=%08X", MEM32(ARG(3)));
    return MEM32(ARG(3)) ? S_OK_ : E_OUTOFMEMORY_;
}
COM_METHOD(mme, GetDevice, 3)
{
    extern uint32_t bioshock_wasapi_device_create(void);
    if (!ARG(1) || !ARG(2)) return E_POINTER_;
    MEM32(ARG(2)) = 0;
    char *id = void_wstr_utf8(ARG(1));
    void_log("[wasapi] GetDevice id=%s out=%08X", id ? id : "(null)", ARG(2));
    int match = id && !strcmp(id, "default");
    free(id);
    if (!match) return 0x80070490u;
    MEM32(ARG(2)) = bioshock_wasapi_device_create();
    return MEM32(ARG(2)) ? S_OK_ : E_OUTOFMEMORY_;
}
COM_METHOD(mme, RegisterCallback, 2) { return S_OK_; }
COM_METHOD(mme, UnregisterCallback, 2) { return S_OK_; }
static const void_fn mme_methods[] = {
    mme_QueryInterface, mme_AddRef, mme_Release, mme_EnumAudioEndpoints,
    mme_GetDefaultAudioEndpoint, mme_GetDevice, mme_RegisterCallback, mme_UnregisterCallback,
};
_Static_assert(sizeof mme_methods / sizeof mme_methods[0] == 8, "Windows SDK mme vtable size");
static void_com_class mme_class = { "IMMDeviceEnumerator", 8, mme_methods, 0 };
uint32_t bioshock_mmdevice_enumerator_create(void)
{
    void_com_object *object = (void_com_object *)calloc(1, sizeof *object);
    return object ? void_com_wrap(object, &mme_class, 0) : 0;
}

typedef struct { void_com_object com; uint32_t count; } device_collection;
COM_METHOD(dc, QueryInterface, 3) { return unknown_query(THIS_, ARG(1), ARG(2), IID_IMMDeviceCollection); }
COM_METHOD(dc, AddRef, 1) { return void_com_addref((void_com_object *)void_com_host(THIS_)); }
COM_METHOD(dc, Release, 1) { return void_com_release((void_com_object *)void_com_host(THIS_)); }
COM_METHOD(dc, GetCount, 2) { void_log("[wasapi] collection GetCount"); if (!ARG(1)) return E_POINTER_; MEM32(ARG(1)) = ((device_collection *)void_com_host(THIS_))->count; return S_OK_; }
COM_METHOD(dc, Item, 3)
{
    extern uint32_t bioshock_wasapi_device_create(void);
    void_log("[wasapi] collection Item index=%u out=%08X", ARG(1), ARG(2));
    if (!ARG(2)) return E_POINTER_;
    MEM32(ARG(2)) = 0;
    if (ARG(1) >= ((device_collection *)void_com_host(THIS_))->count) return 0x80070057u;
    MEM32(ARG(2)) = bioshock_wasapi_device_create();
    void_log("[wasapi] collection device=%08X", MEM32(ARG(2)));
    return MEM32(ARG(2)) ? S_OK_ : E_OUTOFMEMORY_;
}
static const void_fn dc_methods[] = { dc_QueryInterface, dc_AddRef, dc_Release, dc_GetCount, dc_Item };
_Static_assert(sizeof dc_methods / sizeof dc_methods[0] == 5, "Windows SDK dc vtable size");
static void_com_class dc_class = { "IMMDeviceCollection", 5, dc_methods, 0 };
uint32_t bioshock_wasapi_collection_create(uint32_t count)
{
    device_collection *object = calloc(1, sizeof *object);
    if (!object) return 0;
    object->count = count;
    return void_com_wrap(&object->com, &dc_class, 0);
}

/* --------------------------------------------------------------- property */
static uint32_t make_task_string(const char *text)
{
    uint32_t units = void_utf8_to_gw(text, 0, 0), block = void_galloc(2u * units);
    if (block) void_utf8_to_gw(text, block, units);
    return block;
}
COM_METHOD(ps, QueryInterface, 3) { return unknown_query(THIS_, ARG(1), ARG(2), IID_IPropertyStore); }
COM_METHOD(ps, AddRef, 1) { return void_com_addref((void_com_object *)void_com_host(THIS_)); }
COM_METHOD(ps, Release, 1) { return void_com_release((void_com_object *)void_com_host(THIS_)); }
COM_METHOD(ps, GetCount, 2) { MEM32(ARG(1)) = 2; return S_OK_; }
COM_METHOD(ps, GetAt, 3)
{
    if (ARG(1) >= 2 || !ARG(2)) return 0x80070057u;
    static const uint8_t device_key[16] = {0x4e,0x25,0x5c,0xa4,0x1c,0xdf,0xfd,0x4e,0x80,0x20,0x67,0xd1,0x46,0xa8,0x50,0xe0};
    memcpy(GPTR(ARG(2)), device_key, 16);
    MEM32(ARG(2) + 16) = ARG(1) == 0 ? 2 : 14;
    return S_OK_;
}
COM_METHOD(ps, GetValue, 3)
{
    void_log("[wasapi] property GetValue key=%08X variant=%08X", ARG(1), ARG(2));
    if (!ARG(1) || !ARG(2)) return E_POINTER_;
    memset(GPTR(ARG(2)), 0, 16);
    MEM16(ARG(2)) = 31; /* VT_LPWSTR, task allocator, as Windows endpoint properties */
    MEM32(ARG(2) + 8) = make_task_string("Android Audio");
    return MEM32(ARG(2) + 8) ? S_OK_ : E_OUTOFMEMORY_;
}
COM_METHOD(ps, SetValue, 3) { return 0x80030005u; } /* read-only store: STG_E_ACCESSDENIED */
COM_METHOD(ps, Commit, 1) { return S_OK_; }
static const void_fn ps_methods[] = { ps_QueryInterface, ps_AddRef, ps_Release, ps_GetCount, ps_GetAt, ps_GetValue, ps_SetValue, ps_Commit };
_Static_assert(sizeof ps_methods / sizeof ps_methods[0] == 8, "Windows SDK ps vtable size");
static void_com_class ps_class = { "IPropertyStore", 8, ps_methods, 0 };
static uint32_t property_create(void)
{
    void_com_object *object = (void_com_object *)calloc(1, sizeof *object);
    return object ? void_com_wrap(object, &ps_class, 0) : 0;
}

/* QA capture of the exact stereo PCM submitted below. One guest-machine owner
 * produces; a detached writer consumes a bounded SPSC queue. No audio-thread
 * file I/O, waits, retries or joins, including on slow/full profile storage. */
#define PCM_DUMP_RATE 48000u
#define PCM_DUMP_QUEUE 65536u
#define PCM_DUMP_MAX_SECONDS 86400.0

typedef struct {
    uint64_t read, write, dropped, elapsed, skip, limit;
    int done, failed, refs;
    char directory[1100];
    int16_t samples[PCM_DUMP_QUEUE * 2];
} pcm_dump;

static uint64_t pcm_dump_frames(const char *name)
{
    const char *value = getenv(name);
    if (!value || !*value) return 0;
    char *end;
    errno = 0;
    double seconds = strtod(value, &end);
    if (errno || *end || !isfinite(seconds) || seconds < 0 || seconds > PCM_DUMP_MAX_SECONDS) return 0;
    return (uint64_t)(seconds * PCM_DUMP_RATE);
}

static void pcm_dump_unref(pcm_dump *dump)
{
    if (__atomic_sub_fetch(&dump->refs, 1, __ATOMIC_ACQ_REL) == 0) free(dump);
}

static void *pcm_dump_writer(void *argument)
{
    pcm_dump *dump = argument;
    static unsigned sequence;
    char path[1200] = "", buffer[65536];
    int fd = -1, error = 0;
    if (!dump->directory[0]) errno = ENOENT;
    for (unsigned attempt = 0; dump->directory[0] && attempt < 10000; ++attempt) {
        unsigned n = __atomic_fetch_add(&sequence, 1, __ATOMIC_RELAXED);
        snprintf(path, sizeof path, "%s/pcm-dump-%u.raw", dump->directory, n);
        fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd >= 0 || errno != EEXIST) break;
    }
    FILE *file = fd >= 0 ? fdopen(fd, "wb") : NULL;
    if (!file) {
        error = errno ? errno : EIO;
        if (fd >= 0) close(fd);
        __atomic_store_n(&dump->failed, 1, __ATOMIC_RELEASE);
    } else setvbuf(file, buffer, _IOFBF, sizeof buffer);
    void_log("[gen14] pcm-dump start path=%s frames_written=0 rate=%u channels=2 target_frames=%llu delay_frames=%llu error=%d",
             path, PCM_DUMP_RATE, (unsigned long long)dump->limit, (unsigned long long)dump->skip, error);
    uint64_t written = 0;
    for (;;) {
        uint64_t read = __atomic_load_n(&dump->read, __ATOMIC_RELAXED);
        /* Observe done BEFORE write: a final publication must not be missed. */
        int done = __atomic_load_n(&dump->done, __ATOMIC_ACQUIRE);
        uint64_t write = __atomic_load_n(&dump->write, __ATOMIC_ACQUIRE);
        if (read == write) {
            if (done) break;
            struct timespec pause = {0, 5000000};
            nanosleep(&pause, NULL);
            continue;
        }
        uint32_t offset = (uint32_t)(read % PCM_DUMP_QUEUE);
        uint32_t count = (uint32_t)(write - read);
        if (count > PCM_DUMP_QUEUE - offset) count = PCM_DUMP_QUEUE - offset;
        size_t stored = 0;
        if (!error) {
            stored = fwrite(dump->samples + offset * 2u, 4, count, file);
            written += stored;
            if (stored != count) {
                error = errno ? errno : EIO;
                __atomic_store_n(&dump->failed, 1, __ATOMIC_RELEASE);
            }
        }
        __atomic_fetch_add(&dump->dropped, count - stored, __ATOMIC_RELAXED);
        __atomic_store_n(&dump->read, read + count, __ATOMIC_RELEASE);
    }
    if (file) {
        if (fflush(file) && !error) error = errno ? errno : EIO;
        /* Count complete frames actually in the file, including short/flush failures. */
        struct stat st;
        if (!fstat(fileno(file), &st)) {
            uint64_t actual = (uint64_t)st.st_size / 4u;
            if (actual < written) __atomic_fetch_add(&dump->dropped, written - actual, __ATOMIC_RELAXED);
            written = actual;
            if (st.st_size % 4 && ftruncate(fileno(file), (off_t)(actual * 4)) && !error)
                error = errno ? errno : EIO;
        }
        if (fclose(file) && !error) error = errno ? errno : EIO;
    }
    void_log("[gen14] pcm-dump end path=%s frames_written=%llu rate=%u channels=2 dropped_frames=%llu error=%d",
             path, (unsigned long long)written, PCM_DUMP_RATE,
             (unsigned long long)__atomic_load_n(&dump->dropped, __ATOMIC_RELAXED), error);
    pcm_dump_unref(dump);
    return NULL;
}

static pcm_dump *pcm_dump_start(void)
{
    uint64_t limit = pcm_dump_frames("BIOSHOCK_WASAPI_PCM_DUMP");
    if (!limit) return NULL;
    pcm_dump *dump = calloc(1, sizeof *dump);
    int error = ENOMEM;
    if (dump) {
        dump->limit = limit;
        dump->skip = pcm_dump_frames("BIOSHOCK_WASAPI_PCM_DUMP_DELAY");
        dump->refs = 2; /* Client and detached writer; destruction never joins. */
        const char *directory = void_data_dir();
        snprintf(dump->directory, sizeof dump->directory, "%s", directory ? directory : "");
        pthread_attr_t attr;
        error = pthread_attr_init(&attr);
        if (!error) {
            error = pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
            pthread_t thread;
            if (!error) error = pthread_create(&thread, &attr, pcm_dump_writer, dump);
            pthread_attr_destroy(&attr);
        }
        if (!error) return dump;
        free(dump);
    }
    void_log("[gen14] pcm-dump start frames_written=0 rate=%u channels=2 error=%d", PCM_DUMP_RATE, error);
    void_log("[gen14] pcm-dump end frames_written=0 rate=%u channels=2 dropped_frames=0 error=%d", PCM_DUMP_RATE, error);
    return NULL;
}

static void pcm_dump_submit(pcm_dump *dump, const int16_t *stereo, uint32_t frames)
{
    if (!dump || __atomic_load_n(&dump->done, __ATOMIC_RELAXED)) return;
    uint64_t begin = dump->elapsed, end = begin + frames;
    dump->elapsed = end;
    uint64_t stop = dump->skip + dump->limit;
    uint64_t first = begin < dump->skip ? dump->skip : begin;
    uint64_t last = end > stop ? stop : end;
    if (last > first) {
        stereo += (first - begin) * 2;
        uint32_t count = (uint32_t)(last - first), queued = 0;
        if (!__atomic_load_n(&dump->failed, __ATOMIC_ACQUIRE)) {
            uint64_t write = __atomic_load_n(&dump->write, __ATOMIC_RELAXED);
            uint64_t read = __atomic_load_n(&dump->read, __ATOMIC_ACQUIRE);
            if (count <= PCM_DUMP_QUEUE - (write - read)) {
                uint32_t offset = (uint32_t)(write % PCM_DUMP_QUEUE);
                uint32_t span = count < PCM_DUMP_QUEUE - offset ? count : PCM_DUMP_QUEUE - offset;
                memcpy(dump->samples + offset * 2u, stereo, (size_t)span * 4);
                memcpy(dump->samples, stereo + span * 2u, (size_t)(count - span) * 4);
                __atomic_store_n(&dump->write, write + count, __ATOMIC_RELEASE);
                queued = count;
            }
        }
        __atomic_fetch_add(&dump->dropped, count - queued, __ATOMIC_RELAXED);
    }
    if (end >= stop) __atomic_store_n(&dump->done, 1, __ATOMIC_RELEASE);
}

static void pcm_dump_stop(pcm_dump **slot)
{
    pcm_dump *dump = *slot;
    *slot = NULL;
    if (dump) {
        __atomic_store_n(&dump->done, 1, __ATOMIC_RELEASE);
        pcm_dump_unref(dump);
    }
}

/* ----------------------------------------------------------- audio client */
#define AUDIO_WAIT_NS UINT64_C(4000000)
#define AUDIO_POLL_NS UINT64_C(250000)
#define AUDIO_FADE_FRAMES 128u
/* Producer seams run with VM ownership: no guest/register writes or locks.
 * One active FMOD source is tracked; switching sources fails closed. A block
 * is usable only after its complete write, never merely a late job cursor. */
static struct {
    uint32_t state, data, ring, block, count;
    uint64_t identity, serial, begun[64], done[64];
    uint64_t played[64];       /* the serial when the feeder had copied the last frame of the block; 0 = never */
    uint64_t begun_at, done_at; uint32_t thread; /* of the last block, for the line about a gap */
} audio_mix;

/* The mixer has one ring lap (85 ms) for its job but waited for the machine in the ordinary queue: BioShock 1 names its FMOD
 * threads by address (BS2_BS1_MATCH, always 0 here), so in a busy scene a whole lap was late now and then (a short gap).
 * The thread that writes the blocks becomes an urgent waiter (threads.c), except the game's own thread. */
/* BIOSHOCK_MIX_CORES=3: the mixer lives on the prime core and goes to the fast cores beside it while a level loads (gaps came there) and for
 * 15 s after more than 32 ms runnable without a core (second number of schedstat). Waits up to 30 ms are ordinary in play and harmless for a
 * ring of 85 ms. Always aside (mode 2) holds the machine longer on the slower cores: 95 % of the frames in 21-24 instead of 18 ms. */
static uint64_t audio_load_until;
/* Mixer rescue. The rule above looks back at one wait for a core. In play a lap was also lost in pieces: runnable for less than 32 ms, the rest
 * waiting for the machine, which the game's thread on the same core took again before the mixer had woken up (3 gaps of 3-15 ms in 16 min).
 * What counts is how much finished sound is left: in good order 3 of the 4 blocks of 21 ms lie ready, the fourth plays or is being mixed.
 * A thread of the host looks every 4 ms: with BIOSHOCK_MIX_RESCUE_BLOCKS or fewer left (default 1, 0 = only counts) it moves the mixer to the
 * fast cores beside, where it stays for BIOSHOCK_MIX_RESCUE_HOLD_MS. (How long a post of FMOD's semaphore waits is no measure: the count is
 * taken before the mixer waits for the machine. With 2 blocks it was called 8 times a second, so it always stood aside: no gaps, but 95 % of the
 * frames in 23 instead of 18 ms.) */
static uint64_t audio_begun_at, audio_rescue_until;
static int audio_mixer_tid;
static unsigned audio_rescues, audio_low[3];   /* times with 2, 1, 0 blocks left */
static unsigned audio_option(const char *name, unsigned standard)
{
    const char *env = getenv(name);
    return env && env[0] >= '0' && env[0] <= '9' ? (unsigned)atoi(env) : standard;
}
/* Finished and not played to the end. Read beside the machine: a torn picture costs or saves one look. */
static unsigned audio_blocks_left(void)
{
    unsigned left = 0;
    uint32_t count = __atomic_load_n(&audio_mix.count, __ATOMIC_RELAXED);
    for (uint32_t i = 0; i < count && i < 64u; ++i) {
        uint64_t done = __atomic_load_n(&audio_mix.done[i], __ATOMIC_RELAXED);
        left += done && done == __atomic_load_n(&audio_mix.begun[i], __ATOMIC_RELAXED) && __atomic_load_n(&audio_mix.played[i], __ATOMIC_RELAXED) < done;
    }
    return left;
}
static void *audio_rescue_watch(void *unused)
{
    (void)unused;
    const unsigned limit = audio_option("BIOSHOCK_MIX_RESCUE_BLOCKS", 1);
    const uint64_t hold = audio_option("BIOSHOCK_MIX_RESCUE_HOLD_MS", 100) * 1000000ull;
    extern int void_native_worker_affinity_apply(void);
    (void)void_native_worker_affinity_apply();   /* the mixer creates it: else it would wait for the very core that it watches */
    int idle = 0;
    unsigned before = 64;
    for (;;) {
        struct timespec pause = {0, idle ? 50000000 : 4000000};
        nanosleep(&pause, NULL);
        uint64_t now = void_monotonic_ns(), begun = __atomic_load_n(&audio_begun_at, __ATOMIC_ACQUIRE);
        idle = begun < now && now - begun > 1000000000ull;   /* pause, background: nothing is late */
        if (idle) { before = 64; continue; }
        unsigned left = audio_blocks_left();
        for (unsigned i = 0; i < 3; ++i) if (left <= 2 - i && before > 2 - i) __atomic_fetch_add(&audio_low[i], 1, __ATOMIC_RELAXED);
        before = left;
        if (!limit || left > limit || now < __atomic_load_n(&audio_rescue_until, __ATOMIC_RELAXED)) continue;
        __atomic_store_n(&audio_rescue_until, now + hold, __ATOMIC_RELAXED);
        if (void_thread_to_side_cores(__atomic_load_n(&audio_mixer_tid, __ATOMIC_RELAXED))) __atomic_fetch_add(&audio_rescues, 1, __ATOMIC_RELAXED);
    }
    return NULL;
}
static void audio_rescue_start(void)
{
    static int started;
    if (started) return;
    started = 1;
    pthread_t thread;
    int on = void_thread_to_side_cores(-1) && !pthread_create(&thread, NULL, audio_rescue_watch, NULL);
    if (on) pthread_detach(thread);
    void_log("[wasapi] mixer rescue: %s", on ? "on" : "off");
}
/* The flash hook: 1 = Fadeout.swf, a level begins to load; 0 = LevelFadeIn.swf, it is there. */
void bioshock_mixer_load(int loading)
{
    __atomic_store_n(&audio_load_until, void_monotonic_ns() + (loading ? 90ull : 5ull) * 1000000000ull, __ATOMIC_RELAXED);
}
static void audio_mixer_dodge(uint64_t now)
{
    static __thread int fd = -2;
    static __thread uint64_t last, until, since;
    static __thread int aside;
    static __thread unsigned moves, seen[7], blocks;
    static __thread uint64_t longest, told, limit;
    static const unsigned bounds[7] = { 4, 8, 12, 16, 24, 32, 48 };
    if (fd == -2) {
        fd = open("/proc/thread-self/schedstat", O_RDONLY | O_CLOEXEC);
        const char *env = getenv("BIOSHOCK_MIX_DODGE_MS");   /* the wait that sends it aside; 1000 = never, only counts */
        limit = (env && atoi(env) > 0 ? (uint64_t)atoi(env) : 32u) * 1000000ull;
        told = now;
    }
    char text[96], *end;
    ssize_t n = fd >= 0 ? pread(fd, text, sizeof text - 1, 0) : -1;
    uint64_t delay = last;   /* a kernel without schedstat: only the loads and the rescue decide */
    if (n > 0) { text[n] = 0; (void)strtoull(text, &end, 10); delay = strtoull(end, NULL, 10); }
    uint64_t waited = last && delay > last ? delay - last : 0;
    last = delay;
    if (!aside) {   /* how long the waits on the prime core are: one line per 10 s */
        ++blocks; if (waited > longest) longest = waited;
        for (int i = 0; i < 7; ++i) seen[i] += waited > bounds[i] * 1000000ull;
        if (now - told > 10000000000ull) {
            void_log("[wasapi] mixer waits: %u blocks, over 4/8/12/16/24/32/48 ms: %u %u %u %u %u %u %u, longest %.1f ms, down to 2/1/0 blocks: %u %u %u, rescues so far %u", blocks,
                     seen[0], seen[1], seen[2], seen[3], seen[4], seen[5], seen[6], (double)longest / 1e6,
                     __atomic_exchange_n(&audio_low[0], 0, __ATOMIC_RELAXED), __atomic_exchange_n(&audio_low[1], 0, __ATOMIC_RELAXED),
                     __atomic_exchange_n(&audio_low[2], 0, __ATOMIC_RELAXED),
                     __atomic_load_n(&audio_rescues, __ATOMIC_RELAXED));
            memset(seen, 0, sizeof seen); blocks = 0; longest = 0; told = now;
        }
    }
    if (waited > limit) until = now + 15000000000ull;
    int load = now < __atomic_load_n(&audio_load_until, __ATOMIC_RELAXED), rescued = now < __atomic_load_n(&audio_rescue_until, __ATOMIC_RELAXED);
    int want = load || now < until || rescued;
    if (want == aside) return;
    aside = want; void_guest_side_cores(want);
    if (want) { since = now; ++moves; }
    if (moves > 20 && moves % 100u) return;
    if (want) void_log("[wasapi] mixer: %.1f ms without a core%s, goes aside (%u)", (double)waited / 1e6, load ? ", a level loads" : rescued ? ", rescued" : "", moves);
    else void_log("[wasapi] mixer: back on the prime core after %.1f s (%u)", (double)(now - since) / 1e9, moves);
}

static void audio_mixer_priority(int first)
{
    /* All guest threads share the prime core. The feeder has the audio priority there (audio_native.c producer_priority) and is always in
     * time; the mixer had none: posted three times and runnable, it did not get the core for 74-78 ms (realme RMX3851, 2026-12-24), as
     * long as the ring holds. BIOSHOCK_MIX_CORES: 0 no priority, 1 audio priority, 2 that and the fast cores beside the prime one,
     * 3 (default) as 1, aside only while a level loads or it starves. Loads with a gap on that phone: 0 and 1: 6 of 27, 2 and 3: 0 of 21. */
    static int mode = -1;
    static __thread uint64_t asked;
    if (mode < 0) { const char *env = getenv("BIOSHOCK_MIX_CORES"); mode = env && env[0] >= '0' && env[0] <= '3' ? env[0] - '0' : 3; }
    uint64_t now = void_monotonic_ns();
    if (mode == 3 && void_thread_id() != 260) {
        __atomic_store_n(&audio_mixer_tid, (int)gettid(), __ATOMIC_RELAXED);
        __atomic_store_n(&audio_begun_at, now, __ATOMIC_RELEASE);
        audio_rescue_start();
        audio_mixer_dodge(now);
    }
    if (!mode || void_thread_id() == 260 || (!first && now - asked < 1000000000ull)) return;   /* Android can lower it again */
    asked = now;
    int nice = getpriority(PRIO_PROCESS, 0);
    if (nice > -16 && setpriority(PRIO_PROCESS, 0, -16) && nice > -10) setpriority(PRIO_PROCESS, 0, -10);
    if (!first) return;
    if (mode == 2) void_guest_side_cores(1);
    void_log("[wasapi] mixer thread %u: mode %d, nice %d -> %d", void_thread_id(), mode, nice, getpriority(PRIO_PROCESS, 0));
}

static void audio_mixer_urgent(void)
{
    static __thread int marked;
    audio_mixer_priority(!marked);
    if (marked) return;
    marked = 1;
    const char *env = getenv("BIOSHOCK_MIX_URGENT");
    int on = !(env && env[0] == '0') && void_thread_id() != 260;
    if (on) void_machine_urgent(1);
    void_log("[wasapi] mixer thread %u, urgent turns %d", void_thread_id(), on);
}

void bioshock_wasapi_mix_begin(uint32_t state, uint32_t index)
{
    audio_mixer_urgent();
    if (state > UINT32_MAX - 0x4DCu || !void_vm_readable(state + 0x4C4u, 24)) return;
    uint32_t data = MEM32(state + 0x4C4u), ring = MEM32(state + 0x4C8u);
    uint32_t block = MEM32(state + 0x4CCu), count = MEM32(state + 0x4D0u);
    if (!data || !block || count < 2 || count > 64 || index >= count ||
        (uint64_t)block * count != ring) return;
    if (audio_mix.state != state || audio_mix.data != data || audio_mix.ring != ring ||
        audio_mix.block != block || audio_mix.count != count) {
        uint64_t identity = audio_mix.identity + 1u, serial = audio_mix.serial, done_at = audio_mix.done_at;
        memset(&audio_mix, 0, sizeof audio_mix);
        audio_mix.identity = identity; audio_mix.serial = serial; audio_mix.done_at = done_at;
        audio_mix.state = state; audio_mix.data = data; audio_mix.ring = ring;
        audio_mix.block = block; audio_mix.count = count;
    }
    audio_mix.begun[index] = ++audio_mix.serial;
    audio_mix.begun_at = void_monotonic_ns(); audio_mix.thread = void_thread_id();
    audio_mix.done[index] = 0;
}

void bioshock_wasapi_mix_end(uint32_t state, uint32_t index)
{
    if (state == audio_mix.state && index < audio_mix.count &&
        void_vm_readable(state + 0x4C4u, 24) &&
        MEM32(state + 0x4C4u) == audio_mix.data && MEM32(state + 0x4C8u) == audio_mix.ring &&
        MEM32(state + 0x4CCu) == audio_mix.block && MEM32(state + 0x4D0u) == audio_mix.count)
        audio_mix.done[index] = audio_mix.begun[index], audio_mix.done_at = void_monotonic_ns();
}

/* The mixer's job begins (seam at 0x10FFCC94), `index` is the block the feeder reads now. FMOD mixes from its write block up to there and
 * takes write block == read block as a full ring. After a job that came too late the ring is empty instead: everything mixed then lies
 * behind the reader, so a delay of a few ms more than the ring holds became one more silent lap (85 ms). 1 = the block at the read
 * position is an old one, played to its end a lap ago: mix the whole ring from there. BIOSHOCK_RING_REFILL=0: FMOD's own way. */
int bioshock_wasapi_ring_empty(uint32_t state, uint32_t index)
{
    static int on = -1;
    if (on < 0) { const char *env = getenv("BIOSHOCK_RING_REFILL"); on = !(env && env[0] == '0'); }
    if (!on || state != audio_mix.state || index >= audio_mix.count || !void_vm_readable(state + 0x4C4u, 24) ||
        MEM32(state + 0x4C4u) != audio_mix.data || MEM32(state + 0x4C8u) != audio_mix.ring ||
        MEM32(state + 0x4CCu) != audio_mix.block || MEM32(state + 0x4D0u) != audio_mix.count ||
        MEM32(state + 0x4D4u) / audio_mix.block != index) return 0;   /* the feeder went on meanwhile */
    if (!audio_mix.done[index] || audio_mix.done[index] != audio_mix.begun[index] || audio_mix.played[index] < audio_mix.done[index]) return 0;
    static unsigned refills;
    if (++refills <= 20 || !(refills % 100u)) void_log("[wasapi] ring empty at block %u: refilled at once (%u)", index, refills);
    return 1;
}

typedef struct {
    void_com_object com;
    uint32_t rate, channels, frames, data, playing;
    pcm_dump *dump;
    int16_t *batch;
    uint32_t batch_frames, batch_turns;
    uint64_t batch_pause;
    uint64_t fresh_blocks, silenced_frames;
    uint64_t mix_identity, mix_cutoff, retired[64], request_identity, request_version[2];
    uint32_t request_read;
    uint32_t fm_state, fm_data, fm_ring, fm_block, fm_read, fm_write;
    uint32_t checked_frames, silence_from, silence_to, summary_logs;
    uint64_t epoch, request_pause, batch_wait_ns, waits, wait_ns, max_wait_ns, timeouts, faded_frames;
    uint32_t summary_frames, fade_remaining, fade_gap;
    int16_t last_sample[2], fade_seed[2];
} audio_client;

/* Guest copies stay <= one DSP block. Only already-owned host PCM is batched.
 * Detach before releasing the VM: Stop/Reset/destruction cannot free an in-flight write. */
static void audio_batch_clear(audio_client *client)
{
    free(client->batch);
    client->batch = NULL;
    client->batch_frames = client->batch_turns = 0;
    client->fm_state = client->checked_frames = 0;
    client->fresh_blocks = 0;
    client->mix_identity = client->mix_cutoff = 0;
    memset(client->retired, 0, sizeof client->retired);
    ++client->epoch;
    client->batch_wait_ns = 0;
    client->fade_gap = 1; client->fade_remaining = 0;
    memset(client->last_sample, 0, sizeof client->last_sample);
    memset(client->fade_seed, 0, sizeof client->fade_seed);
}

/* A <=one-block request bounds a copy, not its freshness. Under contention
 * +4D8 publishes an entire job after intervening feeder passes. Explicit
 * write-begin/completion generations prove each block independently.
 * Pin one request's missing interval before the guest copy advances +4D4.
 * Only host-owned PCM is silenced: the guest ring/DSP state is untouched. */
static uint32_t audio_freshness(audio_client *client, uint32_t state, uint32_t frames)
{
    client->checked_frames = frames;
    client->silence_from = 0;
    client->silence_to = frames; /* Unknown geometry/startup fails closed. */
    if (state > UINT32_MAX - 0x4DCu || !void_vm_readable(state + 0x4C4u, 24)) {
        if (client->fm_state) audio_batch_clear(client);
        client->fm_state = 0; client->fresh_blocks = 0; return S_OK_;
    }
    uint32_t data = MEM32(state + 0x4C4u), ring = MEM32(state + 0x4C8u);
    uint32_t block = MEM32(state + 0x4CCu), count = MEM32(state + 0x4D0u);
    uint32_t read = MEM32(state + 0x4D4u), write = MEM32(state + 0x4D8u);
    if (!data || !block || count < 2 || count > 64 || (uint64_t)block * count != ring ||
        read >= ring || write >= ring || write % block) {
        if (client->fm_state) audio_batch_clear(client);
        client->fm_state = 0; client->fresh_blocks = 0; return S_OK_;
    }
    if (frames > block || frames > ring - block) {
        client->checked_frames = 0;
        return 0x88890006u; /* AUDCLNT_E_BUFFER_TOO_LARGE */
    }
    static unsigned ring_logs;
    if (ring_logs < 4) {
        ++ring_logs;
        void_log("[gen14] wasapi requested=%u fmod_ring=%u dsp=%ux%u full_lap=%u",
            frames, ring, block, count, frames >= ring);
    }
    if (client->fm_state && (client->fm_state != state || client->fm_data != data ||
        client->fm_ring != ring || client->fm_block != block || client->fm_read != read)) {
        audio_batch_clear(client); /* Source changes discard owned chunks and fade history too. */
        client->checked_frames = frames;
    }
    /* Bind before a producer exists too. Its globally monotonic serial fences
     * pre-binding/in-flight writes, without discarding later completed writes. */
    if (!client->fm_state) client->mix_cutoff = audio_mix.serial;
    int traced = audio_mix.state == state && audio_mix.data == data && audio_mix.ring == ring &&
                 audio_mix.block == block && audio_mix.count == count;
    client->fresh_blocks = 0;
    client->mix_identity = traced ? audio_mix.identity : 0;
    if (traced) {
        for (uint32_t i = 0; i < count; ++i)
            if (audio_mix.done[i] && audio_mix.done[i] == audio_mix.begun[i] &&
                audio_mix.done[i] > client->mix_cutoff && audio_mix.done[i] > client->retired[i])
                client->fresh_blocks |= UINT64_C(1) << i;
    }
    client->fm_state = state; client->fm_data = data; client->fm_ring = ring;
    client->fm_block = block; client->fm_write = write;
    client->fm_read = read; /* Observation only: repeated wait polls consume nothing. */
    uint32_t index = read / block, split = block - read % block;
    if (split > frames) split = frames;
    client->request_read = read; client->request_identity = traced ? audio_mix.identity : 0;
    client->request_version[0] = traced ? audio_mix.begun[index] : 0;
    client->request_version[1] = traced ? audio_mix.begun[(index + 1u) % count] : 0;
    int first = !!(client->fresh_blocks & (UINT64_C(1) << index));
    int second = frames == split || !!(client->fresh_blocks & (UINT64_C(1) << ((index + 1u) % count)));
    client->silence_from = first ? split : 0;
    client->silence_to = second ? split : frames;
    if (first && second) client->silence_from = client->silence_to = 0;
    return S_OK_;
}

static void audio_request_commit(audio_client *client, uint32_t frames)
{
    if (!client->fm_state) return;
    uint32_t read = client->fm_read, block = client->fm_block;
    if (frames >= block - read % block) {
        uint32_t index = read / block;
        client->fresh_blocks &= ~(UINT64_C(1) << index);
        /* Fence all writes begun before this pass, including an untraced source. */
        client->retired[index] = audio_mix.serial;
    }
    client->fm_read = (uint32_t)(((uint64_t)read + frames) % client->fm_ring);
}

/* A lifted CRT memcpy may yield too. Revoke a permission if its source was
 * rewritten before ReleaseBuffer owns the PCM; retire that ambiguous write. */
static void audio_copy_check(audio_client *client, uint32_t frames)
{
    if (client->checked_frames != frames || !client->fm_state) return;
    uint32_t index = client->request_read / client->fm_block;
    uint32_t split = client->fm_block - client->request_read % client->fm_block;
    if (split > frames) split = frames;
    int first = client->silence_from >= split, second = client->silence_to <= split;
    if (!client->silence_to) first = second = 1;
    int traced = client->request_identity && client->request_identity == audio_mix.identity;
    for (unsigned part = 0; part < 2; ++part) {
        if (part && frames == split) break;
        uint32_t at = (index + part) % (client->fm_ring / client->fm_block);
        if (!traced || audio_mix.begun[at] != client->request_version[part] ||
            audio_mix.done[at] != client->request_version[part]) {
            if (part) second = 0;
            else {
                first = 0;
                if (frames >= client->fm_block - client->request_read % client->fm_block)
                    client->retired[at] = audio_mix.serial;
            }
        }
    }
    client->silence_from = first ? split : 0;
    client->silence_to = second ? split : frames;
    if (first && second) client->silence_from = client->silence_to = 0;
}

/* No guest memory is polled without VM ownership. Pin both COM interfaces;
 * Stop/Reset may discard the batch while we sleep. The shared
 * batch budget includes reacquisition time; scheduling can exceed a deadline. */
static uint32_t audio_wait_freshness(audio_client *client, void_com_object *renderer, uint32_t state, uint32_t frames)
{
    if (client->silence_from == client->silence_to || !client->fm_state ||
        !client->playing || (void_audio_pause_state() & 1u)) return S_OK_;
    if (client->batch_wait_ns >= AUDIO_WAIT_NS) { ++client->timeouts; return S_OK_; }
    uint64_t epoch = client->epoch, pause = void_audio_pause_state();
    uint64_t spent = client->batch_wait_ns, start = void_monotonic_ns(), elapsed = 0;
    uint32_t data = client->fm_data, ring = client->fm_ring, block = client->fm_block, read = client->fm_read;
    uint32_t result = S_OK_;
    int pause_cancelled = 0;
    void_com_addref(&client->com);
    void_com_addref(renderer);
    ++client->waits;
    for (unsigned poll = 0; poll < 16 && elapsed < AUDIO_WAIT_NS - spent; ++poll) {
        uint64_t left = AUDIO_WAIT_NS - spent - elapsed;
        struct timespec nap = {0, (long)(left < AUDIO_POLL_NS ? left : AUDIO_POLL_NS)};
        void_blocking_begin();
        nanosleep(&nap, NULL); /* EINTR is rechecked, never retried without a budget check. */
        void_blocking_end();
        elapsed = void_monotonic_ns() - start;
        if (client->epoch != epoch || !client->playing || client->com.refs == 1 || renderer->refs == 1) {
            if (client->epoch == epoch) audio_batch_clear(client);
            result = 0x88890004u; break; /* AUDCLNT_E_DEVICE_INVALIDATED */
        }
        if (!void_vm_readable(state + 0x4C4u, 24) ||
            MEM32(state + 0x4C4u) != data || MEM32(state + 0x4C8u) != ring ||
            MEM32(state + 0x4CCu) != block || MEM32(state + 0x4D0u) != ring / block ||
            MEM32(state + 0x4D4u) != read) {
            audio_batch_clear(client);
            result = 0x88890004u; break;
        }
        if (void_audio_pause_state() != pause) {
            /* Keep FMOD's feeder alive on Android pause: return its buffer,
             * but the saved pause token makes ReleaseBuffer drop this turn. */
            audio_batch_clear(client); pause_cancelled = 1; break;
        }
        result = audio_freshness(client, state, frames);
        if (result != S_OK_ || client->silence_from == client->silence_to) break;
    }
    client->wait_ns += elapsed;
    if (elapsed > client->max_wait_ns) client->max_wait_ns = elapsed;
    if (client->epoch == epoch) client->batch_wait_ns = spent + elapsed;
    if (result != S_OK_) client->checked_frames = 0;
    else if (!pause_cancelled && client->silence_to > client->silence_from) ++client->timeouts;
    void_com_release(renderer); /* Caller dropped its interface: cancel before releasing either pin. */
    void_com_release(&client->com); /* May destroy it; no client access on an error exit. */
    return result;
}

/* Conceal only from owned output history, never from unproven guest PCM.
 * A short gap crossfades from its unfinished ramp instead of jumping to zero.
 * State crosses batch boundaries; no lookahead or extra output latency. */
static void audio_fade(audio_client *client, int16_t *stereo, uint32_t frames, uint32_t from, uint32_t to)
{
    if (from == to && !client->fade_gap && !client->fade_remaining) {
        client->last_sample[0] = stereo[(frames - 1u) * 2u];
        client->last_sample[1] = stereo[(frames - 1u) * 2u + 1u];
        return;
    }
    for (uint32_t i = 0; i < frames; ++i) {
        uint32_t gap = i >= from && i < to;
        if (gap != client->fade_gap) {
            client->fade_gap = gap; client->fade_remaining = AUDIO_FADE_FRAMES;
            memcpy(client->fade_seed, client->last_sample, sizeof client->fade_seed);
        }
        if (client->fade_remaining) {
            uint32_t remain = --client->fade_remaining;
            for (unsigned c = 0; c < 2; ++c) {
                int32_t value = (int32_t)client->fade_seed[c] * (int32_t)remain;
                if (!gap) value += (int32_t)stereo[i * 2u + c] * (int32_t)(AUDIO_FADE_FRAMES - remain);
                stereo[i * 2u + c] = (int16_t)(value / (int32_t)AUDIO_FADE_FRAMES);
            }
            ++client->faded_frames;
        } else if (gap) stereo[i * 2u] = stereo[i * 2u + 1u] = 0;
        memcpy(client->last_sample, stereo + i * 2u, sizeof client->last_sample);
    }
}

/* One line when a gap begins (is the mixer inside a block or has it not been called?) and one when it ends; at most 60 gaps. */
static void audio_gap_report(uint32_t silent)
{
    static uint64_t since, total, last;
    static unsigned gaps;
    static uint64_t turns[10]; static unsigned turn;
    uint64_t now = void_monotonic_ns(), before = now - last;   /* the feeder's own pause before this block */
    last = now; turns[turn++ % 10u] = now;
    if (!silent == !since) { total += silent; return; }
    if (silent) {
        since = now; total = silent;
        if (++gaps <= 60) void_log("[wasapi] gap %u begins: the mixer (thread %u) began its last block %.1f ms ago, finished one %.1f ms ago; feeder %u came back after %.1f ms", gaps, audio_mix.thread,
            (double)(now - audio_mix.begun_at) / 1e6, (double)(now - audio_mix.done_at) / 1e6, void_thread_id(), (double)before / 1e6);
        if (gaps > 60) return;
        /* The mixer's semaphore (FMOD's own, 10FD8847 / 10FD8898): the feeder posts it after every block. */
        uint32_t slot = audio_mix.state ? audio_mix.state + 0x4B4u : 0, sem = slot && void_vm_readable(slot, 4) ? MEM32(slot) : 0;
        uint32_t count = sem && void_vm_readable(sem + 44u, 4) ? MEM32(sem + 44u) : 0;
        char ages[120]; int used = 0; ages[0] = 0;
        for (unsigned i = 2; i <= 10u && i <= turn; ++i) used += snprintf(ages + used, sizeof ages - (size_t)used, " %.0f", (double)(now - turns[(turn - i) % 10u]) / 1e6);
        if (count && void_vm_readable(count, 16)) void_log("[wasapi] gap: semaphore count %u waiters %u max %u; read %u write %u; feeder turns, ms ago:%s", MEM32(count + 8u), MEM32(count + 4u),
            MEM32(count + 12u), MEM32(audio_mix.state + 0x4D4u), MEM32(audio_mix.state + 0x4D8u), ages);
        void_log_thread_wait("[wasapi] gap: mixer", audio_mix.thread);
        return;
    }
    if (gaps <= 60) void_log("[wasapi] gap %u ends: %llu frames, %.1f ms", gaps, (unsigned long long)total, (double)(now - since) / 1e6);
    since = 0;
}

static void audio_freshness_summary(audio_client *client, uint32_t frames)
{
    client->summary_frames += frames;
    if ((client->waits || client->silenced_frames || client->faded_frames) &&
        (client->summary_logs < 4 || client->summary_frames >= 480000u)) {
        ++client->summary_logs; client->summary_frames = 0;
        void_log("[wasapi] freshness missing=%llu waits=%llu wait_ns=%llu max_wait_ns=%llu timeouts=%llu faded_frames=%llu ring=%u block=%u",
            (unsigned long long)client->silenced_frames, (unsigned long long)client->waits,
            (unsigned long long)client->wait_ns, (unsigned long long)client->max_wait_ns,
            (unsigned long long)client->timeouts, (unsigned long long)client->faded_frames,
            client->fm_ring, client->fm_block);
    }
}

static void audio_destroy(void_com_object *object)
{
    audio_client *client = (audio_client *)object;
    audio_batch_clear(client);
    pcm_dump_stop(&client->dump);
    if (client->data) void_gfree(client->data);
    free(client);
}

COM_METHOD(ac, QueryInterface, 3) { return unknown_query(THIS_, ARG(1), ARG(2), IID_IAudioClient); }
COM_METHOD(ac, AddRef, 1) { return void_com_addref((void_com_object *)void_com_host(THIS_)); }
COM_METHOD(ac, Release, 1) { return void_com_release((void_com_object *)void_com_host(THIS_)); }
COM_METHOD(ac, Initialize, 9)
{
    audio_client *client = (audio_client *)void_com_host(THIS_);
    uint32_t format = ARG(7);
    void_log("[wasapi] Initialize share=%u flags=%08X format=%08X", ARG(1), ARG(2), format);
    if (!format || !void_vm_readable(format, 18)) return E_POINTER_;
    uint32_t tag = MEM16(format), channels = MEM16(format + 2), rate = MEM32(format + 4), bits = MEM16(format + 14);
    if ((tag != 1 && tag != 0xFFFEu) || !channels || channels > 2 || bits != 16 || rate < 8000 || rate > 96000)
        return 0x80070057u;
    client->channels = channels;
    client->rate = rate;
    /* The 10 ms auto-reset timer coalesces missed ticks. Allow 20 ms of PCM
     * per turn to catch up, paced by the synchronous AAudio write. BS2's
     * 1024 x 4 FMOD ring needs a transfer at most ring minus one block (3072)
     * for safe wrapping; at most one block also bounds refill per signal. */
    client->frames = 960;
    const char *forced = getenv("BIOSHOCK_WASAPI_BUFFER_FRAMES");
    if (forced && *forced) {
        char *end;
        unsigned long value = strtoul(forced, &end, 10);
        if (*forced >= '0' && *forced <= '9' && !*end && value >= 960u)
            client->frames = value > 1024u ? 1024u : (uint32_t)value;
    }
    void_log("[gen14] wasapi rate=%u channels=%u bits=%u transfer=%u sink_rate=48000 (960..1024)",
             rate, channels, bits, client->frames);
    if (!client->data) client->data = void_galloc(client->frames * channels * 2u);
    return client->data ? S_OK_ : E_OUTOFMEMORY_;
}
COM_METHOD(ac, GetBufferSize, 2) { MEM32(ARG(1)) = ((audio_client *)void_com_host(THIS_))->frames; return S_OK_; }
COM_METHOD(ac, GetStreamLatency, 2) { if (!ARG(1)) return E_POINTER_; MEM32(ARG(1)) = 100000; MEM32(ARG(1) + 4) = 0; return S_OK_; }
COM_METHOD(ac, GetCurrentPadding, 2) { MEM32(ARG(1)) = 0; return S_OK_; }
COM_METHOD(ac, IsFormatSupported, 4)
{
    uint32_t format = ARG(2);
    void_log("[wasapi] IsFormatSupported share=%u format=%08X", ARG(1), format);
    if (!format || !void_vm_readable(format, 18)) return E_POINTER_;
    uint32_t tag = MEM16(format), channels = MEM16(format + 2), rate = MEM32(format + 4), bits = MEM16(format + 14);
    int valid = (tag == 1 || tag == 0xFFFEu) && channels >= 1 && channels <= 2 && bits == 16 && rate >= 8000 && rate <= 96000;
    if (valid) { if (ARG(3)) MEM32(ARG(3)) = 0; return S_OK_; }
    if (!ARG(1) && ARG(3)) {
        uint32_t format = void_galloc(18);
        if (!format) return E_OUTOFMEMORY_;
        memset(GPTR(format), 0, 18);
        MEM16(format) = 1; MEM16(format + 2) = 2;
        MEM32(format + 4) = 48000; MEM32(format + 8) = 192000;
        MEM16(format + 12) = 4; MEM16(format + 14) = 16;
        MEM32(ARG(3)) = format;
        return S_FALSE_;
    }
    return 0x88890008u; /* AUDCLNT_E_UNSUPPORTED_FORMAT */
}
COM_METHOD(ac, GetMixFormat, 2)
{
    if (!ARG(1) || !void_vm_writable(ARG(1), 4)) return E_POINTER_;
    uint32_t out = void_galloc(18);
    if (!out) return E_OUTOFMEMORY_;
    memset(GPTR(out), 0, 18);
    MEM16(out) = 1;
    MEM16(out + 2) = 2;
    MEM32(out + 4) = 48000;
    MEM32(out + 8) = 192000;
    MEM16(out + 12) = 4;
    MEM16(out + 14) = 16;
    MEM32(ARG(1)) = out;
    return S_OK_;
}
COM_METHOD(ac, GetDevicePeriod, 3)
{
    if (ARG(1)) { MEM32(ARG(1)) = 100000; MEM32(ARG(1) + 4) = 0; }
    if (ARG(2)) { MEM32(ARG(2)) = 30000; MEM32(ARG(2) + 4) = 0; }
    return S_OK_;
}
COM_METHOD(ac, Start, 1)
{
    audio_client *client = (audio_client *)void_com_host(THIS_);
    if (!client->playing) { audio_batch_clear(client); client->dump = pcm_dump_start(); }
    client->playing = 1;
    return S_OK_;
}
COM_METHOD(ac, Stop, 1)
{
    audio_client *client = (audio_client *)void_com_host(THIS_);
    client->playing = 0;
    audio_batch_clear(client);
    pcm_dump_stop(&client->dump);
    return S_OK_;
}
COM_METHOD(ac, Reset, 1)
{
    audio_client *client = (audio_client *)void_com_host(THIS_);
    client->playing = 0;
    audio_batch_clear(client);
    pcm_dump_stop(&client->dump);
    return S_OK_;
}
COM_METHOD(ac, SetEventHandle, 2) { return S_OK_; }
COM_METHOD(ac, GetService, 3)
{
    extern uint32_t bioshock_wasapi_render_create(audio_client *client);
    if (!ARG(2)) return E_POINTER_;
    if (!void_guid_equal(ARG(1), IID_IAudioRenderClient)) { MEM32(ARG(2)) = 0; return E_NOINTERFACE_; }
    MEM32(ARG(2)) = bioshock_wasapi_render_create((audio_client *)void_com_host(THIS_));
    return MEM32(ARG(2)) ? S_OK_ : E_OUTOFMEMORY_;
}
static const void_fn ac_methods[] = {
    ac_QueryInterface, ac_AddRef, ac_Release, ac_Initialize, ac_GetBufferSize, ac_GetStreamLatency,
    ac_GetCurrentPadding, ac_IsFormatSupported, ac_GetMixFormat, ac_GetDevicePeriod,
    ac_Start, ac_Stop, ac_Reset, ac_SetEventHandle, ac_GetService,
};
_Static_assert(sizeof ac_methods / sizeof ac_methods[0] == 15, "Windows SDK ac vtable size");
static void_com_class ac_class = { "IAudioClient", 15, ac_methods, 0 };
static uint32_t audio_client_create(void)
{
    audio_client *client = (audio_client *)calloc(1, sizeof *client);
    if (!client) return 0;
    uint32_t guest = void_com_wrap(&client->com, &ac_class, 0);
    client->com.destroy = audio_destroy;
    return guest;
}

/* ----------------------------------------------------------- render client */
/* The FMOD output state of the GetBuffer call that this thread makes next (seam at 0x10FFC1AB). The guest registers of
 * the caller are not published at an indirect call, so g_esi serves only callers without the seam (the host test). */
static __thread uint32_t feeder_state;
void bioshock_wasapi_feeder(uint32_t state) { feeder_state = state; }

typedef struct { void_com_object com; audio_client *client; } render_client;
COM_METHOD(rc, QueryInterface, 3) { return unknown_query(THIS_, ARG(1), ARG(2), IID_IAudioRenderClient); }
COM_METHOD(rc, AddRef, 1) { return void_com_addref((void_com_object *)void_com_host(THIS_)); }
COM_METHOD(rc, Release, 1) { return void_com_release((void_com_object *)void_com_host(THIS_)); }
COM_METHOD(rc, GetBuffer, 3)
{
    render_client *render = (render_client *)void_com_host(THIS_);
    audio_client *client = render->client;
    uint64_t pause = void_audio_pause_state();
    if (pause != client->batch_pause) { audio_batch_clear(client); client->batch_pause = pause; }
    client->request_pause = pause;
    client->checked_frames = 0;
    if (!ARG(2) || !client->data) return E_POINTER_;
    uint32_t frames = ARG(1);
    if (frames > client->frames) return 0x88890006u; /* AUDCLNT_E_BUFFER_TOO_LARGE */
    if (!frames) return 0x80070057u;
    uint32_t out = ARG(2), state = feeder_state ? feeder_state : g_esi;
    feeder_state = 0;
    uint32_t result = audio_freshness(client, state, frames);
    if (result != S_OK_) return result;
    MEM32(out) = 0;
    result = audio_wait_freshness(client, &render->com, state, frames);
    if (result != S_OK_) return result;
    audio_request_commit(client, frames);
    MEM32(out) = client->data;
    return S_OK_;
}
COM_METHOD(rc, ReleaseBuffer, 3)
{
    render_client *render = (render_client *)void_com_host(THIS_);
    audio_client *client = render->client;
    if (!client->playing || !ARG(1)) return S_OK_;
    uint32_t frames = ARG(1) > client->frames ? client->frames : ARG(1);
    uint64_t pause = void_audio_pause_state();
    if (client->request_pause != pause) {
        audio_batch_clear(client); client->batch_pause = pause; return S_OK_;
    }
    if (pause != client->batch_pause || (pause & 1u)) audio_batch_clear(client);
    client->batch_pause = pause;
    if (pause & 1u) return S_OK_;
    if (client->fm_state && (!void_vm_readable(client->fm_state + 0x4C4u, 24) ||
        MEM32(client->fm_state + 0x4C4u) != client->fm_data ||
        MEM32(client->fm_state + 0x4C8u) != client->fm_ring ||
        MEM32(client->fm_state + 0x4CCu) != client->fm_block ||
        MEM32(client->fm_state + 0x4D4u) != client->fm_read)) {
        audio_batch_clear(client); return S_OK_;
    }
    audio_copy_check(client, frames);
    if (client->fm_state && client->checked_frames == frames && client->request_identity && client->request_identity == audio_mix.identity &&
        frames >= client->fm_block - client->request_read % client->fm_block)   /* the guest has advanced +4D4 (checked above) */
        audio_mix.played[client->request_read / client->fm_block] = client->retired[client->request_read / client->fm_block];
    if (!client->batch) {
        client->batch = malloc((size_t)client->frames * 3u * 2u * sizeof *client->batch);
        if (!client->batch) return E_OUTOFMEMORY_;
    }
    int16_t *stereo = client->batch + client->batch_frames * 2u;
    if (ARG(2) & 2u) memset(stereo, 0, (size_t)frames * 2 * sizeof *stereo); /* SILENT */
    else if (client->channels == 2) memcpy(stereo, GPTR(client->data), (size_t)frames * 2 * sizeof *stereo);
    else for (uint32_t i = 0; i < frames; ++i)
        stereo[2 * i] = stereo[2 * i + 1] = (int16_t)MEM16(client->data + 2u * i);
    uint32_t from = client->checked_frames == frames ? client->silence_from : 0;
    uint32_t to = client->checked_frames == frames ? client->silence_to : frames;
    if (ARG(2) & 2u) {
        /* An explicit WASAPI SILENT buffer remains exact digital silence. */
        memset(client->last_sample, 0, sizeof client->last_sample);
        memset(client->fade_seed, 0, sizeof client->fade_seed);
        client->fade_gap = client->fade_remaining = 0;
    } else {
        client->silenced_frames += to - from;
        audio_gap_report(to - from);
        audio_fade(client, stereo, frames, from, to);
    }
    client->checked_frames = 0;
    client->batch_frames += frames;
    if (++client->batch_turns < 3u) return S_OK_;
    frames = client->batch_frames;
    stereo = client->batch;
    client->batch = NULL;
    client->batch_frames = client->batch_turns = 0;
    client->batch_wait_ns = 0;
    audio_freshness_summary(client, frames);
    /* AAudio's synchronous sink can wait for hardware. The guest PCM must be
     * copied first, then the main thread may run while this host write sleeps. */
    pcm_dump_submit(client->dump, stereo, frames);
    void_blocking_begin();
    void_audio_output(stereo, frames);
    void_blocking_end();
    free(stereo);
    return S_OK_;
}
static const void_fn rc_methods[] = { rc_QueryInterface, rc_AddRef, rc_Release, rc_GetBuffer, rc_ReleaseBuffer };
_Static_assert(sizeof rc_methods / sizeof rc_methods[0] == 5, "Windows SDK rc vtable size");
static void_com_class rc_class = { "IAudioRenderClient", 5, rc_methods, 0 };
static void render_destroy(void_com_object *object)
{
    render_client *render = (render_client *)object;
    void_com_release(&render->client->com);
    free(render);
}
uint32_t bioshock_wasapi_render_create(audio_client *client)
{
    render_client *render = (render_client *)calloc(1, sizeof *render);
    if (!render) return 0;
    render->client = client;
    void_com_addref(&client->com);
    uint32_t guest = void_com_wrap(&render->com, &rc_class, 0);
    render->com.destroy = render_destroy;
    return guest;
}

/* ---------------------------------------------------------------- endpoint */
/* IMMEndpoint is a separate COM view: slot 3 is GetDataFlow, not Activate. */
typedef struct { void_com_object com; void_com_object *device; } endpoint_view;
COM_METHOD(ep, QueryInterface, 3)
{
    if (!ARG(2)) return E_POINTER_;
    endpoint_view *v = void_com_host(THIS_);
    if (void_guid_equal(ARG(1), IID_IUnknown_WASAPI) || void_guid_equal(ARG(1), IID_IMMDevice)) {
        void_com_addref(v->device); MEM32(ARG(2)) = v->device->guest; return S_OK_;
    }
    return unknown_query(THIS_, ARG(1), ARG(2), IID_IMMEndpoint);
}
COM_METHOD(ep, AddRef, 1) { return void_com_addref(void_com_host(THIS_)); }
COM_METHOD(ep, Release, 1) { return void_com_release(void_com_host(THIS_)); }
COM_METHOD(ep, GetDataFlow, 2) { if (!ARG(1)) return E_POINTER_; MEM32(ARG(1)) = 0; return S_OK_; }
static const void_fn ep_methods[] = {ep_QueryInterface, ep_AddRef, ep_Release, ep_GetDataFlow};
_Static_assert(sizeof ep_methods / sizeof ep_methods[0] == 4, "Windows SDK ep vtable size");
static void_com_class ep_class = {"IMMEndpoint", 4, ep_methods, 0};
static void endpoint_destroy(void_com_object *object)
{
    endpoint_view *v = (endpoint_view *)object;
    void_com_release(v->device); free(v);
}
COM_METHOD(md, QueryInterface, 3)
{
    if (!ARG(2)) return E_POINTER_;
    if (void_guid_equal(ARG(1), IID_IMMEndpoint)) {
        endpoint_view *v = calloc(1, sizeof *v);
        if (!v) { MEM32(ARG(2)) = 0; return E_OUTOFMEMORY_; }
        v->device = void_com_host(THIS_); void_com_addref(v->device);
        MEM32(ARG(2)) = void_com_wrap(&v->com, &ep_class, 0);
        v->com.destroy = endpoint_destroy;
        return S_OK_;
    }
    return unknown_query(THIS_, ARG(1), ARG(2), IID_IMMDevice);
}
COM_METHOD(md, AddRef, 1) { return void_com_addref((void_com_object *)void_com_host(THIS_)); }
COM_METHOD(md, Release, 1) { return void_com_release((void_com_object *)void_com_host(THIS_)); }
COM_METHOD(md, Activate, 5)
{
    void_log("[wasapi] IMMDevice::Activate out=%08X", ARG(4));
    if (!ARG(4)) return E_POINTER_;
    if (!void_guid_equal(ARG(1), IID_IAudioClient)) { MEM32(ARG(4)) = 0; return E_NOINTERFACE_; }
    MEM32(ARG(4)) = audio_client_create();
    void_log("[wasapi] IAudioClient=%08X", MEM32(ARG(4)));
    return MEM32(ARG(4)) ? S_OK_ : E_OUTOFMEMORY_;
}
COM_METHOD(md, OpenPropertyStore, 3)
{
    void_log("[wasapi] OpenPropertyStore out=%08X", ARG(2));
    if (!ARG(2)) return E_POINTER_;
    MEM32(ARG(2)) = property_create();
    return MEM32(ARG(2)) ? S_OK_ : E_OUTOFMEMORY_;
}
COM_METHOD(md, GetId, 2)
{
    if (!ARG(1)) return E_POINTER_;
    MEM32(ARG(1)) = make_task_string("default");
    return MEM32(ARG(1)) ? S_OK_ : E_OUTOFMEMORY_;
}
COM_METHOD(md, GetState, 2) { MEM32(ARG(1)) = 1; return S_OK_; }
static const void_fn md_methods[] = { md_QueryInterface, md_AddRef, md_Release, md_Activate, md_OpenPropertyStore, md_GetId, md_GetState };
_Static_assert(sizeof md_methods / sizeof md_methods[0] == 7, "Windows SDK md vtable size");
static void_com_class md_class = { "IMMDevice", 7, md_methods, 0 };
uint32_t bioshock_wasapi_device_create(void)
{
    void_com_object *object = (void_com_object *)calloc(1, sizeof *object);
    return object ? void_com_wrap(object, &md_class, 0) : 0;
}

WINAPI_EXPORT("ole32.dll", CoSetProxyBlanket, 8) { return S_OK_; }
WINAPI_EXPORT("ole32.dll", PropVariantClear, 1)
{
    uint32_t variant = ARG(0);
    if (!variant || !void_vm_readable(variant, 16)) return E_POINTER_;
    if (MEM16(variant) == 8 && MEM32(variant + 8)) {
        uint32_t bstr = MEM32(variant + 8);
        if (bstr >= 4) void_heap_free(void_process_heap(), bstr - 4);
    }
    if (MEM16(variant) == 31 && MEM32(variant + 8)) void_gfree(MEM32(variant + 8));
    memset(GPTR(variant), 0, 16);
    return S_OK_;
}

/* Observe UEngine::InitAudio without overriding its result or the guest call. */
void void_bs2_audio_init_probe(uint32_t value, int after)
{
    uint32_t engine = MEM32(0x1183F600u);
    uint32_t audio = engine && void_vm_readable(engine, 0x4c) ? MEM32(engine + 0x48) : 0;
    void_log("[bs2-audio] Init %s=%08X engine=%08X audio=%08X", after ? "result" : "target", value, engine, audio);
}
