/* BIOSHOCK_WINDOW_BUFFER in android/render10/r10_vulkan.c: the real swap chain functions and the placement of the present pass (cut out
 * by tests/test_window_buffer.py into cut.inc) against a small model of an Android window: random window and picture sizes, HOME, new
 * surfaces, rotation, changed resolution, and platforms that behave worse than expected.
 * Usage: test_window_buffer <mode 0..2> <platform 0..4> <seed> <steps> */
#include <math.h>
#include <stdarg.h>
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_ANDROID_KHR
#include "vulkan/vulkan.h"
#include "r10.h"

static uint64_t rng;
static uint32_t rnd(uint32_t n) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (uint32_t)((rng >> 11) % n); }
static int test_mode, failures;
static uint64_t now_ns = 1;
void void_log(const char *f, ...) { (void)f; }
int r10_env_int(const char *name, int fallback, int lo, int hi) { (void)lo; (void)hi; return strcmp(name, "BIOSHOCK_WINDOW_BUFFER") ? fallback : test_mode; }
uint64_t r10_now_ns(void) { return now_ns; }
static void fail(const char *what) { if (failures++ < 5) printf("  FAIL %s\n", what); }

/* ------------------------------------------------------------------ the platform */
enum { GOOD, SURFACE_TELLS_BUFFERS, WINDOW_TELLS_BUFFERS, NO_SMALL_CHAIN, SMALL_ALWAYS_OUT_OF_DATE };
static int platform;
typedef struct ANativeWindow { uint32_t w, h, buffer_w, buffer_h; } ANativeWindow;   /* as the window lies */
static ANativeWindow window = { 2780, 1264 };
static VkSurfaceTransformFlagBitsKHR transform = VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR;
static uint32_t serial_now = 1, max_extent = 16384;
static int window_there = 1;
static struct { uint32_t w, h; VkSurfaceTransformFlagBitsKHR transform; int live; } chain;
static uint64_t chains, live_views, live_surfaces;
static int turned(VkSurfaceTransformFlagBitsKHR t) { return t == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR || t == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR; }
int32_t ANativeWindow_getWidth(ANativeWindow *w) { return (int32_t)(platform == WINDOW_TELLS_BUFFERS && w->buffer_w ? w->buffer_w : w->w); }
int32_t ANativeWindow_getHeight(ANativeWindow *w) { return (int32_t)(platform == WINDOW_TELLS_BUFFERS && w->buffer_h ? w->buffer_h : w->h); }
static VkResult vkGetPhysicalDeviceSurfaceCapabilitiesKHR(VkPhysicalDevice g, VkSurfaceKHR s, VkSurfaceCapabilitiesKHR *c)
{
    (void)g; if (!s) fail("capabilities without a surface");
    memset(c, 0, sizeof *c);
    int told = platform == SURFACE_TELLS_BUFFERS && window.buffer_w;
    c->currentExtent = (VkExtent2D){ told ? window.buffer_w : window.w, told ? window.buffer_h : window.h };
    c->minImageExtent = (VkExtent2D){ 1, 1 }; c->maxImageExtent = (VkExtent2D){ max_extent, max_extent };
    c->minImageCount = 3; c->currentTransform = transform; c->supportedCompositeAlpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    return VK_SUCCESS;
}
static VkResult vkGetPhysicalDeviceSurfaceFormatsKHR(VkPhysicalDevice g, VkSurfaceKHR s, uint32_t *n, VkSurfaceFormatKHR *f) { (void)g; (void)s; if (f && *n) f[0] = (VkSurfaceFormatKHR){ VK_FORMAT_R8G8B8A8_UNORM, 0 }; *n = 1; return VK_SUCCESS; }
static VkResult vkCreateSwapchainKHR(VkDevice d, const VkSwapchainCreateInfoKHR *i, const VkAllocationCallbacks *a, VkSwapchainKHR *out)
{
    (void)d; (void)a;
    if (chain.live) fail("two swap chains on one window");
    uint32_t w = turned(i->preTransform) ? i->imageExtent.height : i->imageExtent.width, h = turned(i->preTransform) ? i->imageExtent.width : i->imageExtent.height;
    if ((w != window.w || h != window.h) && (w > max_extent || h > max_extent)) fail("small, but larger than allowed");
    if (platform == NO_SMALL_CHAIN && (w != window.w || h != window.h)) return VK_ERROR_INITIALIZATION_FAILED;
    chain.w = i->imageExtent.width; chain.h = i->imageExtent.height; chain.transform = i->preTransform; chain.live = 1;
    window.buffer_w = w; window.buffer_h = h;
    *out = (VkSwapchainKHR)(uintptr_t)++chains;
    return VK_SUCCESS;
}
static void vkDestroySwapchainKHR(VkDevice d, VkSwapchainKHR s, const VkAllocationCallbacks *a) { (void)d; (void)s; (void)a; chain.live = 0; }
static VkResult vkGetSwapchainImagesKHR(VkDevice d, VkSwapchainKHR s, uint32_t *n, VkImage *i) { (void)d; (void)s; if (i) for (uint32_t k = 0; k < *n; ++k) i[k] = (VkImage)(uintptr_t)(k + 1); *n = 4; return VK_SUCCESS; }
static VkResult vkCreateImageView(VkDevice d, const VkImageViewCreateInfo *i, const VkAllocationCallbacks *a, VkImageView *v) { (void)d; (void)i; (void)a; ++live_views; *v = (VkImageView)(uintptr_t)1; return VK_SUCCESS; }
static void vkDestroyImageView(VkDevice d, VkImageView v, const VkAllocationCallbacks *a) { (void)d; (void)v; (void)a; --live_views; }
static VkResult vkCreateFramebuffer(VkDevice d, const VkFramebufferCreateInfo *i, const VkAllocationCallbacks *a, VkFramebuffer *f) { (void)d; (void)a; if (i->width != chain.w || i->height != chain.h) fail("framebuffer of another size"); *f = (VkFramebuffer)(uintptr_t)1; return VK_SUCCESS; }
static void vkDestroyFramebuffer(VkDevice d, VkFramebuffer f, const VkAllocationCallbacks *a) { (void)d; (void)f; (void)a; }
static VkResult vkCreateSemaphore(VkDevice d, const VkSemaphoreCreateInfo *i, const VkAllocationCallbacks *a, VkSemaphore *s) { (void)d; (void)i; (void)a; *s = (VkSemaphore)(uintptr_t)1; return VK_SUCCESS; }
static void vkDestroySemaphore(VkDevice d, VkSemaphore s, const VkAllocationCallbacks *a) { (void)d; (void)s; (void)a; }
static VkResult vkDeviceWaitIdle(VkDevice d) { (void)d; return VK_SUCCESS; }
static VkResult vkCreateAndroidSurfaceKHR(VkInstance n, const VkAndroidSurfaceCreateInfoKHR *i, const VkAllocationCallbacks *a, VkSurfaceKHR *s) { (void)n; (void)i; (void)a; ++live_surfaces; *s = (VkSurfaceKHR)(uintptr_t)1; return VK_SUCCESS; }
static void vkDestroySurfaceKHR(VkInstance n, VkSurfaceKHR s, const VkAllocationCallbacks *a) { (void)n; (void)s; (void)a; --live_surfaces; }
static VkResult vkGetPhysicalDeviceSurfaceSupportKHR(VkPhysicalDevice g, uint32_t q, VkSurfaceKHR s, VkBool32 *ok) { (void)g; (void)q; (void)s; *ok = VK_TRUE; return VK_SUCCESS; }
void *void_android_window_current(uint32_t *serial, int wait) { if (wait && !window_there) { window_there = 1; ++serial_now; } *serial = serial_now; return window_there ? &window : NULL; }
void void_android_window_ack(uint32_t serial) { (void)serial; }
static int window_refs;
void ANativeWindow_release(ANativeWindow *w) { (void)w; --window_refs; }
void *ut3_dxvk_native_window(void) { ++window_refs; return &window; }
void void_blocking_begin_reason(int r) { (void)r; }
void void_blocking_end(void) { }

/* ------------------------------------------------------------------ what the cut functions need of r10_vulkan.c */
enum { MACHINE_PRESENT_WAIT };
static VkDevice device = (VkDevice)(uintptr_t)1;
static VkInstance instance;
static VkPhysicalDevice gpu;
static uint32_t queue_family;
static VkSurfaceKHR surface;
static VkSwapchainKHR swapchain;
static VkPresentModeKHR swap_present_mode;
static struct swap_image { VkImageView view; VkFramebuffer framebuffer; VkSemaphore done; } *swap_images;
static uint32_t swap_count, swap_w, swap_h;
static VkFormat swap_format, present_format = VK_FORMAT_R8G8B8A8_UNORM;
static VkSurfaceTransformFlagBitsKHR swap_transform;
static VkRenderPass present_pass;
static int hdr_wanted, hdr_refused;
static VkColorSpaceKHR swap_colorspace, present_colorspace;
static PFN_vkSetHdrMetadataEXT set_hdr_metadata;
static ANativeWindow *swap_window;
static uint32_t window_serial = 0xFFFFFFFFu;
static int swap_broken;
static int create_present_pipeline(void) { return 1; }
static VkPresentModeKHR select_present_mode(void) { return VK_PRESENT_MODE_FIFO_KHR; }
static void present_drain(void) { }
static void vk_present_refused(VkResult r, const char *w) { (void)r; fail(w); }
static int r10_panvk_external_handle_reason(char *o, size_t n, const char *l) { (void)o; (void)n; (void)l; return 0; }
#include "cut.inc"

/* Where the present pass puts the point (u, v) of the picture, in pixels of a w x h buffer; the arithmetic of present.vert. */
static void place(const float pc[8], double w, double h, double u, double v, double *px, double *py)
{
    double cx = (u * 2 - 1) * pc[4] + pc[6], cy = (v * 2 - 1) * pc[5] + pc[7];
    *px = (cx * pc[0] + cy * pc[1] + 1) / 2 * w; *py = (cx * pc[2] + cy * pc[3] + 1) / 2 * h;
}

int main(int argc, char **argv)
{
    if (argc < 5) return 2;
    test_mode = atoi(argv[1]); platform = atoi(argv[2]); rng = strtoull(argv[3], NULL, 10) * 0x9E3779B97F4A7C15ull | 1;
    uint32_t steps = (uint32_t)atoi(argv[4]), small = 0, presents = 0, events = 0;
    static const uint32_t windows[][2] = { { 2780, 1264 }, { 1920, 1080 }, { 2944, 1840 }, { 2400, 1080 }, { 1264, 2780 }, { 1600, 720 } };
    static const VkSurfaceTransformFlagBitsKHR turns[] = { VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR, VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR, VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR, VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR };
    uint32_t pw = 2085, ph = 948, bad_run = 0, worst_run = 0;
    int new_window = 1;
    for (uint32_t i = 0; i < steps; ++i) {
        int event = rnd(40);
        now_ns += 16666667;
        if (event == 0) { window_there = 0; ++serial_now; new_window = 1; }                       /* HOME, a new surface on return */
        if (event == 0 || event == 1) { uint32_t k = rnd(6); window = (ANativeWindow){ windows[k][0], windows[k][1] }; transform = turns[rnd(4)]; ++serial_now; new_window = 1; max_extent = rnd(8) ? 16384 : 1500; }
        if (event == 2) { ++serial_now; new_window = 1; }                                         /* surfaceChanged: the same window again */
        if (event == 3) {                                                                           /* another resolution in the options */
            uint32_t percent = (uint32_t[]){ 50, 65, 75, 85, 100 }[rnd(5)];
            pw = window.w * percent / 100; ph = window.h * percent / 100;
            if (rnd(3) == 0) { pw = 1280; ph = rnd(2) ? 720 : 800; }
            if (rnd(4) == 0) { pw &= ~1u; ph &= ~1u; }
        }
        static uint32_t last_broken;
        if (event == 4 && i - last_broken > 8) { swap_broken = 1; last_broken = i; }            /* out of date once */
        if (event <= 4) ++events;
        uint64_t before = chains;
        picture_w = pw; picture_h = ph;
        if (!follow_window()) { fail("no swap chain"); break; }
        ++presents;
        if (!chain.live || chain.w != swap_w || chain.h != swap_h) fail("the swap chain is not the one in use");
        if (live_views != 4 || live_surfaces != 1 || window_refs != 1) fail("views, surfaces or windows lost");
        int rot = turned(swap_transform); uint32_t fw = rot ? window.h : window.w, fh = rot ? window.w : window.h, bw = rot ? ph : pw, bh = rot ? pw : ph;
        int32_t x, y, w2, h2; r10_fit(pw, ph, window.w, window.h, &x, &y, &w2, &h2);
        int fits = pw < window.w && ph < window.h && !x && !y && w2 == (int32_t)window.w && h2 == (int32_t)window.h && pw <= max_extent && ph <= max_extent;
        int is_small = swap_w != fw || swap_h != fh;
        if (is_small && (swap_w != bw || swap_h != bh)) fail("neither the window's nor the picture's size");
        if (is_small && !fits) fail("small although it must not be");
        if (test_mode == 0 && is_small) fail("small although switched off");
        if (test_mode == 1 && platform == GOOD && fits && !is_small && !window_buffer.refused) fail("not small although it could be");
        if (is_small && (platform == SURFACE_TELLS_BUFFERS || platform == WINDOW_TELLS_BUFFERS || platform == NO_SMALL_CHAIN)) fail("small on a platform that does not take it");
        if (event > 4 && platform != SMALL_ALWAYS_OUT_OF_DATE && test_mode != 2 && i && chains != before) fail("a new swap chain without a reason");
        small += is_small;
        /* the picture must lie where it lay: a point in the buffer, enlarged to the window by the system, against buffers of the window's size */
        float pc[8], full[8];
        placement(pw, ph, swap_w, swap_h, pc); placement(pw, ph, fw, fh, full);
        for (int k = 0; k < 8; ++k) {
            double u = rnd(1001) / 1000.0, v = rnd(1001) / 1000.0, ax, ay, bx, by;
            place(pc, swap_w, swap_h, u, v, &ax, &ay); place(full, fw, fh, u, v, &bx, &by);
            if (fabs(ax * fw / swap_w - bx) > 0.02 || fabs(ay * fh / swap_h - by) > 0.02) fail("the picture lies elsewhere");
            if (is_small) {   /* pixel for pixel: the middle of a pixel of the picture is the middle of one of the buffer */
                place(pc, swap_w, swap_h, (rnd(pw) + 0.5) / pw, (rnd(ph) + 0.5) / ph, &ax, &ay);
                if (fabs(ax - floor(ax) - 0.5) > 0.02 || fabs(ay - floor(ay) - 0.5) > 0.02) fail("not pixel for pixel");
            }
        }
        if (platform == SMALL_ALWAYS_OUT_OF_DATE && is_small) { swap_broken = 1; ++bad_run; } else bad_run = 0;
        if (bad_run > worst_run) worst_run = bad_run;
        new_window = 0;
    }
    (void)new_window;
    if (platform == SMALL_ALWAYS_OUT_OF_DATE && worst_run > 40) fail("never gives up");
    if (platform == GOOD && window_buffer.refused) fail("given up on a good platform");
    int ok = !failures && (test_mode != 1 || platform != GOOD || small > presents / 4) && (!test_mode || platform == GOOD || platform == SMALL_ALWAYS_OUT_OF_DATE || (window_buffer.refused && !small));
    printf("mode %d platform %d seed %s: %s, %u presents, %u with small buffers, %llu swap chains for %u events, given up %d, longest bad run %u, %d faults\n", test_mode, platform, argv[3], ok ? "ok" : "BAD",
           presents, small, (unsigned long long)chains, events, window_buffer.refused, worst_run, failures);
    return !ok;
}
