/* Surface lifecycle and ordinary Win32 input; no game addresses are patched here. */
#ifdef UT3_ANDROID_APP
#define _GNU_SOURCE
#include "host.h"
#include "input.h"
#include "../render10/r10.h"
#include <aaudio/AAudio.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <errno.h>
#include <dlfcn.h>
#include <jni.h>
#include <android/asset_manager_jni.h>
#include <limits.h>
#include <time.h>
#include <sys/stat.h>
#include <unistd.h>

int ut3_game_main(const char *, const char *, const char *, int);
static ANativeWindow *window;
static pthread_mutex_t window_lock = PTHREAD_MUTEX_INITIALIZER;
static void update_guest_clock(void);
static pthread_cond_t window_cond;      /* on the monotonic clock: nativeSurface waits at most a second for the renderer */
__attribute__((constructor)) static void window_cond_init(void)
{
    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&window_cond, &attr);
    pthread_condattr_destroy(&attr);
}
static uint32_t window_serial, window_acked;
static int display_width, display_height, game_started;
static float selected_fps = 60;
static int benchmark_start;
static int game_result = INT_MIN, frame_ready;
static uint64_t pause_state;
static float pointer_remainder_x, pointer_remainder_y;
static char game_dir[1024], data_dir[1024], image_dir[1024];
#ifdef BS2_PGO_GENERATE
/* Combat perf step 4 (QA, --pgo-gen builds only): no compiler-rt startup/exit
 * file; a thread rewrites <profile>/bs2-pgo.profraw with the cumulative
 * counters every BIOSHOCK_PGO_DUMP_SEC seconds (default 20), so the last
 * dump before the run's force-stop is the training profile. */
#include <pthread.h>
int __llvm_profile_runtime = 0;
extern void __llvm_profile_set_filename(const char *);
extern int __llvm_profile_write_file(void);
__attribute__((no_profile_instrument_function))
static void *bs2_pgo_dump_thread(void *unused)
{
    (void)unused;
    const char *env = getenv("BIOSHOCK_PGO_DUMP_SEC");
    int period = env ? atoi(env) : 20;
    if (period < 5) period = 20;
    char path[1200], tmp[1210];
    snprintf(path, sizeof path, "%s/bs2-pgo.profraw", data_dir);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    __llvm_profile_set_filename(tmp);       /* written whole, then renamed: a force-stop never leaves a torn file */
    for (unsigned n = 1;; ++n) {
        sleep((unsigned)period);
        int error = __llvm_profile_write_file();
        struct stat st;
        long long size = !error && !stat(tmp, &st) ? (long long)st.st_size : -1;
        if (size > 0 && rename(tmp, path)) error = -2;
        void_log("[pgo] dump %u %s error=%d size=%lld", n, path, error, size);
    }
    return NULL;
}
#endif
static JavaVM *crypto_vm;
static jclass crypto_class;
static jmethodID crypto_transform, crypto_adapter_mac;
static jclass settings_class;
static jmethodID settings_callback;
extern void ut3_openal_pause(int paused) __attribute__((weak));
extern void r10_gles_journal_pause(void) __attribute__((weak));
extern void ut3_openal_log_stats(void) __attribute__((weak));
extern void ut3_adpf_cancel(int blocked);
extern void ut3_adpf_thread_close(void);
/* Defined in render10. Weak so a host fixture that does not link DXGI still builds. */
extern int r10_scene_base_size(uint32_t w, uint32_t h, uint32_t base[2]) __attribute__((weak));
extern void ut3_adpf_set_target(float fps);
extern void d3d_gl_set_frame_limit(float fps) __attribute__((weak));

static int crypto_exception(JNIEnv *env)
{
    if (!(*env)->ExceptionCheck(env)) return 0;
    (*env)->ExceptionClear(env);
    return 1;
}

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM *vm, void *reserved)
{
    (void)reserved;
    JNIEnv *env = NULL;
    if ((*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6) != JNI_OK) return JNI_ERR;
    jclass local = (*env)->FindClass(env, "org/bioshock2/port/PortCrypto");
    int failed = crypto_exception(env);
    if (!local || failed) return JNI_ERR;
    crypto_class = (jclass)(*env)->NewGlobalRef(env, local);
    (*env)->DeleteLocalRef(env, local);
    failed = crypto_exception(env);
    if (!crypto_class || failed) return JNI_ERR;
    crypto_transform = (*env)->GetStaticMethodID(env, crypto_class, "transform", "(Z[B[B[B)[[B");
    failed = crypto_exception(env);
    if (!failed && crypto_transform)
        crypto_adapter_mac = (*env)->GetStaticMethodID(env, crypto_class, "getAdapterMacHex", "()Ljava/lang/String;");
    failed |= crypto_exception(env);
    if (!crypto_transform || !crypto_adapter_mac || failed) {
        (*env)->DeleteGlobalRef(env, crypto_class); crypto_class = NULL;
        return JNI_ERR;
    }
    crypto_vm = vm;
    return JNI_VERSION_1_6;
}

JNIEXPORT void JNICALL JNI_OnUnload(JavaVM *vm, void *reserved)
{
    (void)reserved;
    JNIEnv *env = NULL;
    if ((*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6) == JNI_OK) {
        if (crypto_class) (*env)->DeleteGlobalRef(env, crypto_class);
        if (settings_class) (*env)->DeleteGlobalRef(env, settings_class);
    }
    settings_class = NULL; settings_callback = NULL;
    crypto_class = NULL; crypto_vm = NULL;
}

int void_android_port_setting(const char *key, const char *value, char *out, size_t cap)
{
    if (!out || !cap) return EINVAL;
    out[0] = 0;
    if (!key || strnlen(key, 65) > 64 || (value && strnlen(value, 129) > 128)) return EINVAL;
    if (!crypto_vm || !settings_class || !settings_callback) return ENOSYS;
    JNIEnv *env = NULL;
    int attached = 0, error = EINVAL;
    jint status = (*crypto_vm)->GetEnv(crypto_vm, (void **)&env, JNI_VERSION_1_6);
    if (status == JNI_EDETACHED) {
        if ((*crypto_vm)->AttachCurrentThread(crypto_vm, &env, NULL) != JNI_OK) return EIO;
        attached = 1;
    } else if (status != JNI_OK) return EIO;
    jstring name = (*env)->NewStringUTF(env, key), input = NULL, result = NULL;
    if (!name || crypto_exception(env)) { error = ENOMEM; goto cleanup; }
    if (value) {
        input = (*env)->NewStringUTF(env, value);
        if (!input || crypto_exception(env)) { error = ENOMEM; goto cleanup; }
    }
    result = (jstring)(*env)->CallStaticObjectMethod(env, settings_class, settings_callback, name, input);
    if (crypto_exception(env) || !result) goto cleanup;
    const char *text = (*env)->GetStringUTFChars(env, result, NULL);
    if (!text || crypto_exception(env)) { error = ENOMEM; goto cleanup; }
    size_t bytes = strlen(text);
    if (bytes >= cap) error = EOVERFLOW;
    else { memcpy(out, text, bytes + 1); error = 0; }
    (*env)->ReleaseStringUTFChars(env, result, text);
cleanup:
    if (result) (*env)->DeleteLocalRef(env, result);
    if (input) (*env)->DeleteLocalRef(env, input);
    if (name) (*env)->DeleteLocalRef(env, name);
    crypto_exception(env);
    if (attached) (*crypto_vm)->DetachCurrentThread(crypto_vm);
    return error;
}

static void crypto_wipe_array(JNIEnv *env, jbyteArray array)
{
    static const jbyte zeros[4096];
    if (!array) return;
    jsize size = (*env)->GetArrayLength(env, array);
    if (crypto_exception(env)) return;
    for (jsize offset = 0; offset < size;) {
        jsize count = size - offset < (jsize)sizeof zeros ? size - offset : (jsize)sizeof zeros;
        (*env)->SetByteArrayRegion(env, array, offset, count, zeros);
        if (crypto_exception(env)) return;
        offset += count;
    }
}

/* crypt32.c has already copied all guest inputs and released the machine.
 * Only native heap arrays cross this JNI boundary. Never enter the VM here. */
int void_android_crypt(int protect, const uint8_t *input, uint32_t input_bytes,
    const uint8_t *entropy, uint32_t entropy_bytes, const uint8_t *description, uint32_t description_bytes,
    uint8_t **output, uint32_t *output_bytes, uint8_t **output_description, uint32_t *output_description_bytes)
{
    if (!crypto_vm || !crypto_class || !crypto_transform) return 50;
    if (input_bytes > (1u << 20) || entropy_bytes > (1u << 20) || description_bytes > 8192u) return 87;
    *output = NULL; *output_description = NULL; *output_bytes = *output_description_bytes = 0;
    JNIEnv *env = NULL; int attached = 0, error = 13;
    jint status = (*crypto_vm)->GetEnv(crypto_vm, (void **)&env, JNI_VERSION_1_6);
    if (status == JNI_EDETACHED) {
        if ((*crypto_vm)->AttachCurrentThread(crypto_vm, &env, NULL) != JNI_OK) return 31;
        attached = 1;
    } else if (status != JNI_OK) return 31;
    jbyteArray arrays[3] = {NULL, NULL, NULL}, result_data = NULL, result_description = NULL;
    jobjectArray result = NULL;
    uint8_t *data = NULL, *descr = NULL;
    uint32_t sizes[3] = {input_bytes, entropy_bytes, description_bytes};
    const uint8_t *sources[3] = {input, entropy, description};
    for (int i = 0; i < 3; ++i) {
        arrays[i] = (*env)->NewByteArray(env, (jsize)sizes[i]);
        if (!arrays[i] || crypto_exception(env)) { error = 8; goto cleanup; }
        if (sizes[i]) (*env)->SetByteArrayRegion(env, arrays[i], 0, (jsize)sizes[i], (const jbyte *)sources[i]);
        if (crypto_exception(env)) goto cleanup;
    }
    result = (jobjectArray)(*env)->CallStaticObjectMethod(env, crypto_class, crypto_transform,
        protect ? JNI_TRUE : JNI_FALSE, arrays[0], arrays[1], arrays[2]);
    if (crypto_exception(env) || !result || (*env)->GetArrayLength(env, result) != 2) goto cleanup;
    result_data = (jbyteArray)(*env)->GetObjectArrayElement(env, result, 0);
    if (crypto_exception(env) || !result_data) goto cleanup;
    result_description = (jbyteArray)(*env)->GetObjectArrayElement(env, result, 1);
    if (crypto_exception(env) || !result_data || !result_description) goto cleanup;
    jsize size = (*env)->GetArrayLength(env, result_data), descr_size = (*env)->GetArrayLength(env, result_description);
    if (crypto_exception(env) || size < 0 || size > (1 << 20) || descr_size < 0 || descr_size > 8192 || (descr_size & 1)) goto cleanup;
    data = malloc(size ? (size_t)size : 1); descr = malloc(descr_size ? (size_t)descr_size : 1);
    if (!data || !descr) { error = 8; goto cleanup; }
    if (size) (*env)->GetByteArrayRegion(env, result_data, 0, size, (jbyte *)data);
    if (crypto_exception(env)) goto cleanup;
    if (descr_size) (*env)->GetByteArrayRegion(env, result_description, 0, descr_size, (jbyte *)descr);
    if (crypto_exception(env)) goto cleanup;
    *output = data; *output_bytes = (uint32_t)size;
    *output_description = descr; *output_description_bytes = (uint32_t)descr_size;
    data = descr = NULL; error = 0;
cleanup:
    crypto_exception(env);
    if (data) { volatile uint8_t *p = data; for (jsize i = 0; i < size; ++i) p[i] = 0; free(data); }
    if (descr) { volatile uint8_t *p = descr; for (jsize i = 0; i < descr_size; ++i) p[i] = 0; free(descr); }
    crypto_wipe_array(env, result_data); crypto_wipe_array(env, result_description);
    if (result_data) (*env)->DeleteLocalRef(env, result_data);
    if (result_description) (*env)->DeleteLocalRef(env, result_description);
    if (result) (*env)->DeleteLocalRef(env, result);
    for (int i = 0; i < 3; ++i) if (arrays[i]) { crypto_wipe_array(env, arrays[i]); (*env)->DeleteLocalRef(env, arrays[i]); }
    crypto_exception(env);
    if (attached) (*crypto_vm)->DetachCurrentThread(crypto_vm);
    return error;
}

static int crypto_set_adapter_identity(JNIEnv *env)
{
    if (!crypto_class || !crypto_adapter_mac) return EINVAL;
    jstring identity = (jstring)(*env)->CallStaticObjectMethod(env, crypto_class, crypto_adapter_mac);
    if (crypto_exception(env) || !identity) return EINVAL;
    const char *value = (*env)->GetStringUTFChars(env, identity, NULL);
    int error = 0;
    int failed = crypto_exception(env);
    if (!value || failed) error = ENOMEM;
    else {
        if (strlen(value) != 12 || strspn(value, "0123456789abcdefABCDEF") != 12) error = EINVAL;
        else if (setenv("UT3_ADAPTER_MAC", value, 1)) error = errno;
        (*env)->ReleaseStringUTFChars(env, identity, value);
    }
    (*env)->DeleteLocalRef(env, identity);
    return error;
}

uint64_t void_audio_pause_state(void) { return __atomic_load_n(&pause_state, __ATOMIC_ACQUIRE); }
/* One successful present writes to the FPS history; the UI thread copies it. */
#define FRAME_TIMES 304u
static uint32_t frame_times_us[FRAME_TIMES];
static uint64_t frame_intervals;
static int collect_frame_times;

/* QA (perf-flags BIOSHOCK_QA_CRASH=segv|abort|fatal): a synthetic crash during play that checks the crash
 * report (GameWatchActivity, core.c's fault report). The flag arms it, `touch <data>/qa-crash-now` fires it on
 * the present thread: segv writes to the guest's null page as a lifted null dereference would, abort and fatal
 * take the two other ways a session ends badly. Ordinary profiles have no perf-flags.env. */
static void qa_crash_poll(void)
{
    static int mode = -1;   /* 0 off, 1 segv, 2 abort, 3 fatal */
    static unsigned frames;
    if (mode < 0) {
        const char *value = getenv("BIOSHOCK_QA_CRASH");
        mode = !value ? 0 : !strcmp(value, "segv") ? 1 : !strcmp(value, "abort") ? 2 : !strcmp(value, "fatal") ? 3 : 0;
        if (value && !mode) void_log("[qa-crash] unknown BIOSHOCK_QA_CRASH=%s (segv, abort, fatal)", value);
        else if (mode) void_log("[qa-crash] armed: %s on touch %s/qa-crash-now", value, void_data_dir() ? void_data_dir() : ".");
    }
    if (!mode || (++frames & 31)) return;
    char path[1200];
    snprintf(path, sizeof path, "%s/qa-crash-now", void_data_dir() ? void_data_dir() : ".");
    if (unlink(path)) return;
    void_log("[qa-crash] synthetic %s on the present thread", mode == 1 ? "SIGSEGV" : mode == 2 ? "abort" : "fatal error");
    void_log_flush();
    if (mode == 3) void_fatal("QA synthetic fatal error (BIOSHOCK_QA_CRASH=fatal)");
    if (mode == 2) abort();
    static volatile uint32_t *volatile target;
    target = (volatile uint32_t *)((uintptr_t)VOID_GUEST_BASE + 0x10u);
    *target = 0x51A5u;
    void_log("[qa-crash] the guest null page took the write; writing the host null page");
    target = NULL;
    *target = 0x51A5u;
}

void void_android_frame_presented(void)
{
#if !BS2_BS1_HOOKS
    { extern void void_bs2_pause_trace_present(void); void_bs2_pause_trace_present(); }
#endif
    void_input_frame_presented();
    if (!__atomic_load_n(&frame_ready, __ATOMIC_RELAXED)) {
        void_note_first_present();
        __atomic_store_n(&frame_ready, 1, __ATOMIC_RELEASE);
    }
    qa_crash_poll();
    if (!collect_frame_times) return;
    static uint64_t last_present;
    uint64_t now = void_monotonic_ns();
    if (last_present) {
        uint64_t us = (now - last_present) / 1000u, n = __atomic_load_n(&frame_intervals, __ATOMIC_RELAXED);
        __atomic_store_n(&frame_times_us[n % FRAME_TIMES], us > UINT32_MAX ? UINT32_MAX : (uint32_t)us, __ATOMIC_RELAXED);
        __atomic_store_n(&frame_intervals, n + 1, __ATOMIC_RELEASE);
    }
    last_present = now;
}

/* GL_RENDERER and GL_VERSION of the OpenGL ES renderer's context (d3d9_gl.c), for the FPS counter. */
static char gpu_renderer[128], gpu_version[160];
static pthread_mutex_t gpu_strings_lock = PTHREAD_MUTEX_INITIALIZER;

void void_android_gpu_strings(const char *renderer, const char *version)
{
    pthread_mutex_lock(&gpu_strings_lock);
    snprintf(gpu_renderer, sizeof gpu_renderer, "%s", renderer ? renderer : "");
    snprintf(gpu_version, sizeof gpu_version, "%s", version ? version : "");
    pthread_mutex_unlock(&gpu_strings_lock);
}

JNIEXPORT jstring JNICALL Java_org_bioshock2_port_GameActivity_nativeGpuStrings(JNIEnv *env, jclass type)
{
    (void)type;
    char text[sizeof gpu_renderer + sizeof gpu_version + 2];
    pthread_mutex_lock(&gpu_strings_lock);
    snprintf(text, sizeof text, "%s\n%s", gpu_renderer, gpu_version);
    pthread_mutex_unlock(&gpu_strings_lock);
    /* GL strings are ASCII; anything else would not be modified UTF-8 for NewStringUTF. */
    for (char *c = text; *c; ++c) if ((unsigned char)*c >= 0x80) *c = '?';
    return (*env)->NewStringUTF(env, text);
}

JNIEXPORT jlong JNICALL Java_org_bioshock2_port_GameActivity_nativeFrameTimes(JNIEnv *env, jclass type, jintArray out)
{
    (void)type;
    uint64_t n = __atomic_load_n(&frame_intervals, __ATOMIC_ACQUIRE);
    jsize length = out ? (*env)->GetArrayLength(env, out) : 0;
    if (length > (jsize)FRAME_TIMES) length = (jsize)FRAME_TIMES;
    jint values[FRAME_TIMES];
    for (jsize i = 0; i < length; ++i) {
        /* Oldest first; the slots before the first frames stay 0, as DXVK's graph starts. */
        uint64_t back = (uint64_t)(length - i);
        uint32_t us = back <= n ? __atomic_load_n(&frame_times_us[(n - back) % FRAME_TIMES], __ATOMIC_RELAXED) : 0;
        values[i] = us > INT32_MAX ? INT32_MAX : (jint)us;
    }
    if (length) (*env)->SetIntArrayRegion(env, out, 0, length, values);
    return (jlong)n;
}
void void_android_load_ready(void) {}

int void_android_display_size(int *w, int *h)
{
    pthread_mutex_lock(&window_lock);
    *w = display_width;
    *h = display_height;
    pthread_mutex_unlock(&window_lock);
    return *w > 0 && *h > 0;
}

int void_android_render_ready(void)
{
    pthread_mutex_lock(&window_lock);
    int ready = window != NULL && !(void_audio_pause_state() & 1u);
    pthread_mutex_unlock(&window_lock);
    return ready;
}

void *void_android_window_current(uint32_t *serial, int wait)
{
    pthread_mutex_lock(&window_lock);
    while (wait && !window) pthread_cond_wait(&window_cond, &window_lock);
    *serial = window_serial;
    ANativeWindow *result = window;
    pthread_mutex_unlock(&window_lock);
    return result;
}

void *void_android_window(void)
{
    uint32_t serial;
    return void_android_window_current(&serial, 1);
}

void *ut3_dxvk_native_window(void)
{
    pthread_mutex_lock(&window_lock);
    ANativeWindow *result = window;
    if (result) ANativeWindow_acquire(result);
    pthread_mutex_unlock(&window_lock);
    return result;
}

void void_android_window_ack(uint32_t serial)
{
    pthread_mutex_lock(&window_lock);
    window_acked = serial;
    pthread_cond_broadcast(&window_cond);
    pthread_mutex_unlock(&window_lock);
}

JNIEXPORT void JNICALL Java_org_bioshock2_port_GameActivity_nativeSurface(JNIEnv *env, jclass type, jobject surface)
{
    (void)type;
    /* GameActivity alone votes the surface's panel rate (its top mode): a native
     * vote for the frame cap held a 120 Hz panel at 60 Hz. */
    ANativeWindow *next = surface ? ANativeWindow_fromSurface(env, surface) : NULL;
    pthread_mutex_lock(&window_lock);
    ANativeWindow *old = window;
    window = next;
    if (window) { display_width = ANativeWindow_getWidth(window); display_height = ANativeWindow_getHeight(window); }
    uint32_t serial = ++window_serial;
    /* Atomic epoch invalidation only: no API/TLS/session work under this lock. */
    ut3_adpf_cancel(!window || (void_audio_pause_state() & 1u));
    pthread_cond_broadcast(&window_cond);
    if (!surface && old) {
        struct timespec until;
        clock_gettime(CLOCK_MONOTONIC, &until);
        until.tv_sec += 1;
        while (window_acked != serial && pthread_cond_timedwait(&window_cond, &window_lock, &until) == 0) {}
    }
    pthread_mutex_unlock(&window_lock);
    if (old) ANativeWindow_release(old);
    void_guest_affinity_refresh();
    update_guest_clock();
}

/* The game's clocks stop while the app is paused and has no window (the game thread then waits in its
 * present); a port dialog over a live window keeps them running (kernel32.c). */
static void update_guest_clock(void)
{
    pthread_mutex_lock(&window_lock);
    int stop = !window && (void_audio_pause_state() & 1u);
    pthread_mutex_unlock(&window_lock);
    void_guest_clock_freeze(stop);
}

static void release_input(void)
{
    pointer_remainder_x = pointer_remainder_y = 0;
    void_input_physical_release(1);
    int32_t dx, dy, dz;
    uint8_t buttons[8], keys[256];
    void_input_keyboard_snapshot(keys);
    void_input_mouse_snapshot(&dx, &dy, &dz, buttons);
}

JNIEXPORT void JNICALL Java_org_bioshock2_port_GameActivity_nativePause(JNIEnv *env, jclass type, jboolean pause)
{
    (void)env; (void)type;
    uint64_t state = void_audio_pause_state(), next;
    do {
        if ((state & 1u) == (pause ? 1u : 0u)) break;
        next = ((state & ~UINT64_C(1)) + 2u) | (pause ? 1u : 0u);
    } while (!__atomic_compare_exchange_n(&pause_state, &state, next, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
    ut3_adpf_cancel(!void_android_render_ready());
    /* Android moves the process between cpusets here, which resets thread masks. */
    void_guest_affinity_refresh();
    if (pause) {
        release_input();
        if (r10_gles_journal_pause) r10_gles_journal_pause();
    }
    if (ut3_openal_pause) ut3_openal_pause(pause != JNI_FALSE);
    update_guest_clock();
}

static void *run_game(void *unused)
{
    (void)unused;
    int result = ut3_game_main(game_dir, data_dir, image_dir, 0);
    ut3_adpf_thread_close();
    __atomic_store_n(&game_result, result, __ATOMIC_RELEASE);
    void_log("[ut3] Android game thread returned %d", result);
    return NULL;
}

static int select_frame_rate(float fps)
{
    if (!(fps >= 1.0f && fps <= 1000.0f)) return EINVAL;
    const char *qa_cap = getenv("BIOSHOCK_QA_FPS_45");
    if (qa_cap && !strcmp(qa_cap, "1") && fps > 45.0f) fps = 45.0f;
    char value[32];
    snprintf(value, sizeof value, "%.9g", (double)fps);
    selected_fps = fps;
    ut3_adpf_set_target(fps);
    if (d3d_gl_set_frame_limit) d3d_gl_set_frame_limit(fps);
    if (setenv("UT3_FPS_LIMIT", value, 1) || setenv("DXVK_FRAME_RATE", value, 1)) return errno;
    void_log("[fps] target %.9g Hz", (double)fps);
    return 0;
}

JNIEXPORT void JNICALL Java_org_bioshock2_port_GameActivity_nativeDisplayRefresh(JNIEnv *env, jclass type, jfloat refresh)
{
    (void)env; (void)type;
    r10_set_display_refresh(refresh);
}

JNIEXPORT jint JNICALL Java_org_bioshock2_port_GameActivity_nativeFrameRate(JNIEnv *env, jclass type, jfloat fps)
{
    (void)env; (void)type;
    return select_frame_rate(fps);
}

JNIEXPORT jint JNICALL Java_org_bioshock2_port_GameActivity_nativeConfigure(JNIEnv *env, jclass type, jfloat fps, jint query_wait_us, jint precache_wait_us, jboolean benchmark)
{
    (void)env; (void)type;
    if (game_started) return EBUSY;
    if (query_wait_us < 0 || query_wait_us > 1000 || precache_wait_us < 0 || precache_wait_us > 1000) return EINVAL;
    char wait_value[16];
    snprintf(wait_value, sizeof wait_value, "%d", query_wait_us);
    if (setenv("BIOSHOCK_QUERY_WAIT_US", wait_value, 1)) return errno;
    snprintf(wait_value, sizeof wait_value, "%d", precache_wait_us);
    if (setenv("UT3_PRECACHE_WAIT_US", wait_value, 1)) return errno;
    int error = select_frame_rate(fps);
    if (error) return error;
    benchmark_start = benchmark != JNI_FALSE;
    return 0;
}

JNIEXPORT jint JNICALL Java_org_bioshock2_port_GameActivity_nativePortOverlay(JNIEnv *env, jclass type, jstring path, jboolean mobile)
{
#if BS2_BS1_HOOKS

    (void)type;
    if (!path) return EINVAL;
    if (game_started) return 0;
    const char *directory = (*env)->GetStringUTFChars(env, path, NULL);
    if (!directory) return ENOMEM;
    int error = 0;
    if (!*directory || strlen(directory) >= 1024 || *directory != '/') error = EINVAL;
    else if (setenv("BIOSHOCK_MOBILE_SHADERS", mobile ? "1" : "0", 1)) error = errno;
    else void_files_set_overlay(directory);
    (*env)->ReleaseStringUTFChars(env, path, directory);
    return error;

#else
    return 0;
#endif
}

/* One read-overlay root: Russian+fixes or English+fixes. */
/* A bool port option as the launcher exports it (PORT_OPTION_<KEY>); fallback when it is not set. */
static int port_option_on(const char *name, int fallback)
{
    const char *value = getenv(name);
    return value && *value ? !strcmp(value, "1") || !strcasecmp(value, "true") : fallback;
}
static int prepare_content_overlay(char *arguments, size_t capacity)
{
    const char *game = getenv("PORT_PART_GAME");
    int n = snprintf(game_dir, sizeof game_dir, "%s", game && *game ? game : "/sdcard/BioShock2/game");
    if (n < 0 || n >= (int)sizeof game_dir) return EOVERFLOW;
    const char *language = getenv("PORT_OPTION_GAME_LANGUAGE");
    const char *voice = getenv("PORT_OPTION_VOICE_LANGUAGE");
    const char *tree = (language && !strcmp(language, "rus")) || (voice && !strcmp(voice, "rus")) ? "combined" : "fixes";
    char root[1024], path[1100], token[256];
    const char *view = getenv("PORT_CONTENT_OVERLAY");
    n = view && *view ? snprintf(root, sizeof root, "%s", view)
        : snprintf(root, sizeof root, "%s/overlays/%s", game_dir, tree);
    if (n < 0 || n >= (int)sizeof root) return EOVERFLOW;
    /* A Bink movie uses the selected recording directly, outside the prepared
     * speech banks. Preserve that selection before replacing both engine codes. */
    const char *movie_voice = voice && *voice && strcmp(voice, "same") ? voice : language;
    int russian_movies = movie_voice && !strcmp(movie_voice, "rus");
    /* The prepared view maps independent speech banks into the text locale's names.
     * Russian text still occupies int; Language.ini in the view is authoritative. */
    char engine[4];
    snprintf(engine, sizeof engine, "%s", language && (!strcmp(language, "deu") || !strcmp(language, "fra") ||
        !strcmp(language, "esp") || !strcmp(language, "ita")) ? language : "int");
    if (setenv("PORT_MOVIE_VOICE_LANGUAGE", russian_movies ? "rus" : "int", 1) ||
        setenv("PORT_OPTION_GAME_LANGUAGE", engine, 1) ||
        setenv("PORT_OPTION_VOICE_LANGUAGE", engine, 1)) return errno;
    snprintf(path, sizeof path, "%s/profile-arguments.txt", root);
    FILE *input = fopen(path, "r");
    if (!input) return errno;
    arguments[0] = 0;
    size_t used = 0;
    int error = 0;
    while (fgets(token, sizeof token, input)) {
        size_t length = strcspn(token, "\r\n");
        token[length] = 0;
        if (!length) continue;
        /* Profile helper contains literal tokens, never shell syntax or quotes. */
        if (token[0] != '-' || strspn(token, "-_=.:0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz") != length) {
            error = EINVAL; break;
        }
        /* The profile carries the community fix -nogamma (it keeps the game off the desktop gamma ramp). Here the
         * ramp only reaches our present pass, and without it the brightness slider does nothing. */
        if (!strcasecmp(token, "-nogamma") && port_option_on("PORT_OPTION_GAME_GAMMA", 1)) continue;
        /* The profile also carries -nointro: the launcher's "skip intro" switch decides (PORT_SKIP_INTRO=0 plays the videos). */
        if (!strcasecmp(token, "-nointro") && !port_option_on("PORT_SKIP_INTRO", 1)) continue;
        if (used + length + 2 > capacity) { error = EOVERFLOW; break; }
        arguments[used++] = ' ';
        memcpy(arguments + used, token, length + 1);
        used += length;
    }
    if (ferror(input)) error = EIO;
    fclose(input);
    if (error) return error;
    void_files_set_overlay(root);
    void_log("[content-overlay] root=%s language=%s arguments=%s", root, engine, arguments);
    return 0;
}

JNIEXPORT jint JNICALL Java_org_bioshock2_port_GameActivity_nativeStart(JNIEnv *env, jclass type, jobject assets, jstring data, jstring obb, jstring renderer, jboolean fixed_seed, jint render_width, jint render_height)
{
    if (!assets || !renderer || !data || !obb || render_width < 8 || render_width > 8192 || render_height < 8 || render_height > 8192 || render_width < render_height) return EINVAL;
    if (!settings_class) {
        settings_class = (jclass)(*env)->NewGlobalRef(env, type);
        int failed = crypto_exception(env);
        if (!settings_class || failed) {
            if (settings_class) (*env)->DeleteGlobalRef(env, settings_class);
            settings_class = NULL;
            return ENOMEM;
        }
        settings_callback = (*env)->GetStaticMethodID(env, settings_class, "portSetting", "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;");
        failed = crypto_exception(env);
        if (!settings_callback || failed) {
            (*env)->DeleteGlobalRef(env, settings_class);
            settings_class = NULL; settings_callback = NULL;
            return EINVAL;
        }
    }
    if (!game_started) { int identity_error = crypto_set_adapter_identity(env); if (identity_error) return identity_error; }
    if (!game_started) {
        int obb_error = void_obb_init_assets(env, assets);
        if (!obb_error && !void_obb_ready()) {
            const char *directory = (*env)->GetStringUTFChars(env, obb, NULL);
            if (!directory) return ENOMEM;
            obb_error = void_obb_init_external(directory);
            (*env)->ReleaseStringUTFChars(env, obb, directory);
        }
        if (obb_error) return obb_error;
        if (!void_obb_ready()) void_log("[void] no OBB: using the selected game folder and any stored ZIP");
    }
    const char *mode = (*env)->GetStringUTFChars(env, renderer, NULL);
    if (!mode) return ENOMEM;
    /* The native Direct3D 10 renderer (android/render10): OpenGL ES 3.2, or Vulkan 1.1 on the system
     * driver, Mesa Turnip (Adreno) or Mesa PanVK (Mali). */
    int turnip = !strcmp(mode, "vulkan-turnip"), panvk = !strcmp(mode, "vulkan-panvk");
    int vulkan = !strcmp(mode, "vulkan") || turnip || panvk;
    int valid = !strcmp(mode, "gles") || vulkan;
    int mode_error = 0;
    if (valid && !game_started &&
        (setenv("BIOSHOCK_RENDERER", vulkan ? "vulkan" : "gles", 1) ||
         setenv("BIOSHOCK_VULKAN_DRIVER", turnip ? "turnip" : panvk ? "panvk" : "system", 1))) mode_error = errno;
    (*env)->ReleaseStringUTFChars(env, renderer, mode);
    if (!valid) return EINVAL;
    if (mode_error) return mode_error;
    if (game_started) return 0;
    const char *hud = getenv("PORT_OPTION_FPS_COUNTER");
    collect_frame_times = hud && (!strcmp(hud, "1") || !strcmp(hud, "2"));
    {
        extern void r10_shaderlib_set_manager(void *manager);
        r10_shaderlib_set_manager(AAssetManager_fromJava(env, assets));
    }
    /* Keep the serialized guest on the strongest-core policy to avoid
     * migration/lower-capacity placement; native workers retain Android's mask. */
    if (setenv("VOID_BIG_CORES", "1", 1)) return errno;
    char render_size[16];
    snprintf(render_size, sizeof render_size, "%d", render_width);
    if (setenv("UT3_RENDER_WIDTH", render_size, 1)) return errno;
    snprintf(render_size, sizeof render_size, "%d", render_height);
    if (setenv("UT3_RENDER_HEIGHT", render_size, 1)) return errno;
    snprintf(render_size, sizeof render_size, "%.9g", (double)selected_fps);
    if (setenv("UT3_FPS_LIMIT", render_size, 1)) return errno;
    /* BS2: explicit user-supplied VOID_TRACE_CALLS remains available; no BS1 defaults. */
    if (unsetenv("VOID_DSOUND_TRACE")) return errno;
    const char *skip = getenv("PORT_SKIP_INTRO");
    int skip_intro = !skip || !strcmp(skip, "1") || !strcasecmp(skip, "true");
    char profile_arguments[1536];
    int overlay_error = prepare_content_overlay(profile_arguments, sizeof profile_arguments);
    if (overlay_error) return overlay_error;
    if (strstr(profile_arguments, " -nointro")) skip_intro = 0; /* appended exactly once */
    char command_line[2048];
    int command_size = snprintf(command_line, sizeof command_line,
        "\"C:\\Games\\BioShock2\\SP\\Builds\\Binaries\\Bioshock2.exe\" -dx10%s%s", skip_intro ? " -nointro" : "", profile_arguments);
    if (command_size < 0 || command_size >= (int)sizeof command_line) return EOVERFLOW;
    if (setenv("UT3_COMMAND_LINE", command_line, 1)) return errno;
    const char *user = (*env)->GetStringUTFChars(env, data, NULL);
    if (!user) return -1;
    int size = snprintf(data_dir, sizeof data_dir, "%s", user);
    (*env)->ReleaseStringUTFChars(env, data, user);
    if (size < 0 || size >= (int)sizeof data_dir) return -1;
#ifdef BS2_PGO_GENERATE
    { pthread_t pgo; if (!pthread_create(&pgo, NULL, bs2_pgo_dump_thread, NULL)) pthread_detach(pgo); }
#endif
    {
        /* QA-only A/B switches: a private profile may carry perf-flags.env with
         * whitelisted KEY=VALUE lines. Ordinary profiles have no such file and
         * nothing here is a player setting. */
        static const char *const allowed[] = { "BIOSHOCK_LEGACY_WAKE", "VOID_GUEST_CORES", "VOID_GUEST_CORE_FIGHT", "VOID_GUEST_CORE_POOL", "VOID_GUEST_PIN_EVERY",
                                               "BIOSHOCK_THREAD_SNAPSHOT", "BIOSHOCK_SPIN_HINT", "BIOSHOCK_MACHINE_HANDOVER", "BIOSHOCK_QUIET_POLLS", "BIOSHOCK_STREAM_RANK", "BIOSHOCK_OFFLOCK_MIX", "BIOSHOCK_MIX_WAIT", "BIOSHOCK_R10_CONSTANTS",
                                               "BIOSHOCK_MACHINE_STATS", "BIOSHOCK_OBJ_COST", "BIOSHOCK_SINGLE_THREAD", "BIOSHOCK_HAVOK_THREADS", "BIOSHOCK_SLEEP0_BACKOFF", "BIOSHOCK_MACHINE_TUNE", "BIOSHOCK_WAIT_RELEASE_FIRST", "BIOSHOCK_SKIN_NATIVE", "BIOSHOCK_BINK_YUV", "BIOSHOCK_LOOP_SKIP", "BIOSHOCK_FMOD_SYNTH", "BIOSHOCK_OFFLOCK", "BIOSHOCK_QA_SUMMON", "BIOSHOCK_FLUID_CHECK_MS", "BIOSHOCK_NATIVE_PORTS", "BIOSHOCK_VK_PRESENT", "BIOSHOCK_VK_DL_DIAG", "BIOSHOCK_VK_DL_VENDOR_BINARY", "BIOSHOCK_VK_DL_SPLIT", "BIOSHOCK_VK_DL_SYNC",
                                               "BIOSHOCK_VK_DL_SPLIT_PS", "BIOSHOCK_VK_DL_UPLOAD", "BIOSHOCK_R10_TRANSCODE", "BIOSHOCK_R10_GLES_LAZY", "BIOSHOCK_R10_GLES_BLIT", "BIOSHOCK_FIRST_MODE", "BIOSHOCK_WEAK_DEFAULTS", "BIOSHOCK_R10_CLIP_LAZY", "BIOSHOCK_R10_FS_FAST", "BIOSHOCK_R10_NOWRITE", "BIOSHOCK_R10_GLES_ZERO", "BIOSHOCK_VK_DL_DRAW_STEP", "BIOSHOCK_VK_DL_CAPTURE", "BIOSHOCK_VK_DL_RT_PROBE", "BIOSHOCK_VK_DL_RT_TEXEL", "BIOSHOCK_VK_DL_CHUNK",
                                               "BIOSHOCK_VK_DL_CHUNK_PS", "BIOSHOCK_VK_DL_CHUNK_PASS", "BIOSHOCK_VK_DL_ANISO", "BIOSHOCK_VK_DL_NO_DEPTH_CLAMP",
                                               "BIOSHOCK_VK_DL_NO_DEPTH_BIAS", "BIOSHOCK_VK_DL_ACTIVE_INPUTS", "BIOSHOCK_VK_DL_NOOPT_PS", "BIOSHOCK_VK_DL_NOOPT_VS",
                                               "BIOSHOCK_VK_DL_SKIP_PS", "BIOSHOCK_VK_DL_SKIP_VS", "BIOSHOCK_VK_DL_SKIP_CLASS", "BIOSHOCK_R10_NATIVE_R32F", "BIOSHOCK_R10_GLES_REUSE", "BIOSHOCK_R10_GLES_WORKER", "BIOSHOCK_R10_GLES_CLEAR", "BIOSHOCK_R10_GLES_DEPTH_COPY", "BIOSHOCK_R10_VK_WORKER", "BIOSHOCK_R10_DRAW_CACHE", "BIOSHOCK_R10_AHEAD", "BIOSHOCK_R10_HEAP", "BIOSHOCK_PGO_DUMP_SEC",
                                               "BIOSHOCK_TOUCH_DEVICES", "BIOSHOCK_HINT_PICTURES",
                                               "BIOSHOCK_ENGINE_SINGLE_CORE",
                                               "BIOSHOCK_R10_ALLOW_MISSING_LIBRARY", "BIOSHOCK_API_STATS", "BIOSHOCK_SHADERLIB10", "BIOSHOCK_R10_SHADERS", "BIOSHOCK_R10_SHADER_TRACE", "BIOSHOCK_R10_TRACE", "BIOSHOCK_R10_DEBUG", "BIOSHOCK_R10_EVENT_WAIT", "BIOSHOCK_R10_OCCLUSION_WAIT", "BIOSHOCK_R10_WARM_THREADS",
                                               "BIOSHOCK_R10_OCCLUSION_PENDING_FRAMES", "BIOSHOCK_R10_OCCLUSION_PENDING_PERIOD",
                                               "BIOSHOCK_PHYSICS_RATE", "BIOSHOCK_FIX_SCROUNGER", "BIOSHOCK_STEADY_LOOK", "BIOSHOCK_R10_FULL_EFFECTS", "BIOSHOCK_R10_VERIFY_STREAM", "BIOSHOCK_R10_STREAM_FIX", "BIOSHOCK_R10_PIPE_AUDIT", "BIOSHOCK_R10_LOD_BIAS", "BIOSHOCK_R10_SHADOW_DETAIL", "BIOSHOCK_HDR_OUTPUT", "BIOSHOCK_PRESENT_TABLE", "BIOSHOCK_HDR_WHITE", "BIOSHOCK_HDR_PEAK", "BIOSHOCK_NEAR_FADE", "BIOSHOCK_R10_PIPE_REUSE", "BIOSHOCK_R10_PIPE_ASYNC", "BIOSHOCK_R10_PIPE_ASYNC_WAIT_US", "BIOSHOCK_R10_PIPE_WARMUP", "BIOSHOCK_PANVK_OPTS",
                                               "BIOSHOCK_RHI_DRAW", "BIOSHOCK_RHI_STATE", "BIOSHOCK_RHI_LEAVES", "BIOSHOCK_RHI_STREAMS", "BIOSHOCK_RHI_REPLAY", "BIOSHOCK_DECLARATION_GUARD", "BIOSHOCK_RHI_GUID", "BIOSHOCK_RHI_CONSTANTS", "BIOSHOCK_DUMP_PROPERTIES", "BIOSHOCK_DSOUND_STALL", "BIOSHOCK_HOLD_SAMPLER",
                                               "BIOSHOCK_HUD_ASPECT", "BIOSHOCK_HUD_LAYOUT", "BIOSHOCK_HUD_TRACE", "BIOSHOCK_FLASH_FILL", "BIOSHOCK_HUD_UNIFORM",
                                               "BIOSHOCK_FPS_VIEW",
                                               "BIOSHOCK_HUD_SCALE", "BIOSHOCK_HUD_CLEAR", "BIOSHOCK_HUD_SHIFTMODE", "BIOSHOCK_SLOW_CALLS", "BIOSHOCK_PRESENT_RELEASE",
                                               "BIOSHOCK_SWF_INFLATE",
                                               "BIOSHOCK_ARCHIVE_READ",
                                               "BIOSHOCK_OBJECT_FIND", "BIOSHOCK_LIST_FIND",
                                               "BIOSHOCK_WIDE_FORMAT",
                                               "BIOSHOCK_QA_CONSOLE", "BIOSHOCK_QA_CONSOLE_FILE", "BIOSHOCK_QA_FIXED_DT", "BIOSHOCK_QA_FPS_45", "BIOSHOCK_HIGH_REFRESH",
                                               "BIOSHOCK_LARGE_PAGES", "BIOSHOCK_LARGE_PAGES_CODE", "BIOSHOCK_PREFETCH", "BIOSHOCK_PREFETCH_TICK", "BIOSHOCK_NAME_FIND", "BIOSHOCK_OCTREE", "BIOSHOCK_SITE_CACHE", "BIOSHOCK_SKIN_ASYNC",
                                               "BIOSHOCK_LOADING_BACKOFF", "BIOSHOCK_BINK_SLICE", "BIOSHOCK_STREAM_SUSPEND_WAKE", "BIOSHOCK_MENU_OPEN_WAIT", "BIOSHOCK_FS_META_RELEASE", "BIOSHOCK_HITCH_MS", "BIOSHOCK_WAIT_TRACE", "BIOSHOCK_PHYSICS_SPIN", "BIOSHOCK_SAVING_SCREEN_MS", "BIOSHOCK_FILE_STREAM_SUSPEND_WAKE", "BIOSHOCK_FILE_STREAM_PAUSED_BACKOFF", "BIOSHOCK_PAUSE_TRACE", "BIOSHOCK_NATIVE_ZLIB", "BIOSHOCK_NATIVE_CRT", "BIOSHOCK_BS2_UPLOAD_RANGE", "BIOSHOCK_R10_UPLOAD",
                                               "BIOSHOCK_SCENE_DIRTY", "BIOSHOCK_SCENE_DIRTY_GLES",
                                               "BIOSHOCK_DEPTH_UNREAD",
                                               "BIOSHOCK_WINDOW_BUFFER", "BIOSHOCK_PICTURE_UPSCALE",
                                               "BIOSHOCK_NO_EFFECT",
                                               "BIOSHOCK_TOUCH_OBSERVE",
                                               "BIOSHOCK_FMOD_OUTPUT", "BIOSHOCK_FMOD_RATE", "BIOSHOCK_BINK_OUTPUT", "BIOSHOCK_BINK_THREADED_IO", "BIOSHOCK_BINK_TRACE", "BIOSHOCK_BINK_NAP", "BIOSHOCK_BINK_TICK", "BIOSHOCK_TESS_LOCK", "BIOSHOCK_SCENE_COPY", "BIOSHOCK_SOFT_SRGB", "BIOSHOCK_SHEET_SORT", "BIOSHOCK_HUD_EDGES",
                                               "BIOSHOCK_R10_GLES_STREAM_SYNC", "BIOSHOCK_R10_GLES_NO_BC", "BIOSHOCK_R10_PIPE_ASYNC_MOVING_US", "BIOSHOCK_R10_PIPE_PARTNERS", "BIOSHOCK_R10_PIPE_HOLD_MS", "BIOSHOCK_R10_PIPE_HOLD_SCENE_MS", "BIOSHOCK_R10_PIPE_CANON", "BIOSHOCK_AUDIO_URGENT", "BIOSHOCK_MIX_URGENT", "BIOSHOCK_RING_REFILL", "BIOSHOCK_MIX_CORES", "BIOSHOCK_MIX_DODGE_MS", "BIOSHOCK_MIX_RESCUE_BLOCKS", "BIOSHOCK_MIX_RESCUE_HOLD_MS", "BIOSHOCK_AAUDIO_BUFFER_FRAMES", "BIOSHOCK_WASAPI_BUFFER_FRAMES", "BIOSHOCK_WASAPI_PCM_DUMP", "BIOSHOCK_WASAPI_PCM_DUMP_DELAY", "BIOSHOCK_FMOD_NATIVE", "BIOSHOCK_TEXTURE_PACK", "BIOSHOCK_PACK_VERIFY", "BIOSHOCK_ADPF", "BIOSHOCK_ADPF_TARGET",
                                               "BIOSHOCK_SCRIPT_CYCLES", "BIOSHOCK_FREEVERB_MEMORY", "BIOSHOCK_VERBOSE", "BIOSHOCK_RHI_BINDINGS", "BIOSHOCK_RHI_SAMPLERS", "BIOSHOCK_RHI_MEMCMP",
                                               "BIOSHOCK_ATLAS_PACKER",
                                               "BIOSHOCK_NATIVE_UI", "BIOSHOCK_HUD_TARGET_TOP", "BIOSHOCK_QA_CRASH", "BIOSHOCK_SAVE_GUARD",
                                               "BIOSHOCK_SAVE_TRACE", "BIOSHOCK_SAVE_STALL", "BIOSHOCK_QA_INPUT_TRACE", "BIOSHOCK_ZIP_REOPEN" };
        char path[1100], line[1024];   /* a QA console list of every level is ~300 characters */
        snprintf(path, sizeof path, "%s/perf-flags.env", data_dir);
        FILE *flags = fopen(path, "r");
        while (flags && fgets(line, sizeof line, flags)) {
            line[strcspn(line, "\r\n")] = 0;
            char *equals = strchr(line, '=');
            if (!equals || line[0] == '#') continue;
            *equals = 0;
            for (size_t i = 0; i < sizeof allowed / sizeof allowed[0]; ++i) {
                if (strcmp(line, allowed[i])) continue;
                if (!setenv(line, equals + 1, 1)) void_log("[perf-flags] %s=%s", line, equals + 1);
            }
        }
        if (flags) fclose(flags);
        /* The first start of a profile (NativeProfile.firstStartMode): the game takes the size of the screen for its mode (109422E0) and
         * saves it. Until there is a back buffer the screen was 1280x720. "0" in perf-flags.env = as before. */
        const char *first_mode = getenv("BIOSHOCK_FIRST_MODE");
        int first_w = 0, first_h = 0;
        if (first_mode && sscanf(first_mode, "%dx%d", &first_w, &first_h) == 2 && first_w >= 320 && first_h >= 240 && first_w <= 8192 && first_h <= 8192) {
            void_input_set_screen_size(first_w, first_h);
            void_log("[render-resolution] first start: screen %dx%d", first_w, first_h);
        }
        /* The game's own switch -singlethread (10D11520): no render thread, no Havok workers, no TaskManager
         * threads. Guest threads take turns here, so those threads only add hand-offs. */
        const char *single = getenv("BIOSHOCK_SINGLE_THREAD");
        if (!single || *single != '0') {   /* on by default: row 1 of the QA saves 27.7 -> 24.7 ms */
            size_t used = strlen(command_line);
            if (used + sizeof " -singlethread" > sizeof command_line) return EOVERFLOW;
            memcpy(command_line + used, " -singlethread", sizeof " -singlethread");
            if (setenv("UT3_COMMAND_LINE", command_line, 1)) return errno;
            void_log("[engine] single thread: %s", command_line);
        }
        const char *qa_cap = getenv("BIOSHOCK_QA_FPS_45");
        if (qa_cap && !strcmp(qa_cap, "1")) {
            int error = select_frame_rate(selected_fps);
            if (error) return error;
        }
        /* QA: the host's verbose log (file lookups, FindFirstFile results, every exception's text). */
        extern int void_verbose;
        const char *verbose = getenv("BIOSHOCK_VERBOSE");
        if (verbose && verbose[0] == '1') void_verbose = 1;
    }
    {
        /* GLES program binaries (d3d9_shader.c) need a cache folder; without one every start
         * compiled and linked each material's program again in the frame that first drew it.
         * Mobile v3 isolates per-tap bloom from old mobile PCS/program binaries without deleting them. */
        char cache[1100];
        const char *mobile = getenv("BIOSHOCK_MOBILE_SHADERS");
        extern int void_files_cache_directory(const char *, const char *, char *, size_t);
        if (void_files_cache_directory(data_dir,
                mobile && !strcmp(mobile, "1") ? "ShaderCache-mobile-v3" : "ShaderCache", cache, sizeof cache))
            void_files_set_cache(cache);
    }
    if (turnip) {
        char debug_file[1100];
        int count = snprintf(debug_file, sizeof debug_file, "%s/tu-debug.txt", data_dir);
        if (count < 0 || count >= (int)sizeof debug_file) return EOVERFLOW;
        if (setenv("TU_DEBUG_FILE", debug_file, 1)) return errno;
    } else unsetenv("TU_DEBUG_FILE");
    snprintf(image_dir, sizeof image_dir, "%s", game_dir);
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 64u << 20);
    pthread_t thread;
    int error = pthread_create(&thread, &attr, run_game, NULL);
    pthread_attr_destroy(&attr);
    if (error) return error;
    pthread_detach(thread);
    game_started = 1;
    return 0;
}

JNIEXPORT jint JNICALL Java_org_bioshock2_port_GameActivity_nativeStatus(JNIEnv *env, jclass type)
{
    (void)env; (void)type;
    int result = __atomic_load_n(&game_result, __ATOMIC_ACQUIRE);
    if (result != INT_MIN) return result;
    /* Diagnostic only: every 100 s this walked and logged every guest thread
     * from the UI thread. QA enables it with BIOSHOCK_THREAD_SNAPSHOT=1. */
    static unsigned debug_ticks;
    static int snapshots = -1;
    static unsigned snapshot_period = 200;
    if (snapshots < 0) {
        const char *value = getenv("BIOSHOCK_THREAD_SNAPSHOT");
        snapshots = value && (*value == '1' || !strcmp(value, "fast"));
        /* QA boot investigations fit inside a 90-second run. */
        if (value && !strcmp(value, "fast")) snapshot_period = 20;
    }
    if (snapshots && ++debug_ticks % snapshot_period == 0) void_debug_thread_snapshot();
    return __atomic_load_n(&frame_ready, __ATOMIC_ACQUIRE) ? INT_MAX : INT_MIN;
}

void void_bioshock_request_navigation(void);
void void_bioshock_request_medical_navigation(void);
int void_bioshock_request_cheat(int index);
int void_bioshock_cheat_result(int out[7]);

static int input_trace(void)
{
    const char *value = getenv("BIOSHOCK_QA_INPUT_TRACE");
    return value && !strcmp(value, "1");
}

JNIEXPORT jboolean JNICALL Java_org_bioshock2_port_GameActivity_nativeCheat(JNIEnv *env, jclass type, jint index)
{
    (void)env; (void)type;
    return void_bioshock_request_cheat(index) ? JNI_TRUE : JNI_FALSE;
}

/* {sequence, entry, status, before, after, before2, after2} of the last cheat that ran. */
JNIEXPORT jintArray JNICALL Java_org_bioshock2_port_GameActivity_nativeCheatResult(JNIEnv *env, jclass type)
{
    (void)type;
    int values[7];
    (void)void_bioshock_cheat_result(values);
    jintArray result = (*env)->NewIntArray(env, 7);
    if (result) (*env)->SetIntArrayRegion(env, result, 0, 7, (const jint *)values);
    return result;
}

JNIEXPORT void JNICALL Java_org_bioshock2_port_GameActivity_nativeKey(JNIEnv *env, jclass type, jint vk, jboolean down)
{
    (void)env; (void)type;
    if (vk == 13) void_log("[input] native Enter down=%d", down);
    if (input_trace()) void_log("[physical] key vk=%02X dik=%02X down=%d", vk, void_vk_to_dik(vk), down);
    /* QA travel/console keys exist only for private profiles whose perf-flags.env sets
     * BIOSHOCK_QA_CONSOLE; a player's keyboard F10/F11 reach the game unchanged. */
    const char *qa_console = getenv("BIOSHOCK_QA_CONSOLE");
    if (!qa_console || !*qa_console) qa_console = getenv("BIOSHOCK_QA_CONSOLE_FILE");
    if (qa_console && *qa_console && down && vk == 0x79) void_bioshock_request_navigation();
    if (qa_console && *qa_console && down && vk == 0x7A) void_bioshock_request_medical_navigation();
    if (vk > 0 && vk < 256) void_input_key((uint32_t)vk, down);
}

/* The View is already in the display's logical orientation. Vulkan applies
 * its surface pre-transform after fitting this same landscape rectangle. */
static int mouse_output_point(float *x, float *y, int width, int height, int render_width, int render_height)
{
    int32_t left, top, fitted_width, fitted_height;
    r10_fit(render_width, render_height, width, height, &left, &top, &fitted_width, &fitted_height);
    if (fitted_width <= 0 || fitted_height <= 0) { *x = *y = 0; return 0; }
    float u = (*x - left) / fitted_width, v = (*y - top) / fitted_height;
    *x = fminf(render_width - 1, fmaxf(0, u * render_width));
    *y = fminf(render_height - 1, fmaxf(0, v * render_height));
    return u >= 0.f && u < 1.f && v >= 0.f && v < 1.f;
}

JNIEXPORT void JNICALL Java_org_bioshock2_port_GameActivity_nativeMouse(JNIEnv *env, jclass type,
    jfloat x, jfloat y, jint width, jint height, jint buttons, jint wheel, jlong context, jboolean hover)
{
    (void)env; (void)type;
    int absolute = width > 0 && height > 0, inside = 1;
    if (!isfinite(x) || !isfinite(y) || fabsf(x) > 65536 || fabsf(y) > 65536) return;
    if (absolute) {
        int render_width, render_height;
        void_input_screen_size(&render_width, &render_height);
        if (render_width <= 0 || render_height <= 0) return;
        inside = mouse_output_point(&x, &y, width, height, render_width, render_height);
    }
    if (!void_input_physical_mouse((uint64_t)context, absolute, x, y, inside, buttons & 31, wheel)) return;
    if (input_trace()) {
        static unsigned absolute_logs, relative_logs;
        static unsigned previous_buttons;
        if (absolute && (hover || absolute_logs++ < 32))
            void_log("[physical] %s x=%.1f y=%.1f inside=%d", hover ? "hover" : "cursor",
                (double)x, (double)y, inside);
        if (!absolute && (x || y) && relative_logs++ < 32)
            void_log("[physical] look dx=%.3f dy=%.3f", (double)x, (double)y);
        if ((unsigned)buttons != previous_buttons) {
            void_log("[physical] buttons mask=%02X", buttons);
            previous_buttons = (unsigned)buttons;
        }
        if (wheel) void_log("[physical] wheel delta=%d", wheel);
    }
}

JNIEXPORT void JNICALL Java_org_bioshock2_port_GameActivity_nativePhysicalRelease(JNIEnv *env, jclass type, jboolean keyboard)
{
    (void)env; (void)type;
    void_input_physical_release(keyboard != JNI_FALSE);
}

JNIEXPORT void JNICALL Java_org_bioshock2_port_GameActivity_nativeCaptureState(JNIEnv *env, jclass type,
    jboolean requested, jboolean captured, jlong context)
{
    (void)env; (void)type;
    if (input_trace()) void_log("[physical] capture requested=%d actual=%d mode=%u",
        requested, captured, (unsigned)context & 3u);
}

JNIEXPORT void JNICALL Java_org_bioshock2_port_GameActivity_nativeButton(JNIEnv *env, jclass type, jboolean down)
{
    (void)env; (void)type;
    void_input_mouse_button(0, down);
}

extern void void_power_android_snapshot(int plugged, int present, int level, int scale, int status);
JNIEXPORT void JNICALL Java_org_bioshock2_port_GameActivity_nativePower(JNIEnv *env, jclass type,
    jint plugged, jint present, jint level, jint scale, jint status)
{
    (void)env; (void)type;
    void_power_android_snapshot(plugged, present, level, scale, status);
}

/* Absolute menu point: fraction of the landscape view, in engine-viewport pixels.
 * Input's screen size is the physical backbuffer (r10 make_backbuffer). The menu
 * hit-tests the selected FullscreenViewport, which is smaller when potato or a
 * carried profile is active (r10_scene_base_size). r10_fit is the same letterbox
 * the present uses. Equal size and aspect stay an identity map. */
/* The live letterbox of the menu viewport (see pointer_viewport_point). */
static int pointer_viewport_fit(int *vw_out, int *vh_out, int *dw_out, int *dh_out,
    int32_t *left, int32_t *top, int32_t *fitted_w, int32_t *fitted_h, int *sw_out, int *sh_out)
{
    int sw, sh;
    void_input_screen_size(&sw, &sh);
    if (sw <= 0 || sh <= 0) return 0;
    int vw = sw, vh = sh;
    uint32_t base[2];
    if (r10_scene_base_size && r10_scene_base_size((uint32_t)sw, (uint32_t)sh, base) &&
        base[0] >= 8 && base[1] >= 8 && base[0] <= 8192 && base[1] <= 8192) {
        vw = (int)base[0];
        vh = (int)base[1];
    }
    int dw = sw, dh = sh;
    int window_w = 0, window_h = 0;
    if (void_android_display_size(&window_w, &window_h) && window_w > 0 && window_h > 0) {
        /* The view is landscape. The native window can still be the portrait panel. */
        dw = window_w > window_h ? window_w : window_h;
        dh = window_w > window_h ? window_h : window_w;
    }
    int32_t left_, top_, fitted_w_, fitted_h_;
    r10_fit((uint32_t)vw, (uint32_t)vh, (uint32_t)dw, (uint32_t)dh, &left_, &top_, &fitted_w_, &fitted_h_);
    if (fitted_w_ <= 0 || fitted_h_ <= 0) return 0;
    *vw_out = vw; *vh_out = vh; *dw_out = dw; *dh_out = dh; *sw_out = sw; *sh_out = sh;
    *left = left_; *top = top_; *fitted_w = fitted_w_; *fitted_h = fitted_h_;
    return 1;
}
static int pointer_viewport_point(float x, float y, int *ix, int *iy, float *raw_per_fraction_y)
{
    int vw, vh, dw, dh, sw, sh;
    int32_t left, top, fitted_w, fitted_h;
    if (!pointer_viewport_fit(&vw, &vh, &dw, &dh, &left, &top, &fitted_w, &fitted_h, &sw, &sh)) return 0;
    if (raw_per_fraction_y) *raw_per_fraction_y = (float)dh * vh / fitted_h;
    float px = x * (float)dw, py = y * (float)dh;
    float u = (px - (float)left) / (float)fitted_w, v = (py - (float)top) / (float)fitted_h;
    if (u < 0.f || v < 0.f || u >= 1.f || v >= 1.f) return 0;
    int ox = (int)(u * (float)vw), oy = (int)(v * (float)vh);
    if (ox < 0) ox = 0;
    if (oy < 0) oy = 0;
    if (ox >= vw) ox = vw - 1;
    if (oy >= vh) oy = vh - 1;
    if (vw != sw || vh != sh) {
        static int logged;
        if (!logged) {
            void_log("[pointer] menu viewport %dx%d (screen %dx%d, view %dx%d)", vw, vh, sw, sh, dw, dh);
            logged = 1;
        }
    }
    *ix = ox;
    *iy = oy;
    return 1;
}

JNIEXPORT jboolean JNICALL Java_org_bioshock2_port_GameActivity_nativePointer(JNIEnv *env, jclass type,
    jfloat x, jfloat y, jboolean relative)
{
    (void)env; (void)type;
    if (!isfinite(x) || !isfinite(y) || fabsf(x) > 4 || fabsf(y) > 4) return JNI_FALSE;
    int w, h;
    void_input_screen_size(&w, &h);
    if (w <= 0 || h <= 0) return JNI_FALSE;
    if (relative) {
        float dx = x * w + pointer_remainder_x, dy = y * h + pointer_remainder_y;
        int ix = (int)dx, iy = (int)dy;
        pointer_remainder_x = dx - ix; pointer_remainder_y = dy - iy;
        void_input_mouse_move(ix, iy);
        return JNI_TRUE;
    }
    if (x < 0.f || y < 0.f || x >= 1.f || y >= 1.f) return JNI_FALSE;
    int ix, iy;
    if (!pointer_viewport_point(x, y, &ix, &iy, NULL)) return JNI_FALSE;
    void_input_mouse_warp(ix, iy);
    return JNI_TRUE;
}
JNIEXPORT void JNICALL Java_org_bioshock2_port_GameControls_nativeMenuGeometry(JNIEnv *env, jclass type,
    jfloat density, jfloat view_height)
{
    (void)env; (void)type;
    int x, y; float raw_per_fraction_y = 0;
    if (isfinite(density) && density > 0 && density <= 8 && isfinite(view_height) && view_height > 0 &&
        pointer_viewport_point(.5f, .5f, &x, &y, &raw_per_fraction_y))
        void_input_menu_geometry(48.f * density * raw_per_fraction_y / view_height);
}

/* ComboLock, the console movie (1280x720 stage; UiTouchInput.COMBO_LOCK only).
 * Dial rows and arrow centres in stage px. The view<->stage map is the movie's
 * live mouse fit (stage = viewport px * scale + offset), published by the VM
 * owner; nothing here assumes the 1320x600 viewport the owner measured. */
#define COMBO_ROWS 4
static const float combo_row_y[COMBO_ROWS] = {132.25f, 217.75f, 302.f, 386.25f};
static const float combo_left_x = 594.f, combo_right_x = 715.2f;
static const float combo_digit_left = 627.f, combo_digit_right = 681.f;
static const float combo_hit_x0 = 470.f, combo_hit_x1 = 840.f, combo_hit_dy = 40.f;
extern int void_bioshock_combo_fit(float scale[2], float *offset_y) __attribute__((weak));

/* View fraction -> stage px, through the integer viewport point nativePointer warps to. */
static int combo_stage_point(float x, float y, float stage[2])
{
    int ix, iy;
    float scale[2], offset_y = 0;
    if (!isfinite(x) || !isfinite(y) || x < 0.f || y < 0.f || x >= 1.f || y >= 1.f) return 0;
    if (!pointer_viewport_point(x, y, &ix, &iy, NULL)) return 0;
    if (!void_bioshock_combo_fit || !void_bioshock_combo_fit(scale, &offset_y)) return 0;
    stage[0] = (float)ix * scale[0];
    stage[1] = (float)iy * scale[1] + offset_y;
    return 1;
}

/* The dial row (0..3) under a view point, else -1. side: -1 left arrow, 0 the digit, 1 right arrow. */
static int combo_hit(float x, float y, int *side)
{
    float stage[2];
    if (!combo_stage_point(x, y, stage) || stage[0] < combo_hit_x0 || stage[0] > combo_hit_x1) return -1;
    int row = -1;
    for (int i = 0; i < COMBO_ROWS; ++i)
        if (fabsf(stage[1] - combo_row_y[i]) <= combo_hit_dy) { row = i; break; }
    *side = stage[0] < combo_digit_left ? -1 : stage[0] > combo_digit_right ? 1 : 0;
    return row;
}

/* A dial arrow centre (dir +1 right, -1 left) as a view fraction and the integer
 * viewport px it warps to; the same live fit values as combo_stage_point. */
static int combo_arrow(int row, int dir, float view[2], int px[2])
{
    int vw, vh, dw, dh, sw, sh;
    int32_t left, top, fitted_w, fitted_h;
    float scale[2], offset_y = 0;
    if (row < 0 || row >= COMBO_ROWS || (dir != 1 && dir != -1)) return 0;
    if (!void_bioshock_combo_fit || !void_bioshock_combo_fit(scale, &offset_y) ||
        !pointer_viewport_fit(&vw, &vh, &dw, &dh, &left, &top, &fitted_w, &fitted_h, &sw, &sh)) return 0;
    float sx = dir > 0 ? combo_right_x : combo_left_x;
    /* Round to the viewport pixel the warp truncates to, so the click lands where logged. */
    px[0] = (int)lroundf(sx / scale[0]);
    px[1] = (int)lroundf((combo_row_y[row] - offset_y) / scale[1]);
    if (px[0] < 0 || px[1] < 0 || px[0] >= vw || px[1] >= vh) return 0;
    /* The pixel centre survives pointer_viewport_point's own truncation. */
    view[0] = ((float)left + ((float)px[0] + .5f) / (float)vw * (float)fitted_w) / (float)dw;
    view[1] = ((float)top + ((float)px[1] + .5f) / (float)vh * (float)fitted_h) / (float)dh;
    if (!isfinite(view[0]) || !isfinite(view[1]) || view[0] < 0.f || view[1] < 0.f || view[0] >= 1.f || view[1] >= 1.f) return 0;
    return 1;
}

/* UiTouchInput.MAP_DRAG (maps_<level>.swf, the same rect in every map): the invisible hit button
 * that pans the map while its button is held (stage x 113..1167, y 132..520) and the zoom button
 * (x 1101..1155, y 296..346: 1101, 296 is its top left corner, checked on a device screenshot).
 * Stage px as combo_row_y: 1280x720. */
#define MAP_DRAG_X0 113.f
#define MAP_DRAG_X1 1167.f
#define MAP_DRAG_Y0 132.f
#define MAP_DRAG_Y1 520.f
#define MAP_ZOOM_X0 1101.f
#define MAP_ZOOM_X1 1155.f
#define MAP_ZOOM_Y0 296.f
#define MAP_ZOOM_Y1 346.f
#define MAP_ZOOM_X 1128.f
#define MAP_ZOOM_Y 321.f

/* 0 outside, 1 the map's drag hit button, 2 its zoom button, for a view fraction. */
static int map_hit(float x, float y)
{
    float stage[2];
    if (!combo_stage_point(x, y, stage)) return 0;
    if (stage[0] >= MAP_ZOOM_X0 && stage[0] <= MAP_ZOOM_X1 && stage[1] >= MAP_ZOOM_Y0 && stage[1] <= MAP_ZOOM_Y1) return 2;
    return stage[0] >= MAP_DRAG_X0 && stage[0] <= MAP_DRAG_X1 && stage[1] >= MAP_DRAG_Y0 && stage[1] <= MAP_DRAG_Y1;
}

/* A stage px as a view fraction and the integer viewport px it warps to; the live fit of combo_stage_point. */
static int map_zoom_point(float view[2], int px[2])
{
    int vw, vh, dw, dh, sw, sh;
    int32_t left, top, fitted_w, fitted_h;
    float scale[2], offset_y = 0;
    if (!void_bioshock_combo_fit || !void_bioshock_combo_fit(scale, &offset_y) ||
        !pointer_viewport_fit(&vw, &vh, &dw, &dh, &left, &top, &fitted_w, &fitted_h, &sw, &sh)) return 0;
    /* Round to the viewport pixel the warp truncates to, so the click lands where logged. */
    px[0] = (int)lroundf(MAP_ZOOM_X / scale[0]);
    px[1] = (int)lroundf((MAP_ZOOM_Y - offset_y) / scale[1]);
    if (px[0] < 0 || px[1] < 0 || px[0] >= vw || px[1] >= vh) return 0;
    /* The pixel centre survives pointer_viewport_point's own truncation. */
    view[0] = ((float)left + ((float)px[0] + .5f) / (float)vw * (float)fitted_w) / (float)dw;
    view[1] = ((float)top + ((float)px[1] + .5f) / (float)vh * (float)fitted_h) / (float)dh;
    return isfinite(view[0]) && isfinite(view[1]) && view[0] >= 0.f && view[1] >= 0.f && view[0] < 1.f && view[1] < 1.f;
}

/* UiTouchInput.COMBO_LOCK: the dial row (0..3, else -1) under a view point; out[0]
 * is -1 left arrow, 0 the digit, 1 right arrow. */
JNIEXPORT jint JNICALL Java_org_bioshock2_port_GameControls_nativeComboHit(JNIEnv *env, jclass type,
    jfloat x, jfloat y, jintArray out)
{
    (void)env; (void)type;
    int side = 0, row = combo_hit(x, y, &side);
    if (out) {
        jint value = side;
        (*env)->SetIntArrayRegion(env, out, 0, 1, &value);
    }
    return row;
}
/* The view point of a dial arrow centre (+1 right, -1 left), or JNI_FALSE without a live fit. */
JNIEXPORT jboolean JNICALL Java_org_bioshock2_port_GameControls_nativeComboArrow(JNIEnv *env, jclass type,
    jint row, jint dir, jfloatArray out)
{
    (void)env; (void)type;
    float view[2];
    int px[2];
    if (!out || !combo_arrow(row, dir, view, px)) return JNI_FALSE;
    jfloat values[2] = {view[0], view[1]};
    (*env)->SetFloatArrayRegion(env, out, 0, 2, values);
    void_log("[touch-menu] combo row=%d dir=%s arrow=<%d,%d>", row, dir > 0 ? "+1" : "-1", px[0], px[1]);
    return JNI_TRUE;
}
/* UiTouchInput.MAP_DRAG: 0 outside the map, 1 its drag hit button, 2 its zoom button. */
JNIEXPORT jint JNICALL Java_org_bioshock2_port_GameControls_nativeMapHit(JNIEnv *env, jclass type,
    jfloat x, jfloat y)
{
    (void)env; (void)type;
    return map_hit(x, y);
}
/* The view point of the map's zoom button centre, or JNI_FALSE without a live fit. */
JNIEXPORT jboolean JNICALL Java_org_bioshock2_port_GameControls_nativeMapZoomPoint(JNIEnv *env, jclass type,
    jfloatArray out)
{
    (void)env; (void)type;
    float view[2];
    int px[2];
    if (!out || !map_zoom_point(view, px)) return JNI_FALSE;
    jfloat values[2] = {view[0], view[1]};
    (*env)->SetFloatArrayRegion(env, out, 0, 2, values);
    void_log("[touch-menu] map zoom button=<%d,%d>", px[0], px[1]);
    return JNI_TRUE;
}
/* ------------------------------------------------------------- audio */
static AAudioStream *stream;
static pthread_mutex_t audio_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t stream_pause_state;
static uint64_t audio_short_writes, audio_dropped_frames, audio_errors;
static unsigned audio_zero_chunks;
#define AUDIO_PRIME_FRAMES 1440u       /* Three 10 ms mixer chunks at 48 kHz. */
/* shortcut: retry low latency only after process restart; revisit for route-aware retries. */
static int audio_normal_output;

/* Read once at stream setup; default 120 ms, explicit overrides retained.
 * Pixel's 58 ms queue cannot cover the observed 70-330 ms guest hitches. */
static pthread_once_t audio_buffer_once = PTHREAD_ONCE_INIT;
static int32_t audio_configured_frames;
static void audio_buffer_init(void)
{
    int32_t frames = 5760;
    const char *value = getenv("BIOSHOCK_AAUDIO_BUFFER_FRAMES");
    if (value && *value) {
        char *end;
        long long parsed = strtoll(value, &end, 10);
        if (end != value && !*end)
            frames = parsed < 192 ? 192 : parsed > 9600 ? 9600 : (int32_t)parsed;
    }
    audio_configured_frames = frames;
    void_log("[audio] sink buffer policy frames=%d default=5760 (120 ms at 48000 Hz)", frames);
}
static int32_t audio_buffer_frames(void)
{
    pthread_once(&audio_buffer_once, audio_buffer_init);
    return audio_configured_frames;
}
static int32_t audio_round_buffer_frames(int32_t frames, int32_t burst)
{
    if (burst <= 0) return frames;
    int64_t rounded = ((int64_t)frames + burst - 1) / burst * burst;
    return rounded <= INT32_MAX ? (int32_t)rounded : frames;
}

static void audio_close_stream(void)
{
    if (stream) {
        AAudioStream_requestStop(stream);
        AAudioStream_close(stream);
    }
    stream = NULL;
    audio_zero_chunks = 0;
}

/* A changed output route (a Bluetooth headset arriving or leaving, a plug, the
 * system capturing the output) or a restarted audio server disconnects the
 * stream while the game runs: a write or an open fails. The next chunk reopens on
 * the current route; an open that fails, or a stream that fails within a second
 * of opening, is retried 20 ms, 40 ms, ... up to 2 s later while the DirectSound
 * mixer keeps pacing the game's buffers (no open attempt every 10 ms chunk).
 * The unwritten tail of the chunk that hit the disconnect starts the next stream.
 * Losses and returns are logged at most 8 lines per 10 s, for the whole session
 * (the old writer logged only the first 4 errors of the process). Transferred
 * from Heroes V (wiki note 13, A6). */
#define AUDIO_RETRY_FIRST_NS 20000000LL
#define AUDIO_RETRY_MAX_NS 2000000000LL
static int64_t audio_retry_at, audio_retry_delay, audio_stream_opened, audio_lost_at, audio_log_window;
static unsigned audio_lost_attempts, audio_log_count;
static uint64_t audio_lost_frames, audio_reconnects;
#define AUDIO_PENDING_FRAMES 480u
static int16_t audio_pending[2 * AUDIO_PENDING_FRAMES];
static uint32_t audio_pending_frames;
static uint64_t audio_pending_state;
/* QA: <userdata>/audio_fault, read at most once a second, holds "disconnect [n]"
 * (the next n writes fail with AAUDIO_ERROR_DISCONNECTED) or "unavailable [n]"
 * (the next n opens fail with AAUDIO_ERROR_UNAVAILABLE). The file is removed;
 * where it cannot be, the same text does not apply again. */
static unsigned audio_fault_writes, audio_fault_opens;
static int64_t audio_fault_polled;
static char audio_fault_last[64];

static int64_t audio_now(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000000000LL + now.tv_nsec;
}

/* Only dsound.c's native mixer calls this. Its independent shared stream is
 * mixed by Android with FMOD/WASAPI. The former single blocking sink appended
 * movie PCM (and idle DirectSound silence) to FMOD's timeline indefinitely.
 * No VM access, shared audio_lock, or FMOD stream state on this path. */
static AAudioStream *dsound_stream;
static uint64_t dsound_pause, dsound_frames, dsound_short, dsound_dropped;
static int64_t dsound_retry_at;
static unsigned dsound_error_logs;

static void dsound_output_close(void)
{
    if (!dsound_stream) return;
    AAudioStream_requestStop(dsound_stream);
    AAudioStream_close(dsound_stream);
    dsound_stream = NULL;
}

static uint32_t dsound_output_write(const int16_t *frames, uint32_t count, uint64_t pause)
{
    uint32_t written = 0;
    int64_t deadline = audio_now() + 100000000LL;
    while (dsound_stream && written < count && void_audio_pause_state() == pause) {
        int64_t left = deadline - audio_now();
        if (left <= 0) break;
        aaudio_result_t n = AAudioStream_write(dsound_stream, frames + 2u * written,
            (int32_t)(count - written), left < 20000000LL ? left : 20000000LL);
        if (n < 0) {
            if (++dsound_error_logs <= 8)
                void_log("[audio] dsound stream error=%d; retry in 200 ms (first 8 errors logged)", (int)n);
            dsound_output_close();
            dsound_retry_at = audio_now() + 200000000LL;
            break;
        }
        if ((uint32_t)n < count - written) ++dsound_short;
        written += (uint32_t)n;
        if (!n) usleep(1000);
    }
    return written;
}

void void_audio_output_dsound(const int16_t *frames, uint32_t count)
{
    uint64_t pause = void_audio_pause_state();
    if (dsound_stream && (pause != dsound_pause || !count)) {
        void_log("[audio] dsound output closed reason=%s underruns=%d short_writes=%llu dropped_frames=%llu",
            count ? "lifecycle" : "idle", (int)AAudioStream_getXRunCount(dsound_stream),
            (unsigned long long)dsound_short, (unsigned long long)dsound_dropped);
        dsound_output_close();
    }
    if (!count || (pause & 1u)) return;
    if (!dsound_stream && audio_now() < dsound_retry_at) { dsound_dropped += count; return; }
    if (!dsound_stream) {
        AAudioStreamBuilder *builder = NULL;
        aaudio_result_t result = AAudio_createStreamBuilder(&builder);
        if (result == AAUDIO_OK) {
            AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_I16);
            AAudioStreamBuilder_setChannelCount(builder, 2);
            AAudioStreamBuilder_setSampleRate(builder, 48000);
            AAudioStreamBuilder_setSharingMode(builder, AAUDIO_SHARING_MODE_SHARED);
            AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_NONE);
            AAudioStreamBuilder_setBufferCapacityInFrames(builder, audio_buffer_frames());
            result = AAudioStreamBuilder_openStream(builder, &dsound_stream);
            AAudioStreamBuilder_delete(builder);
        }
        if (result == AAUDIO_OK) {
            int32_t target = audio_round_buffer_frames(audio_buffer_frames(),
                AAudioStream_getFramesPerBurst(dsound_stream));
            int32_t capacity = AAudioStream_getBufferCapacityInFrames(dsound_stream);
            if (capacity > 0 && target > capacity) target = capacity;
            AAudioStream_setBufferSizeInFrames(dsound_stream, target);
            if (AAudioStream_getSampleRate(dsound_stream) != 48000 ||
                AAudioStream_getChannelCount(dsound_stream) != 2 ||
                AAudioStream_getFormat(dsound_stream) != AAUDIO_FORMAT_PCM_I16)
                result = AAUDIO_ERROR_INVALID_FORMAT;
            else result = AAudioStream_requestStart(dsound_stream);
        }
        if (result != AAUDIO_OK) {
            dsound_output_close();
            dsound_retry_at = audio_now() + 200000000LL;
            dsound_dropped += count;
            if (++dsound_error_logs <= 8)
                void_log("[audio] dsound output unavailable=%d; retry in 200 ms (first 8 errors logged)", (int)result);
            return;
        }
        dsound_pause = pause;
        dsound_retry_at = 0;
        void_log("[audio] dsound isolated shared output rate=48000 channels=2 buffer=%d burst=%d; Android mixes with WASAPI",
            (int)AAudioStream_getBufferSizeInFrames(dsound_stream),
            (int)AAudioStream_getFramesPerBurst(dsound_stream));
        /* Establish jitter margin after Start, which may discard pre-start PCM. */
        static const int16_t silence[960] = {0};
        int32_t prime = AAudioStream_getBufferSizeInFrames(dsound_stream);
        while (dsound_stream && prime > 0) {
            uint32_t n = prime < 480 ? (uint32_t)prime : 480u;
            if (dsound_output_write(silence, n, pause) != n) break;
            prime -= (int32_t)n;
        }
    }
    uint32_t written = dsound_output_write(frames, count, pause);
    if (written < count && dsound_stream && void_audio_pause_state() == pause) {
        if (++dsound_error_logs <= 8)
            void_log("[audio] dsound write timeout; retry in 200 ms (first 8 errors logged)");
        dsound_output_close();
        dsound_retry_at = audio_now() + 200000000LL;
    }
    dsound_dropped += count - written;
    dsound_frames += written;
    if (dsound_frames >= 480000u) {
        dsound_frames = 0;
        void_log("[audio] dsound last 10 s: underruns=%d short_writes=%llu dropped_frames=%llu",
            dsound_stream ? (int)AAudioStream_getXRunCount(dsound_stream) : -1,
            (unsigned long long)dsound_short, (unsigned long long)dsound_dropped);
    }
}

static int audio_may_log(int64_t now)
{
    if (!audio_log_window || now - audio_log_window >= 10000000000LL) {
        if (audio_log_count > 8) void_log("[audio] %u more loss/return lines suppressed", audio_log_count - 8);
        audio_log_window = now;
        audio_log_count = 0;
    }
    return ++audio_log_count <= 8;
}

static void audio_fault_poll(int64_t now)
{
    if (audio_fault_polled && now - audio_fault_polled < 1000000000LL) return;
    audio_fault_polled = now;
    char path[1200], line[64] = "", kind[16] = "";
    snprintf(path, sizeof path, "%s/audio_fault", data_dir);
    FILE *file = fopen(path, "r");
    if (!file) return;
    if (!fgets(line, sizeof line, file)) line[0] = 0;
    fclose(file);
    if (unlink(path)) {
        if (!strcmp(line, audio_fault_last)) return;
        snprintf(audio_fault_last, sizeof audio_fault_last, "%s", line);
    }
    unsigned count = 1;
    if (sscanf(line, "%15s %u", kind, &count) < 1) return;
    if (count > 1000) count = 1000;
    if (!strcmp(kind, "disconnect")) audio_fault_writes = count;
    else if (!strcmp(kind, "unavailable")) audio_fault_opens = count;
    else { void_log("[audio] fault injection: unknown request '%s'", kind); return; }
    void_log("[audio] fault injection: %s x%u", kind, count);
}

static void audio_mark_lost(int64_t now)
{
    if (audio_lost_at) return;
    audio_lost_at = now;
    audio_lost_attempts = 0;
    audio_lost_frames = 0;
}

/* An open, prime or start failed: the output is unavailable for now. */
static void audio_open_failed(aaudio_result_t error)
{
    int64_t now = audio_now();
    ++audio_errors;
    audio_mark_lost(now);
    ++audio_lost_attempts;
    audio_retry_delay = !audio_retry_delay ? AUDIO_RETRY_FIRST_NS :
        audio_retry_delay < AUDIO_RETRY_MAX_NS / 2 ? audio_retry_delay * 2 : AUDIO_RETRY_MAX_NS;
    audio_retry_at = now + audio_retry_delay;
    if (audio_may_log(now))
        void_log("[audio] output unavailable: error %d (%s); next attempt in %lld ms", (int)error,
                 AAudio_convertResultToText(error), (long long)(audio_retry_delay / 1000000));
    audio_close_stream();
}

/* A running stream failed (a write: the route changed): reopen at the next chunk. */
static void audio_close_failed(aaudio_result_t error)
{
    int64_t now = audio_now();
    if (stream && audio_stream_opened && now - audio_stream_opened < 1000000000LL) {
        audio_open_failed(error);
        return;
    }
    ++audio_errors;
    audio_mark_lost(now);
    audio_retry_at = 0;
    audio_retry_delay = 0;
    if (audio_may_log(now))
        void_log("[audio] stream error %d (%s); reopening on next chunk", (int)error, AAudio_convertResultToText(error));
    audio_close_stream();
}

/* A timed-out write can accept a prefix. Never resend it or silently discard
 * the suffix; retry within a bounded budget, with no guest VM lock held. After
 * a failed write the suffix of game PCM (keep_tail) waits for the next stream. */
static uint32_t audio_write_frames(const int16_t *frames, uint32_t count, int keep_tail)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    int64_t deadline = (int64_t)now.tv_sec * 1000000000LL + now.tv_nsec + 100000000LL;
    uint32_t written = 0;
    uint64_t pause = stream_pause_state;
    int failed = 0;
    while (stream && written < count && void_audio_pause_state() == pause) {
        clock_gettime(CLOCK_MONOTONIC, &now);
        int64_t remaining = deadline - ((int64_t)now.tv_sec * 1000000000LL + now.tv_nsec);
        if (remaining <= 0) break;
        aaudio_result_t result;
        if (audio_fault_writes) {
            --audio_fault_writes;
            result = AAUDIO_ERROR_DISCONNECTED;
            void_log("[audio] fault injection: write fails with %d", (int)result);
        } else {
            result = AAudioStream_write(stream, frames + written * 2,
                (int32_t)(count - written), remaining < 20000000LL ? remaining : 20000000LL);
        }
        if (result < 0) { audio_close_failed(result); failed = 1; break; }
        if ((uint32_t)result < count - written) ++audio_short_writes;
        written += (uint32_t)result;
        if (!result) usleep(1000);
    }
    if (written < count && void_audio_pause_state() == pause) {
        uint32_t left = count - written;
        if (failed && keep_tail && !audio_retry_at) {   /* kept only for an immediate reopen */
            uint32_t keep = left < AUDIO_PENDING_FRAMES ? left : AUDIO_PENDING_FRAMES;
            memmove(audio_pending, frames + (size_t)written * 2, (size_t)keep * 2 * sizeof *frames);
            audio_pending_frames = keep;
            audio_pending_state = pause;
            left -= keep;
        }
        if (left) {
            if (audio_dropped_frames < 1920)
                void_log("[audio] discarded %u unwritten frames after timeout/error", left);
            audio_dropped_frames += left;
            if (failed) audio_lost_frames += left;
        }
    }
    return written;
}

static aaudio_result_t audio_start_stream(uint64_t pause, int32_t capacity_requested, int32_t override)
{
    int32_t capacity = AAudioStream_getBufferCapacityInFrames(stream);
    int32_t burst = AAudioStream_getFramesPerBurst(stream);
    int32_t target = override ? audio_round_buffer_frames(override, burst) : (int32_t)AUDIO_PRIME_FRAMES;
    int32_t requested = target;
    if (!override && burst > requested / 2 && burst <= INT32_MAX / 2) requested = burst * 2;
    if (capacity > 0 && requested > capacity) requested = capacity;
    aaudio_result_t configured = AAudioStream_setBufferSizeInFrames(stream, requested);
    int32_t size = AAudioStream_getBufferSizeInFrames(stream);
    uint32_t prime = size > 0 && size < target ? (uint32_t)size : (uint32_t)target;
    void_log("[audio] output capacity=%d buffer=%d burst=%d requested=%d configured=%d prime=%u rate=%d mode=%d",
             capacity, size, burst, requested, configured, prime,
             AAudioStream_getSampleRate(stream), AAudioStream_getPerformanceMode(stream));
    if (override)
        void_log("[audio] override buffer_frames=%d capacity_requested=%d target=%d", override, capacity_requested, target);
    if (void_audio_pause_state() != pause) { audio_close_stream(); return AAUDIO_OK; }
    aaudio_result_t result = AAudioStream_requestStart(stream);
    if (result < 0) return result;
    /* Start can discard pre-start PCM. Fill the live output, so the 10 ms
     * producer uses the buffer's jitter margin instead of leaving it empty. */
    static const int16_t silence[2 * AUDIO_PRIME_FRAMES] = {0};
    while (stream && prime && void_audio_pause_state() == pause) {
        uint32_t chunk = prime < AUDIO_PRIME_FRAMES ? prime : AUDIO_PRIME_FRAMES;
        if (audio_write_frames(silence, chunk, 0) != chunk) break;
        prime -= chunk;
    }
    /* A prime write that failed already closed the stream and scheduled the retry. */
    return AAUDIO_OK;
}

void void_audio_output(const int16_t *frames, uint32_t count)
{
    pthread_mutex_lock(&audio_lock);
    uint64_t pause = void_audio_pause_state();
    /* Pause retains queued PCM; a fresh foreground epoch needs a fresh stream. */
    if (stream && pause != stream_pause_state) audio_close_stream();
    if (audio_pending_frames && pause != audio_pending_state) audio_pending_frames = 0;
    if (pause & 1u) {
        /* mixer_main already paces every chunk, including in the background;
           the next foreground epoch opens on whatever route is current. */
        audio_retry_at = 0;
        audio_retry_delay = 0;
        audio_lost_at = 0;
        pthread_mutex_unlock(&audio_lock);
        return;
    }
    int64_t now = audio_now();
    audio_fault_poll(now);
    if (!stream && audio_retry_at && now < audio_retry_at) {
        /* The output is gone: the mixer's clock keeps the game's buffers moving. */
        audio_dropped_frames += count + audio_pending_frames;
        audio_lost_frames += count + audio_pending_frames;
        audio_pending_frames = 0;
        pthread_mutex_unlock(&audio_lock);
        return;
    }
    if (!stream) {
        AAudioStreamBuilder *b = NULL;
        aaudio_result_t created = AAUDIO_ERROR_UNAVAILABLE;
        if (audio_fault_opens) {
            --audio_fault_opens;
            void_log("[audio] fault injection: open fails with %d", (int)created);
        } else created = AAudio_createStreamBuilder(&b);
        if (created == AAUDIO_OK) {
            AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
            AAudioStreamBuilder_setChannelCount(b, 2);
            AAudioStreamBuilder_setSampleRate(b, 48000);
            int32_t override = audio_buffer_frames();
            int32_t capacity_requested = override ? override : (int32_t)AUDIO_PRIME_FRAMES;
            AAudioStreamBuilder_setBufferCapacityInFrames(b, capacity_requested);
            AAudioStreamBuilder_setPerformanceMode(b, audio_normal_output ?
                AAUDIO_PERFORMANCE_MODE_NONE : AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
            aaudio_result_t result = AAudioStreamBuilder_openStream(b, &stream);
            /* The route can change on EACH open. Recheck after at most two
             * aligned reopens; continued churn explicitly falls back to the
             * original policy for this stream, never an unaligned override. */
            for (unsigned align = 0; result == AAUDIO_OK && override; ++align) {
                int32_t rounded = audio_round_buffer_frames(override, AAudioStream_getFramesPerBurst(stream));
                if (rounded == capacity_requested) break;
                void_log("[audio] override capacity=%d buffer=%d burst=%d capacity_requested=%d setup=burst-round-reopen",
                    AAudioStream_getBufferCapacityInFrames(stream), AAudioStream_getBufferSizeInFrames(stream),
                    AAudioStream_getFramesPerBurst(stream), capacity_requested);
                audio_close_stream();
                if (align == 2) {
                    void_log("[audio] override alignment unstable; using legacy buffer policy for this stream");
                    override = 0;
                    capacity_requested = AUDIO_PRIME_FRAMES;
                } else capacity_requested = rounded;
                AAudioStreamBuilder_setBufferCapacityInFrames(b, capacity_requested);
                result = AAudioStreamBuilder_openStream(b, &stream);
            }
            if (result == AAUDIO_OK) {
                stream_pause_state = pause;
                audio_stream_opened = audio_now();
                result = audio_start_stream(pause, capacity_requested, override);
                if (result < 0) audio_open_failed(result);
            } else { stream = NULL; audio_open_failed(result); }
            AAudioStreamBuilder_delete(b);
        } else audio_open_failed(created);
        if (!stream) {
            if (void_audio_pause_state() == pause) {
                audio_dropped_frames += count + audio_pending_frames;
                if (audio_lost_at) audio_lost_frames += count + audio_pending_frames;
            }
            audio_pending_frames = 0;
            pthread_mutex_unlock(&audio_lock);
            return;
        }
        /* The delay is kept: a stream that fails again within a second backs off further. */
        audio_retry_at = 0;
        if (audio_lost_at) {
            int64_t back = audio_now();
            ++audio_reconnects;
            /* The return is always logged, with the number of loss lines the limit hid before it: one return
               follows each loss, and an output that fails again within a second backs off. */
            unsigned hidden = audio_may_log(back) ? 0 : audio_log_count - 9;
            void_log("[audio] output back after %lld ms: %u failed opens, %llu frames not played, reconnect %llu, %u loss lines not shown",
                     (long long)((back - audio_lost_at) / 1000000), audio_lost_attempts,
                     (unsigned long long)audio_lost_frames, (unsigned long long)audio_reconnects, hidden);
            audio_lost_at = 0;
        }
    }
    if (audio_pending_frames) {
        /* The tail of the chunk that hit the disconnect plays first. */
        uint32_t pending = audio_pending_frames;
        audio_pending_frames = 0;
        (void)audio_write_frames(audio_pending, pending, 0);
    }
    uint32_t written = audio_write_frames(frames, count, 1);
    static FILE *pcm_capture;
    static uint64_t pcm_capture_bytes;
    static unsigned pcm_capture_segment;
    static int pcm_capture_unavailable;
    if (!pcm_capture && !pcm_capture_unavailable && pcm_capture_segment < 4) {
        char path[1100];
        snprintf(path, sizeof path, "%s/capture-pcm-enabled", data_dir);
        FILE *enabled = fopen(path, "rb");
        if (enabled) {
            fclose(enabled);
            snprintf(path, sizeof path, "%s/bioshock-output-s16le-48000-stereo-%02u.pcm", data_dir, pcm_capture_segment);
            pcm_capture = fopen(path, "wb");
            if (pcm_capture) void_log("[audio-capture] output PCM path=%s", path);
            else void_log("[audio-capture] cannot open %s", path);
        } else pcm_capture_unavailable = 1;
    }
    if (pcm_capture && written) {
        pcm_capture_bytes += fwrite(frames, sizeof(int16_t), (size_t)written * 2, pcm_capture) * sizeof(int16_t);
        fflush(pcm_capture);
        if (pcm_capture_bytes >= 64000000u) {
            fclose(pcm_capture);
            pcm_capture = NULL;
            pcm_capture_bytes = 0;
            ++pcm_capture_segment;
            void_log("[audio-capture] completed segment %u of 4", pcm_capture_segment);
        }
    }
    if (written || void_audio_pause_state() != pause) audio_zero_chunks = 0;
    else if (stream && count && !audio_normal_output && ++audio_zero_chunks == 3) {
        audio_normal_output = 1;
        ++audio_errors;
        void_log("[audio] low latency stream stalled for 3 chunks; using normal output until process exit");
        audio_close_stream();
    }
    /* Level of what reached the device, every 10 s of audio: silence or
     * underruns show up in the log rather than only by ear. */
    static uint32_t level_frames;
    static double level_sum;
    static int level_peak;
    for (uint32_t i = 0; i < written * 2; ++i) {
        int v = frames[i] < 0 ? -frames[i] : frames[i];
        if (v > level_peak) level_peak = v;
        level_sum += (double)frames[i] * frames[i];
    }
    level_frames += written;
    if (level_frames >= 48000u * 10u) {
        void_log("[audio] last 10 s: peak %d, rms %.0f, underruns %d, short writes %llu, dropped frames %llu, errors %llu", level_peak,
                 sqrt(level_sum / (2.0 * level_frames)), stream ? (int)AAudioStream_getXRunCount(stream) : -1,
                 (unsigned long long)audio_short_writes, (unsigned long long)audio_dropped_frames,
                 (unsigned long long)audio_errors);
        level_frames = 0;
        level_sum = 0;
        level_peak = 0;
    }
    pthread_mutex_unlock(&audio_lock);
}
#endif
