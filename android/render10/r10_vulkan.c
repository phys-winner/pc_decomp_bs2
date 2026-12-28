/* Vulkan 1.1 backend of the native Direct3D 10 renderer.
 *
 * Core Vulkan 1.1 only, so it runs on the system drivers of 2019-2020 phones (Adreno 6xx, Vulkan
 * 1.1.128): render passes and framebuffers instead of dynamic rendering, fences instead of timeline
 * semaphores, full pipeline keys instead of extended dynamic state.  The same code drives Mesa
 * Turnip and PanVK, loaded through adrenotools (r10_vk_loader).
 *
 * - Direct3D's orientation is kept with a negative viewport height (core 1.1 or VK_KHR_maintenance1).
 * - Render passes begin lazily at the first draw; a clear before it becomes the pass's load op, a
 *   clear inside it vkCmdClearAttachments, a clear of a target that is never drawn an empty pass.
 * - Image layouts are tracked per image; a draw whose shader resource is not readable ends the pass.
 * - Constant buffers are dynamic uniform buffers in the frame's ring, so a descriptor set survives
 *   constant changes; dynamic vertex/index buffers suballocate draw spans in a bounded mapped
 *   frame arena. DISCARD advances storage, NO_OVERWRITE appends, and fences guard arena reuse.
 * - Textures created with data are uploaded by a command buffer that runs before the frame's. */
#define _GNU_SOURCE
#define VK_NO_PROTOTYPES
#include "r10.h"
#include "r10_panvk_options.h"
#include "r10_shaderlib.h"
#include "r10_journal.h"
#include "r10_partners.h"
#include "r10_canon.h"
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_android.h>
#include "replacements/vulkan_driver.h"
#include <android/native_window.h>
#include <android/log.h>
#include <dlfcn.h>
#include <pthread.h>
#include <errno.h>
#include <stdlib.h>
#include <unistd.h>
#include "r10_vk_shaders.h"
#include "r10_spirv_constants.h"

extern void *void_android_window_current(uint32_t *serial, int wait) __attribute__((weak));
extern void void_android_window_ack(uint32_t serial) __attribute__((weak));
extern void *ut3_dxvk_native_window(void) __attribute__((weak));
extern void void_android_gpu_strings(const char *renderer, const char *version) __attribute__((weak));
void void_native_worker_affinity_begin(void);   /* threads.c: threads created meanwhile get Android's allowed cores */
void void_native_worker_offload_begin(void);    /* ... or the big cores beside the guest core; both end with _end */
void void_native_worker_affinity_end(void);
extern int void_bioshock_srgb_textures(void) __attribute__((weak));
PFN_vkGetInstanceProcAddr r10_vk_loader(char *error, size_t size, uint32_t *panvk_options);
int r10_vk_driver_active(PFN_vkGetInstanceProcAddr get, VkInstance instance, VkPhysicalDevice gpu,
                         const VkPhysicalDeviceProperties *properties, uint32_t instance_api);

/* ------------------------------------------------------------------ function table */
#define VK_INSTANCE_FUNCS(X) \
    X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceFeatures) \
    X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceFormatProperties) \
    X(vkCreateDevice) X(vkGetDeviceProcAddr) X(vkEnumerateDeviceExtensionProperties) X(vkCreateAndroidSurfaceKHR) \
    X(vkDestroySurfaceKHR) X(vkGetPhysicalDeviceSurfaceSupportKHR) X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) \
    X(vkGetPhysicalDeviceSurfaceFormatsKHR) X(vkGetPhysicalDeviceSurfacePresentModesKHR) X(vkGetPhysicalDeviceProperties2)
#define VK_DEVICE_FUNCS(X) \
    X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkQueueSubmit) X(vkQueueWaitIdle) X(vkDeviceWaitIdle) X(vkAllocateMemory) \
    X(vkFreeMemory) X(vkMapMemory) X(vkUnmapMemory) X(vkInvalidateMappedMemoryRanges) X(vkCmdFillBuffer) X(vkBindBufferMemory) X(vkBindImageMemory) \
    X(vkGetBufferMemoryRequirements) X(vkGetImageMemoryRequirements) X(vkCreateFence) X(vkDestroyFence) X(vkResetFences) \
    X(vkWaitForFences) X(vkGetFenceStatus) X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkCreateQueryPool) \
    X(vkDestroyQueryPool) X(vkGetQueryPoolResults) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkCreateImage) X(vkDestroyImage) \
    X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreatePipelineCache) \
    X(vkDestroyPipelineCache) X(vkGetPipelineCacheData) X(vkCreateGraphicsPipelines) X(vkDestroyPipeline) \
    X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) X(vkCreateSampler) X(vkDestroySampler) \
    X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) \
    X(vkResetDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) X(vkCreateFramebuffer) \
    X(vkDestroyFramebuffer) X(vkCreateRenderPass) X(vkDestroyRenderPass) X(vkCreateCommandPool) X(vkDestroyCommandPool) \
    X(vkResetCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) \
    X(vkCmdBindPipeline) X(vkCmdSetViewport) X(vkCmdSetScissor) X(vkCmdSetBlendConstants) X(vkCmdSetStencilReference) \
    X(vkCmdBindDescriptorSets) X(vkCmdBindIndexBuffer) X(vkCmdBindVertexBuffers) X(vkCmdDraw) X(vkCmdDrawIndexed) \
    X(vkCmdCopyBuffer) X(vkCmdCopyImage) X(vkCmdBlitImage) X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) \
    X(vkCmdClearColorImage) X(vkCmdClearDepthStencilImage) X(vkCmdClearAttachments) X(vkCmdResolveImage) \
    X(vkCmdPipelineBarrier) X(vkCmdBeginQuery) X(vkCmdEndQuery) X(vkCmdResetQueryPool) X(vkCmdPushConstants) X(vkCmdWriteTimestamp) \
    X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) X(vkCreateSwapchainKHR) X(vkDestroySwapchainKHR) \
    X(vkGetSwapchainImagesKHR) X(vkAcquireNextImageKHR) X(vkQueuePresentKHR)
#define DECLARE(name) static PFN_##name name;
VK_INSTANCE_FUNCS(DECLARE)
VK_DEVICE_FUNCS(DECLARE)
static PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr_;
static int half_shaders;   /* shaderFloat16 + shaderInt16 enabled */
static PFN_vkCreateInstance vkCreateInstance_;

/* ------------------------------------------------------------------ device globals */
static VkInstance instance;
static VkPhysicalDevice gpu;
static VkDevice device;
static VkQueue queue;
static uint32_t queue_family;
static VkPhysicalDeviceProperties gpu_props;
static VkPhysicalDeviceFeatures gpu_features;
static PFN_vkGetDeviceFaultInfoEXT device_fault_info;
static int dl_diag(void);
static int dl_split(void);
static void dl_dump(uint64_t serial);
static void dl_inputs_dump(void);
static void dl_rt_dump(void);
static void dl_boundary(void);
static int dl_in_submit;
static VkPhysicalDeviceMemoryProperties mem_props;
static VkPipelineCache pipeline_cache;
static int pipe_audit, pipe_feedback, pipe_reuse, pipe_async, pipe_async_wait_us;
static r10_wait_bank moving_wait;           /* BIOSHOCK_R10_PIPE_ASYNC_MOVING_US */
static r10_partners partners;               /* BIOSHOCK_R10_PIPE_PARTNERS: meshes whose base pass is left out of this picture */
static int partners_on, base_left_out;      /* base_left_out: pipeline_for() has just left out a draw that writes depth */
static struct { uint32_t base, light, other, moving, partners; } left_out;
static r10_hold hold;                      /* BIOSHOCK_R10_PIPE_HOLD_MS, _SCENE_MS: pictures with draws left out are not shown */
static uint64_t scene_picture;             /* d->frame + 1 of the last picture that drew the 3D scene (scene_draw) */
static int pipe_canon;                     /* BIOSHOCK_R10_PIPE_CANON: one pipeline for states that draw the same (r10_canon.h) */
static uint32_t async_workers;   /* threads for pipelines first met during play */
static FILE *audit_file, *recipe_file;
static char pipeline_cache_path[1200];
static int bc_ok, d24s8_ok;
static int native_r32f, pipe_warmup;
static int astc_decode8;         /* VK_EXT_astc_decode_mode: ASTC UNORM views filter RGBA8, not RGBA16F */
static uint32_t panvk_options;
static int panvk_opt(enum panvk_option flag) { return (panvk_options & flag) != 0; }
static __attribute__((noreturn)) void vk_failed(VkResult r, const char *what);
/* The driver's heap: on the Adreno 735 (driver 802FA029) the process's native heap grows by 2.95 KB with every presented picture, in the menu as in
 * play, about 600 MB an hour; with OpenGL ES and on Mali it does not. What a picture does once and the driver may not give back, one bit each:
 * 1 the command buffer begun after Present, in which nothing was recorded, is ended before its slot is left (it was reset while still recording);
 * 2 a slot's command pool gives its memory back at the reset; 4 the present pass has a descriptor set of its own per slot instead of a new one per
 * picture; 8 only the used part of the occlusion query pool is reset. BIOSHOCK_R10_HEAP, sum of the bits, 0 = as before. */
static int heap_bits(int bit)
{
    static int bits = -1;
    if (bits < 0) bits = r10_env_int("BIOSHOCK_R10_HEAP", 1, 0, 15);
    return bits & bit;
}
#define POOL_FLAGS (heap_bits(2) ? VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT : 0)
#include "r10_vk_defer.h"

/* ------------------------------------------------------------------ memory */
typedef struct vk_range { VkDeviceSize offset, size; } vk_range;
typedef struct vk_block {
    VkDeviceMemory memory;
    VkDeviceSize size, used;
    uint32_t type;
    int linear;
    int own;                     /* one allocation in its own device memory (large ones, the frame ring) */
    uint8_t *map;
    vk_range *free; uint32_t free_count, free_cap;
    struct vk_block *next;
} vk_block;
typedef struct vk_alloc { vk_block *block; VkDeviceSize offset, size; uint8_t *map; uint8_t kind; } vk_alloc;
static vk_block *blocks;
#define BLOCK_SIZE (64ull << 20)           /* images */
#define LINEAR_BLOCK_SIZE (16ull << 20)    /* buffers: small homes, many of them come and go */

/* What each allocation holds (the memory line of the statistics, vk_memory_line). */
enum { MK_TEXTURE, MK_DECODED, MK_CONVERTED, MK_TARGET, MK_DEPTH, MK_BUFFER, MK_RING, MK_STAGING, MK_OTHER, MK_KINDS };
static const char *const mk_name[MK_KINDS] = { "textures", "decoded BC", "converted", "targets", "depth", "buffers", "ring",
                                               "staging", "other" };
static uint64_t mk_bytes[MK_KINDS];
static uint32_t mk_count[MK_KINDS];
static uint32_t blocks_released;
static uint32_t lazy_waiting;          /* large targets that were never used: no memory yet */
static uint64_t lazy_waiting_bytes;
static int debug_flags(void);

static int memory_type(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid)
{
    for (uint32_t i = 0; i < mem_props.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (mem_props.memoryTypes[i].propertyFlags & want) == want &&
            !(mem_props.memoryTypes[i].propertyFlags & avoid)) return (int)i;
    for (uint32_t i = 0; i < mem_props.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (mem_props.memoryTypes[i].propertyFlags & want) == want) return (int)i;
    return -1;
}

static void range_insert(vk_block *b, VkDeviceSize offset, VkDeviceSize size)
{
    uint32_t i = 0;
    while (i < b->free_count && b->free[i].offset < offset) ++i;
    /* merge with the neighbours */
    int left = i > 0 && b->free[i - 1].offset + b->free[i - 1].size == offset;
    int right = i < b->free_count && offset + size == b->free[i].offset;
    if (left && right) {
        b->free[i - 1].size += size + b->free[i].size;
        memmove(&b->free[i], &b->free[i + 1], (b->free_count - i - 1) * sizeof(vk_range));
        --b->free_count;
    } else if (left) b->free[i - 1].size += size;
    else if (right) { b->free[i].offset = offset; b->free[i].size += size; }
    else {
        if (b->free_count == b->free_cap) {
            uint32_t cap = b->free_cap ? b->free_cap * 2 : 16;
            vk_range *ranges = realloc(b->free, cap * sizeof *ranges);
            if (!ranges) vk_failed(VK_ERROR_OUT_OF_HOST_MEMORY, "growing the Vulkan allocation table");
            b->free_cap = cap;
            b->free = ranges;
        }
        memmove(&b->free[i + 1], &b->free[i], (b->free_count - i) * sizeof(vk_range));
        b->free[i].offset = offset; b->free[i].size = size;
        ++b->free_count;
    }
}

static int block_take(vk_block *b, VkDeviceSize size, VkDeviceSize align, VkDeviceSize *out)
{
    for (uint32_t i = 0; i < b->free_count; ++i) {
        VkDeviceSize start = (b->free[i].offset + align - 1) & ~(align - 1), end = b->free[i].offset + b->free[i].size;
        if (start + size > end) continue;
        VkDeviceSize before = start - b->free[i].offset, after = end - (start + size);
        VkDeviceSize original = b->free[i].offset;
        memmove(&b->free[i], &b->free[i + 1], (b->free_count - i - 1) * sizeof(vk_range));
        --b->free_count;
        if (before) range_insert(b, original, before);
        if (after) range_insert(b, start + size, after);
        b->used += size;
        *out = start;
        return 1;
    }
    return 0;
}

/* own: the allocation gets device memory of its own, returned to the driver when it is freed (the frame ring:
 * its chunks interleaved with the buffers' in shared blocks kept every block partly used). */
static int mem_alloc_in(VkMemoryRequirements req, VkMemoryPropertyFlags want, int linear, int kind, int own, vk_alloc *out)
{
    int type = memory_type(req.memoryTypeBits, want, 0);
    if (type < 0) type = memory_type(req.memoryTypeBits, want & ~(VkMemoryPropertyFlags)VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    if (type < 0) return 0;
    VkDeviceSize align = req.alignment > gpu_props.limits.nonCoherentAtomSize ? req.alignment : gpu_props.limits.nonCoherentAtomSize;
    if (align < 16) align = 16;
    out->kind = (uint8_t)kind;
    VkDeviceSize block_size = linear ? LINEAR_BLOCK_SIZE : BLOCK_SIZE;
    if (req.size > block_size / 2) own = 1;
    if (!own) {
        /* The fullest block that takes it: allocations gather in few blocks, and the others empty out and go
         * back to the driver (first fit spread 40 MiB of vertex buffers over 192 MiB of blocks). */
        vk_block *candidates[64];
        unsigned n = 0;
        for (vk_block *b = blocks; b && n < 64; b = b->next)
            if (b->type == (uint32_t)type && b->linear == linear && !b->own && b->size - b->used >= req.size) candidates[n++] = b;
        for (unsigned i = 1; i < n; ++i)
            for (unsigned j = i; j > 0 && candidates[j - 1]->used < candidates[j]->used; --j) {
                vk_block *t = candidates[j]; candidates[j] = candidates[j - 1]; candidates[j - 1] = t;
            }
        for (unsigned i = 0; i < n; ++i) {
            vk_block *b = candidates[i];
            VkDeviceSize at;
            if (block_take(b, req.size, align, &at)) {
                out->block = b; out->offset = at; out->size = req.size; out->map = b->map ? b->map + at : NULL;
                mk_bytes[kind] += req.size; ++mk_count[kind];
                return 1;
            }
        }
    }
    VkDeviceSize size = own ? req.size : block_size;
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, size, (uint32_t)type };
    VkDeviceMemory memory;
    if (vkAllocateMemory(device, &ai, NULL, &memory) != VK_SUCCESS) {
        R10_LOG("Vulkan: out of device memory (%llu bytes, type %d)", (unsigned long long)size, type);
        return 0;
    }
    vk_block *b = (vk_block *)calloc(1, sizeof *b);
    if (!b) { vkFreeMemory(device, memory, NULL); return 0; }
    b->memory = memory; b->size = size; b->type = (uint32_t)type; b->linear = linear; b->own = own;
    if ((mem_props.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) &&
        vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, (void **)&b->map) != VK_SUCCESS) {
        vkFreeMemory(device, memory, NULL);
        free(b);
        return 0;
    }
    range_insert(b, 0, size);
    b->next = blocks;
    blocks = b;
    VkDeviceSize at;
    block_take(b, req.size, align, &at);
    out->block = b; out->offset = at; out->size = req.size; out->map = b->map ? b->map + at : NULL;
    mk_bytes[kind] += req.size; ++mk_count[kind];
    return 1;
}

static int mem_alloc(VkMemoryRequirements req, VkMemoryPropertyFlags want, int linear, int kind, vk_alloc *out)
{
    return mem_alloc_in(req, want, linear, kind, 0, out);
}

/* An empty block goes back to the driver: dedicated ones at once, a 64 MiB block when another empty block of
 * its memory type and tiling is kept already (the next allocation of that kind takes the spare).  Blocks used to
 * stay for the whole session: a level load's uploads grew the frame ring through overflow chunks, and on the
 * Mali-G615 (the test tablet, Arcadia save) 237 of 938 MiB of device memory were empty blocks during play.  Callers free
 * only memory the GPU is done with (frame fences, dead_flush, or after vkDeviceWaitIdle). */
/* Freeing a whole block goes to a background thread: vkFreeMemory of the Adreno 618's driver unmaps it through
 * KGSL and took 48 ms of the game thread with the machine held (a hold backtrace in vk_present, 2026-11-25).
 * The memory is no longer used by the GPU or by any object when it gets here (dead lists, frame fences). */
static pthread_mutex_t reaper_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t reaper_cond = PTHREAD_COND_INITIALIZER;
static VkDeviceMemory *reaper_items;
static uint32_t reaper_count, reaper_cap;
static int reaper_started;

static void *reaper_main(void *arg)
{
    (void)arg;
    r10_background_thread_setup();
    pthread_mutex_lock(&reaper_lock);
    for (;;) {
        while (!reaper_count) pthread_cond_wait(&reaper_cond, &reaper_lock);
        VkDeviceMemory memory = reaper_items[--reaper_count];
        pthread_mutex_unlock(&reaper_lock);
        vkFreeMemory(device, memory, NULL);
        pthread_mutex_lock(&reaper_lock);
    }
    return NULL;
}

static void free_memory_later(VkDeviceMemory memory)
{
    pthread_mutex_lock(&reaper_lock);
    if (!reaper_started) {
        pthread_t thread;
        reaper_started = !pthread_create(&thread, NULL, reaper_main, NULL) ? 1 : -1;
        if (reaper_started > 0) pthread_detach(thread);
    }
    if (reaper_started > 0 && reaper_count == reaper_cap) {
        uint32_t cap = reaper_cap ? reaper_cap * 2 : 16;
        VkDeviceMemory *items = realloc(reaper_items, cap * sizeof *items);
        if (items) { reaper_items = items; reaper_cap = cap; }
    }
    if (reaper_started > 0 && reaper_count < reaper_cap) {
        reaper_items[reaper_count++] = memory;
        pthread_cond_signal(&reaper_cond);
        pthread_mutex_unlock(&reaper_lock);
        return;
    }
    pthread_mutex_unlock(&reaper_lock);
    vkFreeMemory(device, memory, NULL);   /* no thread or no room: as before */
}

static void mem_free(vk_alloc *a)
{
    if (!a->block) return;
    vk_block *b = a->block;
    range_insert(b, a->offset, a->size);
    b->used -= a->size;
    a->block = NULL;
    if (a->kind < MK_KINDS) { mk_bytes[a->kind] -= a->size; --mk_count[a->kind]; }
    if (b->used) return;
    if (!b->own && !(debug_flags() & 262144)) {
        int spare = 0;
        for (vk_block *o = blocks; o && !spare; o = o->next)
            spare = o != b && !o->used && !o->own && o->type == b->type && o->linear == b->linear;
        if (!spare) return;
    } else if (!b->own) {
        return;   /* BIOSHOCK_R10_DEBUG 262144: blocks stay for the session (measurements) */
    }
    for (vk_block **p = &blocks; *p; p = &(*p)->next) if (*p == b) { *p = b->next; break; }
    free_memory_later(b->memory);
    if (!b->own) ++blocks_released;
    free(b->free);
    free(b);
}

/* ------------------------------------------------------------------ deferred destruction */
typedef enum { DEAD_BUFFER, DEAD_IMAGE, DEAD_VIEW, DEAD_FRAMEBUFFER, DEAD_PIPELINE, DEAD_MEMORY, DEAD_SAMPLER, DEAD_QUERYPOOL } dead_kind;
typedef struct vk_dead { dead_kind kind; uint64_t handle; vk_alloc mem; struct vk_dead *next; } vk_dead;

/* ------------------------------------------------------------------ frames */
#define FRAMES 3
/* One persistent mapping per frame slot, at most 192 MiB total, including texture staging.
 * Exhaustion submits and waits rather than growing the list of mapped allocations. */
#define RING_CAPACITY (64u << 20)
static const uint32_t ring_base = RING_CAPACITY;
static uint64_t upload_epoch = 1; /* invalidates slices and descriptor caches after any arena reuse */
static void ring_prepare(uint64_t bytes);
typedef struct vk_chunk { VkBuffer buffer; vk_alloc mem; uint32_t size, used; struct vk_chunk *next; } vk_chunk;
typedef struct vk_frame {
    VkCommandPool pool;
    VkCommandBuffer cbs[512]; uint32_t cb_count, cb_next;   /* ordinary limit 14; opt-in diagnostic segments use more */
    int depth_copy_tried;
    VkFence fences[512]; uint64_t fence_serials[512]; uint32_t fence_count, fence_allocated; /* reused after completion */
    VkSemaphore acquire, done;
    VkDescriptorPool dpools[64]; uint32_t dpool_count, dpool_next;
    vk_chunk *ring;              /* exactly one arena, retained until shutdown */
    vk_dead *dead;
    uint64_t serial;             /* the last submission of this frame */
    uint64_t recorded;           /* command worker: the position after its last command (vkd_wait) */
    int timed;                   /* GPU timestamps 2i (first command) and 2i+1 (before present) were written */
} vk_frame;
static vk_frame frames[FRAMES];
static uint32_t frame_index;
static uint64_t submit_serial = 1, completed_serial;
static uint64_t submit_serial_snapshot(void) { return submit_serial; }
static uint64_t completed_serial_snapshot(void) { return completed_serial; }
/* W45 diagnostics: cumulative, rate limited; bytes are actual reserved/copied bytes. */
static uint64_t upload_homes, upload_renames, upload_rename_bytes, upload_copied;
static uint64_t upload_retired, upload_freed, upload_ring_allocs, upload_waits;
static uint64_t upload_discard, upload_no_overwrite;
static void upload_report(void)
{
    static uint64_t last;
    uint64_t now = r10_now_ns();
    if (now - last < 10000000000ull) return;
    last = now;
    uint32_t cb = 0, pools = 0, fences = 0;
    for (int i = 0; i < FRAMES; ++i) { cb += frames[i].cb_count; pools += frames[i].dpool_count; fences += frames[i].fence_allocated; }
    /* The game file logger stops after 16 MiB. Keep the ten-second diagnostic available
     * for long level runs without increasing its file budget. */
    __android_log_print(ANDROID_LOG_INFO, "BS2VkUpload",
        "frame=%llu maps=%llu/%llu homes=%llu renames=%llu copied=%llu retired=%llu freed=%llu ring_allocs=%llu waits=%llu buffer_live=%llu ring_live=%llu staging_live=%llu cb=%u pools=%u pipelines=%u completed=%llu fences=%u",
        (unsigned long long)(r10_dev ? r10_dev->frame : 0), (unsigned long long)upload_discard,
        (unsigned long long)upload_no_overwrite, (unsigned long long)upload_homes, (unsigned long long)upload_renames,
        (unsigned long long)upload_copied, (unsigned long long)upload_retired, (unsigned long long)upload_freed,
        (unsigned long long)upload_ring_allocs, (unsigned long long)upload_waits,
        (unsigned long long)mk_bytes[MK_BUFFER], (unsigned long long)mk_bytes[MK_RING],
        (unsigned long long)mk_bytes[MK_STAGING], cb, pools, r10_dev ? r10_dev->stats.pipelines : 0,
        (unsigned long long)completed_serial, fences);
    R10_LOG("[vk-upload] frame=%llu homes=%llu renames=%llu rename_bytes=%llu copied=%llu retired=%llu freed=%llu ring_allocs=%llu waits=%llu buffer_live=%llu ring_live=%llu cb=%u pools=%u submitted=%llu completed=%llu discard=%llu no_overwrite=%llu staging_live=%llu",
        (unsigned long long)(r10_dev ? r10_dev->frame : 0), (unsigned long long)upload_homes,
        (unsigned long long)upload_renames, (unsigned long long)upload_rename_bytes, (unsigned long long)upload_copied,
        (unsigned long long)upload_retired, (unsigned long long)upload_freed, (unsigned long long)upload_ring_allocs,
        (unsigned long long)upload_waits, (unsigned long long)mk_bytes[MK_BUFFER], (unsigned long long)mk_bytes[MK_RING],
        cb, pools, (unsigned long long)submit_serial, (unsigned long long)completed_serial,
        (unsigned long long)upload_discard, (unsigned long long)upload_no_overwrite, (unsigned long long)mk_bytes[MK_STAGING]);
}
static VkCommandBuffer cmd, upload_cmd;   /* the frame's main and upload command buffers (recording) */
static int upload_used;
/* BIOSHOCK_DEPTH_UNREAD: 0 = every depth copy is made; 1 = one that the next copy overwrites before anything used it is
 * left out (depth_copy_commands); 2 = QA: in its place the target is filled with a wrong depth, and the draws are
 * watched for a read of it; 3 = control for 2: every depth copy is filled, the picture must be visibly wrong. */
#define DEPTH_COPIES 2   /* tried per picture: in all traced pictures of BioShock 2 the third one is read */
static struct {
    VkCommandBuffer prefix, copy;   /* what was recorded before the copy; the copy, or nothing */
    VkImage dst;                    /* nothing has used the copy yet; null: it stays */
    VkImage watched;                /* mode 2: as dst, but cleared only by the submission */
    uint32_t timer;                 /* pass timing entry plus one, if traced */
    uint32_t reads, bound;          /* mode 2: draws that read it / that only had it bound to a slot they do not use */
} depth_copy[DEPTH_COPIES];
static uint32_t depth_copy_count;   /* of the submission being recorded */
static struct { uint32_t copies, tried, left_out, bound, wrong; uint64_t first, next; } depth_unread_stats;

static int depth_unread(void)
{
    static int mode = -1;
    if (mode < 0) mode = r10_env_int("BIOSHOCK_DEPTH_UNREAD", 1, 0, 3);
    return mode;
}

static void keep_depth_copy(VkImage image)
{
    for (uint32_t i = 0; i < depth_copy_count; ++i) if (depth_copy[i].dst == image) depth_copy[i].dst = VK_NULL_HANDLE;
}

static void dead_push(dead_kind kind, uint64_t handle, const vk_alloc *mem)
{
    vk_dead *d = (vk_dead *)calloc(1, sizeof *d);
    if (!d) vk_failed(VK_ERROR_OUT_OF_HOST_MEMORY, "queuing Vulkan resource cleanup");
    d->kind = kind; d->handle = handle;
    if (mem) d->mem = *mem;
    if (kind == DEAD_BUFFER && mem) upload_retired += mem->size;
    vk_frame *f = &frames[frame_index];
    d->next = f->dead;
    f->dead = d;
}

static void dead_flush(vk_frame *f)
{
    while (f->dead) {
        vk_dead *d = f->dead;
        f->dead = d->next;
        switch (d->kind) {
        case DEAD_BUFFER: upload_freed += d->mem.size; vkDestroyBuffer(device, (VkBuffer)d->handle, NULL); break;
        case DEAD_IMAGE: vkDestroyImage(device, (VkImage)d->handle, NULL); break;
        case DEAD_VIEW: vkDestroyImageView(device, (VkImageView)d->handle, NULL); break;
        case DEAD_FRAMEBUFFER: vkDestroyFramebuffer(device, (VkFramebuffer)d->handle, NULL); break;
        case DEAD_PIPELINE: vkDestroyPipeline(device, (VkPipeline)d->handle, NULL); break;
        case DEAD_SAMPLER: vkDestroySampler(device, (VkSampler)d->handle, NULL); break;
        case DEAD_QUERYPOOL: vkDestroyQueryPool(device, (VkQueryPool)d->handle, NULL); break;
        case DEAD_MEMORY: break;
        }
        mem_free(&d->mem);
        free(d);
    }
}

static VkCommandBuffer new_cb(vk_frame *f)
{
    if (f->cb_next == f->cb_count) {
        if (f->cb_count == sizeof f->cbs / sizeof f->cbs[0]) void_fatal("[r10] Vulkan: too many command buffers in one frame");
        VkCommandBufferAllocateInfo ai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, f->pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
        VkResult r = vkAllocateCommandBuffers(device, &ai, &f->cbs[f->cb_count]);
        if (r != VK_SUCCESS) vk_failed(r, "vkAllocateCommandBuffers");
        ++f->cb_count;
    }
    VkCommandBuffer c = f->cbs[f->cb_next++];
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    VkResult r = vkBeginCommandBuffer(c, &bi);
    if (r != VK_SUCCESS) vk_failed(r, "vkBeginCommandBuffer");
    return c;
}

/* The ring: host-visible chunks of the frame, reclaimed when its fences signal. */
static int ring_chunk(vk_frame *f, uint32_t size)
{
    vk_chunk *c = (vk_chunk *)calloc(1, sizeof *c);
    if (!c) return 0;
    c->size = size;
    VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, size,
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
        VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
    if (vkCreateBuffer(device, &bi, NULL, &c->buffer) != VK_SUCCESS) { free(c); return 0; }
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(device, c->buffer, &req);
    if (!mem_alloc_in(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 1, MK_RING, 1, &c->mem) ||
        vkBindBufferMemory(device, c->buffer, c->mem.block->memory, c->mem.offset) != VK_SUCCESS) {
        vkDestroyBuffer(device, c->buffer, NULL);
        mem_free(&c->mem);
        free(c);
        return 0;
    }
    c->next = f->ring;
    f->ring = c;
    return 1;
}

typedef struct vk_slice { VkBuffer buffer; uint32_t offset; uint8_t *map; } vk_slice;
static uint64_t ring_frame_bytes, ring_peak_bytes;   /* bytes the frames take from the ring (the memory line) */

static int ring_alloc(uint32_t bytes, uint32_t align, vk_slice *out)
{
    vk_frame *f = &frames[frame_index];
    vk_chunk *c = f->ring;
    uint32_t at = c ? (c->used + align - 1) & ~(align - 1) : 0;
    if (!c) {
        if (!ring_chunk(f, RING_CAPACITY)) return 0;
        c = f->ring;
        at = 0;
    }
    /* Callers reserve at a command boundary: never submit halfway through binding a draw. */
    if (at > c->size || bytes > c->size - at)
        void_fatal("[r10] Vulkan: upload reservation exceeds bounded frame arena");
    c->used = at + bytes;
    ++upload_ring_allocs;
    ring_frame_bytes += bytes;
    out->buffer = c->buffer;
    out->offset = at;
    out->map = c->mem.map + at;
    return 1;
}

static int ring_claimed;            /* a host worker writes into the ring (r10_claim.c) */
static void ring_settle(void)
{
    if (ring_claimed) { ring_claimed = 0; r10_claims_wait(); }
}

static void frame_reset_ring(vk_frame *f)
{
    ring_settle();
    if (f->ring) f->ring->used = 0;
    ++upload_epoch;
}

/* ------------------------------------------------------------------ backend objects */
typedef struct vk_image {
    VkImage image;
    vk_alloc mem;
    VkFormat format, unorm_format;
    VkImageAspectFlags aspect;
    VkImageLayout layout;
    uint32_t width, height, depth, mips, layers;
    int depth_kind, decoded, cube, srgb, substituted;
    int target;                  /* a colour target whose first read must see zeros (transition) */
    int converted;               /* the converted pack's blocks (r10_pack.c): ASTC 4x4 or ETC2 RGBA8 EAC */
    uint32_t generation;         /* bumped when the storage is recreated (vk_resource_store): views follow */
    uint64_t gpu_use;
    /* A large render target or depth buffer gets its memory (and its views) at its first use (image_ready). */
    int lazy, lazy_kind;
    VkMemoryRequirements lazy_req;
    uint32_t lazy_w, lazy_h;
    const char *lazy_name;
} vk_image;
static int image_ready(vk_image *im);

typedef struct vk_buffer {
    VkBuffer buffer;             /* static home (never discarded buffers) */
    vk_alloc mem;
    uint64_t gpu_use;
    /* streaming slice of the current WRITE_DISCARD version */
    uint64_t slice_version, slice_frame, slice_write_serial, slice_submit;
    vk_slice slice;
    uint32_t slice_lo, slice_hi, slice_capacity;
    uint32_t slice_discards;
    uint64_t map_serial;
    uint64_t update_serial, slice_update_serial;
    /* constant buffer upload of the current version */
    uint64_t cb_version, cb_frame;
    uint32_t cb_filled;             /* bytes at the start of cb_slice that are there (cb_slice()) */
    vk_slice cb_slice;
    uint8_t *data;               /* DEFAULT constant buffers: what UpdateSubresource wrote */
    uint64_t data_version;
} vk_buffer;

typedef struct vk_view {
    VkImageView view, view_unorm;    /* view_unorm: the UNORM view of an sRGB image ("HDR off") */
    VkImageViewType type;
    uint32_t generation;             /* of the image storage the views were made for */
    int lazy_view;                   /* the image had no memory yet: the views are made at its first use */
    uint32_t width, height;
    int pending_clear;
    VkClearValue clear;
    uint32_t clear_aspects;
    VkExtent2D clear_extent;
} vk_view;
static vk_view *view_current(r10_view *v);

typedef struct vk_shader { VkShaderModule module; VkBuffer icb; vk_alloc icb_mem; int module_failed;
    uint32_t cb0_bytes;              /* what it reads of constant buffer 0, 0: not known (cb0_registers) */
} vk_shader;
static uint32_t shader_modules;   /* VkShaderModules made so far (the memory line) */
typedef struct vk_sampler { VkSampler sampler; } vk_sampler;

static vk_image *img(r10_resource *r) { return (vk_image *)r->be; }
static vk_buffer *buf(r10_resource *r) { return (vk_buffer *)r->be; }
static void upload_note_map(r10_resource *r, vk_buffer *b)
{
    if (b->map_serial == r->write_serial) return;
    b->map_serial = r->write_serial;
    if (r->map_type == D3D10_MAP_WRITE_DISCARD) ++upload_discard;
    if (r->map_type == D3D10_MAP_WRITE_NO_OVERWRITE) ++upload_no_overwrite;
}

/* ------------------------------------------------------------------ barriers */
static VkAccessFlags layout_access(VkImageLayout l)
{
    switch (l) {
    case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL: return VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL: return VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL: case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL: return VK_ACCESS_SHADER_READ_BIT;
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL: return VK_ACCESS_TRANSFER_READ_BIT;
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL: return VK_ACCESS_TRANSFER_WRITE_BIT;
    case VK_IMAGE_LAYOUT_GENERAL: return VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    default: return 0;
    }
}

/* Counts everything that can change what preparing the shader resources of a draw does: layouts, pending clears,
 * storage, the deferred depth copy, the submission, the end of a pass.  A draw that finds the number of the draw before and the same
 * resources needs no look at them (vk_draw_inner). */
static uint32_t image_epoch;

static void transition(VkCommandBuffer c, vk_image *im, VkImageLayout to)
{
    keep_depth_copy(im->image);
    if (im->lazy && !image_ready(im)) return;
    if (im->layout == to) return;
    /* A target that is read before anything was written into it: zeros, as on Direct3D 10, not old memory. */
    if (im->target && im->layout == VK_IMAGE_LAYOUT_UNDEFINED && to == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        static unsigned logged;
        if (logged++ < 16) R10_LOG("Vulkan: target %ux%u (format %d) read before it was written: cleared", im->width, im->height, (int)im->format);
        transition(c, im, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkClearColorValue zero = { { 0 } };
        VkImageSubresourceRange all = { VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS };
        vkCmdClearColorImage(c, im->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &all);
    }
    VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, layout_access(im->layout), layout_access(to),
                               im->layout, to, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, im->image,
                               { im->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS } };
    vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    im->layout = to;
    ++image_epoch;
}

static VkImageLayout read_layout(const vk_image *im)
{
    return im->depth_kind ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
}

/* ------------------------------------------------------------------ render passes */
typedef struct pass_key {
    uint32_t color[8], color_count, depth;
    uint8_t color_load[8], depth_load, stencil_load, discard_depth_store, discard_stencil_store;
} pass_key;
typedef struct pass_entry { pass_key key; VkRenderPass pass; struct pass_entry *next; } pass_entry;
static pass_entry *passes;

/* `list`: the render thread's passes, or a background warm worker's own (warm_worker). */
static VkRenderPass render_pass_in(pass_entry **list, const pass_key *k)
{
    for (pass_entry *e = *list; e; e = e->next) if (!memcmp(&e->key, k, sizeof *k)) return e->pass;
    VkAttachmentDescription att[9];
    VkAttachmentReference refs[8], depth_ref;
    uint32_t n = 0;
    for (uint32_t i = 0; i < k->color_count; ++i) {
        refs[i].attachment = k->color[i] ? n : VK_ATTACHMENT_UNUSED;
        refs[i].layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        if (!k->color[i]) continue;
        VkAttachmentDescription a = { 0, (VkFormat)k->color[i], VK_SAMPLE_COUNT_1_BIT, (VkAttachmentLoadOp)k->color_load[i],
                                      VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                      VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
        att[n++] = a;
    }
    if (k->depth) {
        VkAttachmentDescription a = { 0, (VkFormat)k->depth, VK_SAMPLE_COUNT_1_BIT, (VkAttachmentLoadOp)k->depth_load,
                                      VK_ATTACHMENT_STORE_OP_STORE, (VkAttachmentLoadOp)k->stencil_load, VK_ATTACHMENT_STORE_OP_STORE,
                                      VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
        if (panvk_opt(PANVK_ATTACHMENT_LOADS) && k->discard_depth_store) a.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        if (panvk_opt(PANVK_ATTACHMENT_LOADS) && k->discard_stencil_store) a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        depth_ref.attachment = n;
        depth_ref.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        att[n++] = a;
    }
    VkSubpassDescription sub = { 0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, NULL, k->color_count, refs, NULL, k->depth ? &depth_ref : NULL, 0, NULL };
    VkSubpassDependency deps[2] = {
        { VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
          VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, 0 },
        { 0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
          VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, 0 } };
    VkRenderPassCreateInfo ci = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, NULL, 0, n, att, 1, &sub, 2, deps };
    pass_entry *e = (pass_entry *)calloc(1, sizeof *e);
    if (!e) vk_failed(VK_ERROR_OUT_OF_HOST_MEMORY, "allocating Vulkan render pass metadata");
    e->key = *k;
    VkResult r = vkCreateRenderPass(device, &ci, NULL, &e->pass);
    if (r != VK_SUCCESS) vk_failed(r, "vkCreateRenderPass");
    e->next = *list;
    *list = e;
    return e->pass;
}

static VkRenderPass render_pass(const pass_key *k) { return render_pass_in(&passes, k); }

typedef struct fb_entry { VkImageView views[9]; uint32_t count, width, height; VkRenderPass pass; VkFramebuffer fb; struct fb_entry *next; } fb_entry;
#define FB_BUCKETS 256
static fb_entry *framebuffers[FB_BUCKETS];

static VkFramebuffer framebuffer(VkRenderPass pass, const VkImageView *views, uint32_t count, uint32_t w, uint32_t h)
{
    uint64_t hash = 1469598103934665603ull;
    for (uint32_t i = 0; i < count; ++i) { hash ^= (uint64_t)views[i]; hash *= 1099511628211ull; }
    unsigned b = (unsigned)(hash % FB_BUCKETS);
    for (fb_entry *e = framebuffers[b]; e; e = e->next)
        if (e->count == count && e->width == w && e->height == h && e->pass == pass && !memcmp(e->views, views, count * sizeof *views)) return e->fb;
    fb_entry *e = (fb_entry *)calloc(1, sizeof *e);
    if (!e) vk_failed(VK_ERROR_OUT_OF_HOST_MEMORY, "allocating Vulkan framebuffer metadata");
    memcpy(e->views, views, count * sizeof *views);
    e->count = count; e->width = w; e->height = h; e->pass = pass;
    VkFramebufferCreateInfo ci = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, pass, count, views, w, h, 1 };
    VkResult r = vkCreateFramebuffer(device, &ci, NULL, &e->fb);
    if (r != VK_SUCCESS) vk_failed(r, "vkCreateFramebuffer");
    e->next = framebuffers[b];
    framebuffers[b] = e;
    return e->fb;
}

static void forget_framebuffers(VkImageView view)
{
    for (unsigned b = 0; b < FB_BUCKETS; ++b)
        for (fb_entry **p = &framebuffers[b]; *p;) {
            int uses = 0;
            for (uint32_t i = 0; i < (*p)->count; ++i) if ((*p)->views[i] == view) uses = 1;
            if (uses) { fb_entry *e = *p; *p = e->next; dead_push(DEAD_FRAMEBUFFER, (uint64_t)e->fb, NULL); free(e); }
            else p = &(*p)->next;
        }
}

/* The pass being recorded. */
static struct {
    int active;
    r10_view *rtv[8]; uint32_t rtv_count; r10_view *dsv;
    VkRenderPass pass;           /* compatible pass of the formats (LOAD) for the pipelines */
    uint32_t width, height;      /* the render area (top-left); the scene area when `limited` */
    int limited;
    r10_query *occlusion;        /* an occlusion query running in this pass */
} cur;

/* The render scale draws the scene into the top-left of full-size targets (android/host/bioshock_render10.c).
 * While the host reports that scene area, passes on targets of the full size get it as their render area, so
 * a tiler bins, clears, loads and stores only that region: every pass of the Adreno 618 at 50 % covered all
 * 2400x1080 (an empty clear pass 1.8 ms).  A draw reaching outside restarts its pass on the whole target. */
static int area_full_next;
static unsigned area_restarts;

static void pending_clear_flush(r10_view *v);
static void occlusion_pass_end(void);
static void occlusion_pass_begin(void);
static void harvest(uint32_t frame);
static r10_query *active_occlusion;
static r10_view *left_pass;    /* no_effect_drop(): the pass of this target alone that would be open now */
#define QUERY_POOL_SIZE 2048
static VkQueryPool occlusion_pools[3];
static uint32_t occlusion_used[3];
static PFN_vkResetQueryPoolEXT host_reset_queries;

static int debug_flags(void)
{
    static int flags = -1;
    if (flags < 0) { const char *e = getenv("BIOSHOCK_R10_DEBUG"); flags = e ? atoi(e) : 0; }
    return flags;
}

/* GPU time of a frame: timestamps around its commands, read when its fences have signalled. */
static VkQueryPool gpu_timer_pool;
static double gpu_timer_ns_per_tick;

/* Traced frames: GPU time of every render pass (timestamps before its begin and after its end). */
#define PASS_TIMERS 256
static VkQueryPool pass_timer_pool;
static struct { uint32_t color, depth, w, h, load_color, load_depth, first_draw, last_draw; const char *op; } pass_info[PASS_TIMERS];
static uint32_t pass_timer_count;
static int pass_timer_open;

static void end_pass(void)
{
    left_pass = NULL;
    if (!cur.active) return;
    if (r10_dev && r10_dev->tracing) {
        /* who ends the pass: offsets in the library (llvm-addr2line -f -i -e libbioshock2.so) */
        Dl_info a = { 0 };
        void *r0 = __builtin_return_address(0);
        dladdr(r0, &a);
        R10_LOG("PASS end after draw %u from +%lx", r10_dev->stats.draws, (unsigned long)((uintptr_t)r0 - (uintptr_t)a.dli_fbase));
    }
    occlusion_pass_end();
    vkCmdEndRenderPass(cmd);
    cur.active = 0;
    ++image_epoch;   /* an image of this pass that a shader wants to read can be prepared now */
    if (pass_timer_open) {
        vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pass_timer_pool, 2 * pass_timer_count + 1);
        pass_info[pass_timer_count].last_draw = r10_dev ? r10_dev->stats.draws : 0;
        ++pass_timer_count;
        pass_timer_open = 0;
    }
    dl_boundary();
}

/* Traced frames: GPU time of work outside the passes (copies, mips, the present pass). */
static int op_timer_begin(const char *op, uint32_t w, uint32_t h)
{
    if (!r10_dev || !r10_dev->tracing || !pass_timer_pool || pass_timer_count >= PASS_TIMERS) return 0;
    end_pass();
    vkCmdResetQueryPool(cmd, pass_timer_pool, 2 * pass_timer_count, 2);
    vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, pass_timer_pool, 2 * pass_timer_count);
    memset(&pass_info[pass_timer_count], 0, sizeof pass_info[0]);
    pass_info[pass_timer_count].op = op; pass_info[pass_timer_count].w = w; pass_info[pass_timer_count].h = h;
    return 1;
}
static void op_timer_end(int open)
{
    if (!open) return;
    vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pass_timer_pool, 2 * pass_timer_count + 1);
    ++pass_timer_count;
}

static uint8_t attachment_load(r10_view *target, VkImageAspectFlags aspect, int with_loads)
{
    if (!with_loads) return VK_ATTACHMENT_LOAD_OP_LOAD;
    vk_view *v = (vk_view *)target->be;
    if (v->pending_clear && (v->clear_aspects & aspect)) return VK_ATTACHMENT_LOAD_OP_CLEAR;
    if (panvk_opt(PANVK_ATTACHMENT_LOADS) && img(target->res)->layout == VK_IMAGE_LAYOUT_UNDEFINED) return VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    return VK_ATTACHMENT_LOAD_OP_LOAD;
}

static pass_key targets_key(r10_view **rtv, uint32_t count, r10_view *dsv, int with_loads)
{
    pass_key k;
    memset(&k, 0, sizeof k);
    k.color_count = count;
    for (uint32_t i = 0; i < count; ++i) {
        if (!rtv[i]) continue;
        k.color[i] = img(rtv[i]->res)->format;
        k.color_load[i] = attachment_load(rtv[i], VK_IMAGE_ASPECT_COLOR_BIT, with_loads);
    }
    if (dsv) {
        k.depth = img(dsv->res)->format;
        k.depth_load = attachment_load(dsv, VK_IMAGE_ASPECT_DEPTH_BIT, with_loads);
        k.stencil_load = attachment_load(dsv, VK_IMAGE_ASPECT_STENCIL_BIT, with_loads);
        if (!img(dsv->res)->depth_kind || !dsv->fmt->stencil) k.stencil_load = (uint8_t)VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    }
    return k;
}

static void pending_flush_conflicts(r10_view *v, VkExtent2D extent);
static void pending_forget(r10_view *v);
static r10_view *left_clear;   /* no_effect_drop(): the draw that would have carried out the pending clear of this view was left out */
static void left_clear_settle(r10_view **attachments, uint32_t n, VkExtent2D extent);
static void left_clear_now(void);

static uint64_t area_seen;   /* picture after the last one with a scene area */
static VkExtent2D render_extent(uint32_t w, uint32_t h)
{
    if (r10_area.w && r10_dev) area_seen = r10_dev->frame + 1;
    if (r10_area.w && w == r10_area.full_w && h == r10_area.full_h && !area_full_next)
        return (VkExtent2D){ r10_area.w, r10_area.h };
    return (VkExtent2D){ w, h };
}

/* A standalone deferred clear uses its original extent even after the render scale changes. */
static int begin_pass_area(r10_view **rtv, uint32_t count, r10_view *dsv, const VkExtent2D *clear_extent)
{
    end_pass();
    uint32_t w = 0xFFFFFFFFu, h = 0xFFFFFFFFu;
    VkImageView views[9];
    VkClearValue clears[9];
    r10_view *attachments[9];
    uint32_t n = 0;
    memset(clears, 0, sizeof clears);
    for (uint32_t i = 0; i <= count; ++i) {
        r10_view *target = i == count ? dsv : rtv[i];
        if (!target) continue;
        vk_view *v = view_current(target);
        if (!v || !v->view) return 0;
        attachments[n] = target;
        if (v->width < w) w = v->width;
        if (v->height < h) h = v->height;
        views[n++] = v->view;
    }
    if (!n) return 0;
    VkExtent2D extent = clear_extent ? *clear_extent : render_extent(w, h);
    uint32_t rw = extent.width, rh = extent.height;
    int limited = rw < w || rh < h;
    if (!clear_extent) area_full_next = 0;
    if (left_clear) left_clear_settle(attachments, n, extent);
    for (uint32_t i = 0; i < n; ++i) {
        if (panvk_opt(PANVK_ATTACHMENT_LOADS) && !clear_extent) pending_flush_conflicts(attachments[i], extent);
        vk_view *v = (vk_view *)attachments[i]->be;
        if (v->pending_clear) clears[i] = v->clear;
    }
    pass_key k = targets_key(rtv, count, dsv, 1), compatible = targets_key(rtv, count, dsv, 0);
    if (clear_extent && dsv && img(dsv->res)->layout == VK_IMAGE_LAYOUT_UNDEFINED) {
        /* This pass contains only its clear. The other aspect began undefined and no draw writes it. */
        VkImageAspectFlags cleared = ((vk_view *)dsv->be)->clear_aspects;
        k.discard_depth_store = !(cleared & VK_IMAGE_ASPECT_DEPTH_BIT);
        k.discard_stencil_store = !(cleared & VK_IMAGE_ASPECT_STENCIL_BIT);
    }
    for (uint32_t i = 0; i < n; ++i) {
        r10_view *target = attachments[i];
        vk_image *im = img(target->res);
        VkImageLayout to = target == dsv ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        transition(cmd, im, to);
        im->gpu_use = submit_serial;
    }
    VkRenderPass pass = render_pass(&k);
    cur.pass = render_pass(&compatible);
    /* Use the actual load/store pass for framebuffer creation as a conservative PanVK workaround. */
    VkFramebuffer fb = framebuffer(pass, views, n, w, h);
    VkRenderPassBeginInfo bi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, pass, fb, { { 0, 0 }, { rw, rh } }, n, clears };
    if (r10_dev && r10_dev->tracing && gpu_timer_pool) {
        if (!pass_timer_pool) {
            VkQueryPoolCreateInfo qi = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_TIMESTAMP, 2 * PASS_TIMERS, 0 };
            if (vkCreateQueryPool(device, &qi, NULL, &pass_timer_pool) != VK_SUCCESS) pass_timer_pool = VK_NULL_HANDLE;
        }
        if (pass_timer_pool && pass_timer_count < PASS_TIMERS) {
            vkCmdResetQueryPool(cmd, pass_timer_pool, 2 * pass_timer_count, 2);
            vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, pass_timer_pool, 2 * pass_timer_count);
            pass_info[pass_timer_count].op = NULL;   /* a copy may have had this entry in the traced picture before */
            pass_info[pass_timer_count].color = count && rtv[0] ? (uint32_t)img(rtv[0]->res)->format : 0;
            pass_info[pass_timer_count].depth = dsv ? (uint32_t)img(dsv->res)->format : 0;
            pass_info[pass_timer_count].w = rw; pass_info[pass_timer_count].h = rh;
            pass_info[pass_timer_count].load_color = k.color_load[0]; pass_info[pass_timer_count].load_depth = k.depth_load;
            pass_info[pass_timer_count].first_draw = r10_dev->stats.draws + 1;
            pass_timer_open = 1;
        }
    }
    vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
    for (uint32_t i = 0; i < n; ++i) {
        vk_view *v = (vk_view *)attachments[i]->be;
        if (v->pending_clear && panvk_opt(PANVK_ATTACHMENT_LOADS) && !clear_extent) pending_forget(attachments[i]);
        v->pending_clear = 0;
    }
    cur.active = 1;
    memcpy(cur.rtv, rtv, count * sizeof *rtv);
    cur.rtv_count = count;
    cur.dsv = dsv;
    cur.width = rw;
    cur.height = rh;
    cur.limited = limited;
    if (r10_dev) ++r10_dev->stats.passes;
    occlusion_pass_begin();
    return 1;
}

static int begin_pass(r10_view **rtv, uint32_t count, r10_view *dsv)
{
    return begin_pass_area(rtv, count, dsv, NULL);
}

/* Carries out the clear left behind by no_effect_drop(), over the whole view as the draw's pass would have done. */
static void left_clear_now(void)
{
    r10_view *v = left_clear;
    vk_view *bv = (vk_view *)v->be;
    left_clear = NULL;
    if (!bv || !bv->pending_clear) return;
    VkExtent2D full = { bv->width, bv->height };
    r10_view *open = left_pass;
    begin_pass_area(&v, 1, NULL, &full);
    end_pass();
    left_pass = open;
}

/* That clear may become the load op of a pass only where that is the same as before: through the same view and over all of it.
 * Otherwise it is carried out before the pass: no pass comes between the draw that was left
 * out and its clear. */
static void left_clear_settle(r10_view **attachments, uint32_t n, VkExtent2D extent)
{
    r10_view *v = left_clear;
    vk_view *bv = (vk_view *)v->be;
    if (!bv || !bv->pending_clear) { left_clear = NULL; return; }
    uint32_t same = 0;
    for (uint32_t i = 0; i < n; ++i) same += attachments[i] == v;
    if (same && extent.width == bv->width && extent.height == bv->height) left_clear = NULL;
    else left_clear_now();
}

/* A clear nobody drew into: an empty pass with the clear as its load op. */
static void pending_clear_flush(r10_view *v)
{
    vk_view *bv = (vk_view *)v->be;
    if (!bv || !bv->pending_clear) return;
    const VkExtent2D *extent = panvk_opt(PANVK_ATTACHMENT_LOADS) ? &bv->clear_extent : NULL;
    if (v->obj.kind == R10_KIND_RTV) begin_pass_area(&v, 1, NULL, extent);
    else begin_pass_area(NULL, 0, v, extent);
    end_pass();
}

static int is_attachment(const r10_view *v)
{
    if (!cur.active) return 0;
    for (uint32_t i = 0; i < cur.rtv_count; ++i) if (cur.rtv[i] == v) return 1;
    return cur.dsv == v;
}

static int image_in_pass(const vk_image *im)
{
    if (!cur.active) return 0;
    for (uint32_t i = 0; i < cur.rtv_count; ++i) if (cur.rtv[i] && img(cur.rtv[i]->res) == im) return 1;
    return cur.dsv && img(cur.dsv->res) == im;
}

/* Views with pending clears of one resource (before it is read, copied or destroyed). */
#define MAX_PENDING 64
static r10_view *pending[MAX_PENDING];
static uint32_t pending_count;

/* Only an identical view and render area can merge clears. Different views may alias, even
 * when the guest uses distinct IDs or formats. Commit their clear before the next operation. */
static void pending_flush_conflicts(r10_view *v, VkExtent2D extent)
{
    for (uint32_t i = 0; i < pending_count; ++i) {
        r10_view *other = pending[i];
        vk_view *bv = (vk_view *)other->be;
        if (other->res == v->res && bv->pending_clear &&
            (other != v || bv->clear_extent.width != extent.width || bv->clear_extent.height != extent.height))
            pending_clear_flush(other);
    }
}

static void prepare_clear(r10_view *v)
{
    if (left_clear && left_clear->res == v->res) left_clear_now();   /* two clears of one resource: both, in their order */
    if (!panvk_opt(PANVK_ATTACHMENT_LOADS)) return;
    vk_view *bv = (vk_view *)v->be;
    VkExtent2D extent = render_extent(bv->width, bv->height);
    pending_flush_conflicts(v, extent);
    if (!is_attachment(v) && image_in_pass(img(v->res))) end_pass();
    bv->clear_extent = extent;
}

static void pending_add(r10_view *v)
{
    ++image_epoch;
    for (uint32_t i = 0; i < pending_count; ++i) if (pending[i] == v) return;
    if (pending_count == MAX_PENDING) { pending_clear_flush(pending[0]); memmove(pending, pending + 1, --pending_count * sizeof *pending); }
    pending[pending_count++] = v;
}

/* r NULL: every pending clear (the frame ends), except those of targets that never had memory: their clear waits
 * for their first use (an attachment takes it as its load op, a read or copy flushes it first). */
static void pending_flush_resource(r10_resource *r)
{
    for (uint32_t i = 0; i < pending_count;) {
        if (!r && img(pending[i]->res) && img(pending[i]->res)->lazy) { ++i; continue; }
        if (pending[i]->res == r || !r) {
            r10_view *v = pending[i];
            memmove(pending + i, pending + i + 1, (--pending_count - i) * sizeof *pending);
            pending_clear_flush(v);
        } else ++i;
    }
}

static void pending_forget(r10_view *v)
{
    for (uint32_t i = 0; i < pending_count; ++i)
        if (pending[i] == v) { memmove(pending + i, pending + i + 1, (--pending_count - i) * sizeof *pending); return; }
}

/* BIOSHOCK_R10_DRAW_CACHE: 0 = every draw builds its descriptor set, pipeline key and resource barriers from scratch;
 * 1 = sets are kept across frames (r10_vk_sets.h), unchanged parts of the state of the draw before are not looked at
 * again and command pools are reset on the command worker; 2 = 1 and the old results as well: differences are logged. */
static int draw_cache;
#include "r10_vk_sets.h"

/* ------------------------------------------------------------------ submission */
/* Whether Direct3D work was recorded since the last submission: an EVENT query ended before any
 * completes with that submission (ReduceMouseLag ends one right after Present and waits for it a frame
 * later; tying it to the next submission would serialise the CPU and the GPU). */
static int work_recorded;

static uint64_t done_marker_read(void);
static VkCommandBuffer bound_cmd;
static void begin_frame_commands(void)
{
    vk_frame *f = &frames[frame_index];
    cmd = new_cb(f);
    bound_cmd = VK_NULL_HANDLE;   /* a reset pool hands out the same handles again: nothing is bound in it */
    work_recorded = 0;
    if (gpu_timer_pool && !f->timed && f->fence_count == 0) {
        vkCmdResetQueryPool(cmd, gpu_timer_pool, 2 * frame_index, 2);
        vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, gpu_timer_pool, 2 * frame_index);
        f->timed = 1;
    }
    upload_cmd = VK_NULL_HANDLE;
    upload_used = 0;
}

static VkCommandBuffer uploads(void)
{
    if (!upload_cmd) upload_cmd = new_cb(&frames[frame_index]);
    upload_used = 1;
    return upload_cmd;
}

/* Always-on light breadcrumbs (playtest): the last submissions and the wait in progress, logged when the device
 * is lost. A few stores per submit; no GPU work. */
typedef struct lost_crumb { uint64_t serial, frame, ns; uint32_t draws, passes, partial; } lost_crumb;
static lost_crumb lost_crumbs[32];
static uint32_t lost_crumb_next;
static const char *lost_wait_what = "";
static uint64_t lost_wait_serial, lost_wait_ns;
static uint64_t submit_serial_snapshot(void);
static uint64_t completed_serial_snapshot(void);
static void lost_crumbs_dump(VkResult r, const char *what)
{
    uint64_t now = r10_now_ns();
    R10_LOG("VK_LOST %s result=%d frame=%llu submitted=%llu completed=%llu waiting=%s serial=%llu for %.1f ms",
            what ? what : "", (int)r, (unsigned long long)(r10_dev ? r10_dev->frame : 0),
            (unsigned long long)submit_serial_snapshot(), (unsigned long long)completed_serial_snapshot(),
            lost_wait_what && *lost_wait_what ? lost_wait_what : "-", (unsigned long long)lost_wait_serial,
            lost_wait_ns ? (double)(now - lost_wait_ns) / 1e6 : 0.0);
    uint32_t n = lost_crumb_next < 32 ? lost_crumb_next : 32;
    for (uint32_t i = 0; i < n; ++i) {
        const lost_crumb *c = &lost_crumbs[(lost_crumb_next - n + i) % 32];
        R10_LOG("VK_LOST submit=%llu frame=%llu draws=%u passes=%u %s age=%.1f ms", (unsigned long long)c->serial,
                (unsigned long long)c->frame, c->draws, c->passes, c->partial ? "partial" : "frame",
                (double)(now - c->ns) / 1e6);
    }
}

/* A lost device ends this start (the launcher's renderer failure policy, r10_failure.c): nothing drawn after it
 * reaches the screen, and the launcher offers another renderer when the loss came early. */
static __attribute__((noreturn)) void vk_failed(VkResult r, const char *what)
{
    lost_crumbs_dump(r, what);
    if (r == VK_ERROR_DEVICE_LOST) dl_dump(done_marker_read() + 1);
    if (r == VK_ERROR_DEVICE_LOST && device_fault_info) {
        VkDeviceFaultCountsEXT counts = { VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT };
        VkResult fault_result = device_fault_info(device, &counts, NULL);
        R10_LOG("VK_DL fault counts result=%d addresses=%u vendor=%u binary=%llu", fault_result,
                counts.addressInfoCount, counts.vendorInfoCount, (unsigned long long)counts.vendorBinarySize);
        if (fault_result == VK_SUCCESS && counts.addressInfoCount <= 256 && counts.vendorInfoCount <= 256 && counts.vendorBinarySize <= (16u << 20)) {
            VkDeviceFaultAddressInfoEXT addresses[256];
            VkDeviceFaultVendorInfoEXT vendors[256];
            void *binary = counts.vendorBinarySize ? malloc(counts.vendorBinarySize) : NULL;
            VkDeviceFaultInfoEXT info = { VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT, NULL, {0}, addresses, vendors, binary };
            if (!counts.vendorBinarySize || binary) {
                fault_result = device_fault_info(device, &counts, &info);
                R10_LOG("VK_DL fault result=%d description=%s", fault_result, info.description);
                for (uint32_t i = 0; i < counts.addressInfoCount && i < 256; ++i)
                    R10_LOG("VK_DL fault address type=%d address=%016llx precision=%llu", addresses[i].addressType,
                            (unsigned long long)addresses[i].reportedAddress, (unsigned long long)addresses[i].addressPrecision);
                for (uint32_t i = 0; i < counts.vendorInfoCount && i < 256; ++i)
                    R10_LOG("VK_DL fault vendor=%s code=%016llx data=%016llx", vendors[i].description,
                            (unsigned long long)vendors[i].vendorFaultCode, (unsigned long long)vendors[i].vendorFaultData);
                if (fault_result == VK_SUCCESS && binary && counts.vendorBinarySize) {
                    char path[1200];
                    snprintf(path, sizeof path, "%s/w29-vk-fault.bin", void_data_dir() ? void_data_dir() : ".");
                    FILE *out = fopen(path, "wb");
                    if (out) { fwrite(binary, 1, counts.vendorBinarySize, out); fclose(out); R10_LOG("VK_DL vendor binary saved: %s", path); }
                }
            }
            free(binary);
        }
    }
    char reason[160];
    const char *result = "Vulkan error";
    switch (r) {
    case VK_ERROR_DEVICE_LOST: result = "VK_ERROR_DEVICE_LOST"; break;
    case VK_ERROR_OUT_OF_HOST_MEMORY: result = "VK_ERROR_OUT_OF_HOST_MEMORY"; break;
    case VK_ERROR_OUT_OF_DEVICE_MEMORY: result = "VK_ERROR_OUT_OF_DEVICE_MEMORY"; break;
    case VK_TIMEOUT: result = "GPU timeout"; break;
    default: break;
    }
    snprintf(reason, sizeof reason, "%s: %s (%d)", what, result, (int)r);
    /* Late losses can fall outside the launcher's recovery-offer window. Preserve
     * an actionable alternative in its ordinary failure record too. */
    if (r == VK_ERROR_DEVICE_LOST && gpu_props.vendorID == 0x13b5) {
        size_t used = strlen(reason);
        snprintf(reason + used, sizeof reason - used, "; try OpenGL ES in the launcher");
    }
    r10_renderer_failed(r == VK_ERROR_DEVICE_LOST || r10_renderer_has_presented(), reason);
}

static void vk_lost(VkResult r, const char *what)
{
    if (r == VK_ERROR_DEVICE_LOST) vk_failed(r, what);
}

/* A surface or swap chain the driver refuses before the first presented frame: the renderer did not start. A
 * surface that went away meanwhile (Home during the start) is no failure; the next window tries again. */
static void vk_present_refused(VkResult r, const char *what)
{
    vk_lost(r, what);
    if (r10_renderer_has_presented() || r == VK_ERROR_SURFACE_LOST_KHR || r == VK_ERROR_OUT_OF_DATE_KHR) return;
    char reason[160];
    snprintf(reason, sizeof reason, "%s: %d", what, (int)r);
    r10_renderer_failed(0, reason);
}

static void wait_frame_fences(vk_frame *f)
{
    uint64_t wait_start = r10_now_ns();
    void_machine_lend_begin();   /* the audio producer may render meanwhile (threads.c, Loans) */
    VkResult r;
    int dumped = 0;
    do {
        r = vkWaitForFences(device, f->fence_count, f->fences, VK_TRUE, dl_diag() ? 100000000ull : 15000000000ull);
        if (r == VK_TIMEOUT && dl_diag() && !dumped && r10_now_ns() - wait_start > 500000000ull) {
            void_machine_lend_end();
            dl_dump(done_marker_read() + 1);
            void_machine_lend_begin();
            dumped = 1;
        }
    } while (r == VK_TIMEOUT && dl_diag() && r10_now_ns() - wait_start < 15000000000ull);
    void_machine_lend_end();
    if (r10_dev) r10_dev->stats.wait_us += (uint32_t)((r10_now_ns() - wait_start) / 1000);
    if (dl_diag() && r10_now_ns() - wait_start > 500000000ull)
        R10_LOG("VK_DL fence wait %.3f ms result=%d serial=%llu", (r10_now_ns() - wait_start) / 1e6,
                r, (unsigned long long)f->serial);
    if (r != VK_SUCCESS) vk_failed(r, "vkWaitForFences");
    if (f->serial > completed_serial) completed_serial = f->serial;
}

static void wait_frame(vk_frame *f)
{
    if (!f->fence_count) return;
    wait_frame_fences(f);
    VkResult r = vkResetFences(device, f->fence_count, f->fences);
    if (r != VK_SUCCESS) vk_failed(r, "vkResetFences");
    f->fence_count = 0;
}

/* A bounded fence pool per slot. Avoid per-frame driver object allocation/destruction
 * as well as upload allocation churn; a reset fence has already completed all its work. */
static VkFence frame_fence(vk_frame *f)
{
    if (f->fence_count == (dl_split() ? 512u : 16u)) wait_frame(f);
    if (f->fence_count == f->fence_allocated) {
        VkFenceCreateInfo fi = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, 0 };
        VkResult r = vkCreateFence(device, &fi, NULL, &f->fences[f->fence_allocated]);
        if (r != VK_SUCCESS) vk_failed(r, "vkCreateFence");
        ++f->fence_allocated;
    }
    return f->fences[f->fence_count];
}

/* Submits what was recorded; `wait`/`signal` are the present semaphores of the frame's last submit. */
/* Completion marker: each submission ends with a write of its serial into a small host-visible buffer, so
 * whether the GPU finished it is a memory read.  vkGetFenceStatus of Turnip (PurpleVK) on KGSL waits for the
 * GPU (KGSL_IOCTL_DEVICE_WAITTIMESTAMP_CTXTID): 6.7 ms per frame of the game's query polls on the RMX3851,
 * the CPU and the GPU ran one after the other.  Fences stay for the waits that must block. */
static VkBuffer done_buf;
static VkDeviceMemory done_mem;
static volatile uint32_t *done_map;
static int done_coherent, done_tried;

static void done_marker_init(void)
{
    done_tried = 1;
    if (debug_flags() & 16384) { R10_LOG("Vulkan: completion marker off (fence status polling)"); return; }
    VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, 64, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                              VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
    if (vkCreateBuffer(device, &bi, NULL, &done_buf) != VK_SUCCESS) { done_buf = VK_NULL_HANDLE; return; }
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(device, done_buf, &req);
    const VkMemoryPropertyFlags vis = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, coh = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                cached = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    int type = memory_type(req.memoryTypeBits, vis | coh | cached, 0);
    if (type < 0) type = memory_type(req.memoryTypeBits, vis | coh, 0);
    if (type < 0) type = memory_type(req.memoryTypeBits, vis, 0);
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, (uint32_t)(type < 0 ? 0 : type) };
    void *map = NULL;
    if (type < 0 || vkAllocateMemory(device, &ai, NULL, &done_mem) != VK_SUCCESS ||
        vkBindBufferMemory(device, done_buf, done_mem, 0) != VK_SUCCESS ||
        vkMapMemory(device, done_mem, 0, VK_WHOLE_SIZE, 0, &map) != VK_SUCCESS) {
        R10_LOG("Vulkan: no completion marker, fence status polling");
        vkDestroyBuffer(device, done_buf, NULL); done_buf = VK_NULL_HANDLE;
        if (done_mem) { vkFreeMemory(device, done_mem, NULL); done_mem = VK_NULL_HANDLE; }
        return;
    }
    done_coherent = (mem_props.memoryTypes[type].propertyFlags & coh) != 0;
    done_map = (volatile uint32_t *)map;
    *done_map = 0;
    R10_LOG("Vulkan: completion marker in memory type %d (%s)", type, done_coherent ? "coherent" : "invalidated");
}

/* The last serial the marker reports finished (0 without a marker). */
static uint64_t done_marker_read(void)
{
    if (!done_map) return 0;
    if (!done_coherent) {
        VkMappedMemoryRange range = { VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, NULL, done_mem, 0, VK_WHOLE_SIZE };
        vkInvalidateMappedMemoryRanges(device, 1, &range);
    }
    return __atomic_load_n(done_map, __ATOMIC_ACQUIRE);
}

static void present_drain(void);

/* Optional device-loss breadcrumbs: no GPU readbacks or per-draw logging. */
static int dl_diag(void)
{
    static int enabled = -1;
    if (enabled < 0) enabled = r10_env_int("BIOSHOCK_VK_DL_DIAG", 0, 0, 1);
    return enabled;
}
typedef struct dl_draw {
    uint64_t serial, frame, vs, ps;
    uint32_t draw, count, first, instances, index_hi, vertex_hi, ring_used, queries;
    int32_t base;
    uint32_t color[8], depth, width, height, blend, depth_test, depth_write, topology;
} dl_draw;
#define DL_HISTORY 2048u
static dl_draw dl_history[DL_HISTORY];
static uint32_t dl_next;
static uint64_t dl_draws, dl_oob, dl_ring_oob, dl_home_oob, dl_missing_inputs, dl_skipped;
static uint32_t dl_segment_draws, dl_max_decal_indices;
static int dl_split(void)
{
    static int value = -1;
    if (value < 0) value = dl_diag() ? r10_env_int("BIOSHOCK_VK_DL_SPLIT", 0, 0, 4096) : 0;
    return value;
}
static int dl_hash_list(const char *list, uint64_t hash)
{
    if (!hash || !list) return 0;
    while (*list) {
        char *end;
        uint64_t value = strtoull(list, &end, 16);
        if (end == list) { ++list; continue; }
        if (hash == value) return 1;
        list = end;
    }
    return 0;
}
static int dl_draw_boundary(r10_shader *ps)
{
    static const char *hashes;
    static int initialized, step;
    if (!dl_split()) return 0;
    if (!initialized) {
        hashes = getenv("BIOSHOCK_VK_DL_SPLIT_PS");
        step = r10_env_int("BIOSHOCK_VK_DL_DRAW_STEP", dl_split() > 1 ? dl_split() : 0, 0, 4096);
        initialized = 1;
    }
    if (!step || dl_segment_draws < (uint32_t)step) return 0;
    return !hashes || !*hashes || dl_hash_list(hashes, ps && ps->lib ? ps->lib->hash : 0);
}
static int dl_skip(r10_state *st, const r10_draw *dr)
{
    static int classes = -1;
    static const char *ps, *vs;
    if (!dl_diag()) return 0;
    if (classes < 0) {
        classes = r10_env_int("BIOSHOCK_VK_DL_SKIP_CLASS", 0, 0, 31);
        ps = getenv("BIOSHOCK_VK_DL_SKIP_PS"); vs = getenv("BIOSHOCK_VK_DL_SKIP_VS");
        R10_LOG("VK_DL options split=%d skip_class=%d skip_ps=%s skip_vs=%s", dl_split(), classes, ps ? ps : "", vs ? vs : "");
    }
    int blend = st->blend && st->blend->d.blend.enable[0];
    int depth = !st->depth || st->depth->d.depth.depth_enable;
    int write = !st->depth || st->depth->d.depth.depth_write_mask;
    int color = 0;
    for (uint32_t i = 0; i < st->rtv_count; ++i) color |= st->rtv[i] != NULL;
    int skip = ((classes & 1) && blend) || ((classes & 2) && !color) ||
               ((classes & 4) && depth && !write) || ((classes & 8) && !depth) ||
               ((classes & 16) && dr->count > 3000) ||
               dl_hash_list(ps, st->ps.shader && st->ps.shader->lib ? st->ps.shader->lib->hash : 0) ||
               dl_hash_list(vs, st->vs.shader && st->vs.shader->lib ? st->vs.shader->lib->hash : 0);
    if (skip) ++dl_skipped;
    return skip;
}
typedef struct dl_submit { uint64_t serial, frame; uint32_t first, last, draws; } dl_submit;
static dl_submit dl_submits[4096];
static uint32_t dl_submit_next;
static uint32_t dl_segment_first, dl_segment_last;

static void dl_dump(uint64_t serial)
{
    if (!dl_diag()) return;
    dl_inputs_dump();
    dl_rt_dump();
    R10_LOG("VK_DL draws=%llu oob=%llu submitted=%llu completed=%llu epoch=%llu ring_oob=%llu home_oob=%llu missing_inputs=%llu",
            (unsigned long long)dl_draws, (unsigned long long)dl_oob,
            (unsigned long long)submit_serial, (unsigned long long)completed_serial, (unsigned long long)upload_epoch,
            (unsigned long long)dl_ring_oob, (unsigned long long)dl_home_oob, (unsigned long long)dl_missing_inputs);
    /* logd drops bursts of draw lines. Preserve the complete history in the QA profile. */
    char path[1200];
    snprintf(path, sizeof path, "%s/w22-vk-dl-history.txt", void_data_dir() ? void_data_dir() : ".");
    FILE *out = fopen(path, "w");
    R10_LOG("VK_DL first_unfinished=%llu marker=%llu skipped=%llu split=%d", (unsigned long long)serial,
            (unsigned long long)done_marker_read(), (unsigned long long)dl_skipped, dl_split());
    uint32_t ns = dl_submit_next < 4096 ? dl_submit_next : 4096;
    for (uint32_t i = 0; i < ns; ++i) {
        const dl_submit *v = &dl_submits[(dl_submit_next - ns + i) % 4096];
        if (out) fprintf(out, "VK_DL submit=%llu frame=%llu first=%u last=%u draws=%u\n",
                (unsigned long long)v->serial, (unsigned long long)v->frame, v->first, v->last, v->draws);
        if (v->serial >= serial && v->serial < serial + 4)
            R10_LOG("VK_DL submit=%llu frame=%llu first=%u last=%u draws=%u",
                (unsigned long long)v->serial, (unsigned long long)v->frame, v->first, v->last, v->draws);
    }
    uint64_t first_pending = 0, fence_complete = 0;
    uint32_t lost_fences = 0;
    for (uint32_t slot = 0; slot < FRAMES; ++slot) {
        vk_frame *f = &frames[slot];
        for (uint32_t i = 0; i < f->fence_count; ++i) {
            VkResult status = vkGetFenceStatus(device, f->fences[i]);
            uint64_t fs = f->fence_serials[i];
            if (status == VK_SUCCESS && fs > fence_complete) fence_complete = fs;
            if (status == VK_NOT_READY && (!first_pending || fs < first_pending)) first_pending = fs;
            if (status == VK_ERROR_DEVICE_LOST) ++lost_fences;
        }
    }
    R10_LOG("VK_DL fence_snapshot first_pending=%llu complete=%llu marker=%llu lost=%u",
            (unsigned long long)first_pending, (unsigned long long)fence_complete,
            (unsigned long long)done_marker_read(), lost_fences);
    char fence_path[1200];
    snprintf(fence_path, sizeof fence_path, "%s/w29-vk-fences.txt", void_data_dir() ? void_data_dir() : ".");
    FILE *fence_out = fopen(fence_path, "a");
    if (fence_out) {
        fprintf(fence_out, "VK_DL fence_snapshot ns=%llu first_pending=%llu complete=%llu marker=%llu lost=%u\n",
                (unsigned long long)r10_now_ns(), (unsigned long long)first_pending, (unsigned long long)fence_complete,
                (unsigned long long)done_marker_read(), lost_fences);
        fclose(fence_out);
    }
    uint32_t logged = 0;
    uint32_t n = dl_next < DL_HISTORY ? dl_next : DL_HISTORY;
    for (uint32_t i = 0; i < n; ++i) {
        const dl_draw *v = &dl_history[(dl_next - n + i) % DL_HISTORY];
        char line[700];
        snprintf(line, sizeof line, "VK_DL serial=%llu frame=%llu draw=%u count=%u first=%u instances=%u base=%d index_hi=%u vertex_hi=%u ring=%u queries=%u vs=%016llx ps=%016llx color=%u,%u,%u,%u,%u,%u,%u,%u depth=%u size=%ux%u blend=%u depth_test=%u depth_write=%u topology=%u",
                (unsigned long long)v->serial, (unsigned long long)v->frame, v->draw, v->count, v->first,
                v->instances, v->base, v->index_hi, v->vertex_hi, v->ring_used, v->queries,
                (unsigned long long)v->vs, (unsigned long long)v->ps,
                v->color[0], v->color[1], v->color[2], v->color[3], v->color[4], v->color[5], v->color[6], v->color[7],
                v->depth, v->width, v->height, v->blend, v->depth_test, v->depth_write, v->topology);
        if (out) fprintf(out, "%s\n", line);
        if (v->serial == serial && logged++ < 24) R10_LOG("%s", line);
    }
    if (out) { fclose(out); R10_LOG("VK_DL complete history saved: %s", path); }
}

#define SUBMIT_BUFFERS (2 + 2 * DEPTH_COPIES)
static uint32_t finish_commands(VkCommandBuffer list[SUBMIT_BUFFERS])
{
    uint32_t n = 0;
    if (upload_used) { vkEndCommandBuffer(upload_cmd); list[n++] = upload_cmd; }
    for (uint32_t i = 0; i < depth_copy_count; ++i) {
        list[n++] = depth_copy[i].prefix;
        if (depth_copy[i].copy) list[n++] = depth_copy[i].copy;
    }
    vkEndCommandBuffer(cmd);
    list[n++] = cmd;
    memset(depth_copy, 0, sizeof depth_copy);
    depth_copy_count = 0;
    return n;
}

static void submit(VkSemaphore wait, VkSemaphore signal)
{
    ring_settle();
    dl_in_submit = 1;
    end_pass();
    dl_in_submit = 0;
    if (!vkd.on) present_drain();   /* the command worker takes vkd_queue_lock instead */
    if (!done_tried) done_marker_init();
    if (done_buf) {
        /* after every command of the submission: its serial (f->serial below) */
        VkMemoryBarrier before = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &before, 0, NULL, 0, NULL);
        vkCmdFillBuffer(cmd, done_buf, 0, 4, (uint32_t)submit_serial);
        VkMemoryBarrier after = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &after, 0, NULL, 0, NULL);
    }
    vk_frame *f = &frames[frame_index];
    VkCommandBuffer list[SUBMIT_BUFFERS];
    uint32_t n = finish_commands(list);
    VkFence fence = frame_fence(f);
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, wait ? 1u : 0u, wait ? &wait : NULL, &stage, n, list,
                        signal ? 1u : 0u, signal ? &signal : NULL };
    uint64_t submit_start = r10_now_ns();
    VkResult r = vkQueueSubmit(queue, 1, &si, fence);
    if (r10_dev) { ++r10_dev->stats.submits; r10_dev->stats.submit_us += (uint32_t)((r10_now_ns() - submit_start) / 1000); }
    if (r != VK_SUCCESS) vk_failed(r, "vkQueueSubmit");
    lost_crumbs[lost_crumb_next++ % 32] = (lost_crumb){ submit_serial, r10_dev ? r10_dev->frame : 0, submit_start,
        r10_dev ? r10_dev->stats.draws : 0, r10_dev ? r10_dev->stats.passes : 0, signal == VK_NULL_HANDLE };
    if (dl_diag()) {
        dl_submits[dl_submit_next++ % 4096] = (dl_submit){ submit_serial, r10_dev ? r10_dev->frame : 0,
            dl_segment_first, dl_segment_last, dl_segment_draws };
        dl_segment_draws = dl_segment_first = dl_segment_last = 0;
    }
    f->fence_serials[f->fence_count] = submit_serial;
    ++f->fence_count;
    f->serial = submit_serial++;
    ++image_epoch;
    if (r10_dev) r10_dev->submitted = f->serial;
}

/* A submit in the middle of a frame (a query or a readback waits for it); the frame continues in a new
 * command buffer of the same frame slot. */
static void submit_partial(void)
{
    submit(VK_NULL_HANDLE, VK_NULL_HANDLE);
    begin_frame_commands();
    if (r10_dev) r10_dev->st.dirty = R10_DIRTY_ALL;
}

/* Pass boundaries use ordinary queued submissions and fences. Arena/pool reuse still waits. */
static void dl_boundary(void)
{
    if (dl_in_submit || !dl_split()) return;
    submit_partial();
    if (r10_env_int("BIOSHOCK_VK_DL_SYNC", 0, 0, 1)) wait_frame_fences(&frames[frame_index]);
    ring_prepare(0);
}

static void wait_serial(uint64_t serial)
{
    if (serial <= completed_serial) return;
    if (!lost_wait_what || !*lost_wait_what) lost_wait_what = "submission";
    lost_wait_serial = serial;
    lost_wait_ns = r10_now_ns();
    vk_frame *pending = NULL;
    for (int i = 0; i < FRAMES; ++i) {
        vk_frame *f = &frames[i];
        if (f->fence_count && f->serial >= serial && (!pending || f->serial < pending->serial)) pending = f;
    }
    if (!pending) vk_failed(VK_ERROR_UNKNOWN, "waiting for a submission without a fence");
    wait_frame_fences(pending);
}

/* Reserve before recording an operation. Queue order means waiting on this slot's final fence
 * also retires every older slot. No mapping, descriptor, or command buffer is reused early. */
static void ring_prepare(uint64_t bytes)
{
    vk_frame *f = &frames[frame_index];
    if (bytes > RING_CAPACITY) void_fatal("[r10] Vulkan: single upload exceeds 64 MiB arena");
    if ((!f->ring || bytes <= f->ring->size - f->ring->used) && f->cb_next < (dl_split() ? 480u : 14u + 3u * (uint32_t)f->depth_copy_tried)) return;
    submit(VK_NULL_HANDLE, VK_NULL_HANDLE);
    ++upload_waits;
    wait_frame(f);
    vkd_drain();
    dead_flush(f);
    if (draw_cache) vkd_reset_pool(device, f->pool);
    else vkResetCommandPool(device, f->pool, POOL_FLAGS);
    f->cb_next = 0;
    for (uint32_t i = 0; i < f->dpool_count; ++i) vkResetDescriptorPool(device, f->dpools[i], 0);
    f->dpool_next = 0;
    frame_reset_ring(f);
    begin_frame_commands();
    if (r10_dev) r10_dev->st.dirty = R10_DIRTY_ALL;
    upload_report();
}

static void next_frame(void)
{
    upload_report();
    if (ring_frame_bytes > ring_peak_bytes) ring_peak_bytes = ring_frame_bytes;
    ring_frame_bytes = 0;
    vkd_report();
    /* Only a buffer nothing was recorded in: work of other threads was submitted after Present, and submit() has ended its buffers. */
    if (heap_bits(1) && !work_recorded && !upload_used) vkEndCommandBuffer(cmd);
    frames[frame_index].recorded = vkd_position();
    frame_index = (frame_index + 1) % FRAMES;
    vk_frame *f = &frames[frame_index];
    wait_frame(f);
    vkd_wait(f->recorded);   /* also the empty command buffer begun after its last submit */
    if (f->timed == 2 && r10_dev) {
        uint64_t t[2];
        if (vkGetQueryPoolResults(device, gpu_timer_pool, 2 * frame_index, 2, sizeof t, t, sizeof t[0], VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && t[1] > t[0]) {
            r10_dev->stats.gpu_us += (uint32_t)((double)(t[1] - t[0]) * gpu_timer_ns_per_tick / 1000.0);
            ++r10_dev->stats.gpu_frames;
        }
    }
    f->timed = 0;
    harvest(frame_index);
    dead_flush(f);
    if (draw_cache) vkd_reset_pool(device, f->pool);
    else vkResetCommandPool(device, f->pool, POOL_FLAGS);
    f->cb_next = 0;
    f->depth_copy_tried = 0;
    if (draw_cache) { set_next_frame(); set_report(); }
    for (uint32_t i = 0; i < f->dpool_count; ++i) vkResetDescriptorPool(device, f->dpools[i], 0);
    f->dpool_next = 0;
    frame_reset_ring(f);
    begin_frame_commands();
    if (occlusion_pools[frame_index]) {
        /* Unused slots have remained reset since the pool's initial full reset. */
        uint32_t used = host_reset_queries || panvk_opt(PANVK_QUERY_BATCHES) || heap_bits(8) ? occlusion_used[frame_index] : QUERY_POOL_SIZE;
        if (used && host_reset_queries) host_reset_queries(device, occlusion_pools[frame_index], 0, used);
        else if (used) vkCmdResetQueryPool(cmd, occlusion_pools[frame_index], 0, used);
        occlusion_used[frame_index] = 0;
    }
}

/* ------------------------------------------------------------------ dummies */
static VkImage dummy_image[4];
static vk_alloc dummy_mem[4];
static VkImageView dummy_view[8];   /* by VkImageViewType */
static VkSampler dummy_sampler;
static VkBuffer dummy_ubo;
static vk_alloc dummy_ubo_mem;

static int create_dummies(void)
{
    /* 2D (also 2D array view), cube (6 layers), 3D */
    struct { VkImageType type; uint32_t layers; VkImageCreateFlags flags; } kinds[3] = {
        { VK_IMAGE_TYPE_2D, 1, 0 }, { VK_IMAGE_TYPE_2D, 6, VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT }, { VK_IMAGE_TYPE_3D, 1, 0 } };
    VkCommandBuffer c = uploads();
    for (int i = 0; i < 3; ++i) {
        VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, kinds[i].flags, kinds[i].type, VK_FORMAT_R8G8B8A8_UNORM,
                                 { 1, 1, 1 }, 1, kinds[i].layers, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL,
                                 VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL,
                                 VK_IMAGE_LAYOUT_UNDEFINED };
        if (vkCreateImage(device, &ci, NULL, &dummy_image[i]) != VK_SUCCESS) return 0;
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(device, dummy_image[i], &req);
        if (!mem_alloc(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, MK_OTHER, &dummy_mem[i])) return 0;
        vkBindImageMemory(device, dummy_image[i], dummy_mem[i].block->memory, dummy_mem[i].offset);
        vk_image tmp = { 0 };
        tmp.image = dummy_image[i]; tmp.aspect = VK_IMAGE_ASPECT_COLOR_BIT; tmp.layout = VK_IMAGE_LAYOUT_UNDEFINED;
        transition(c, &tmp, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkClearColorValue zero = { { 0, 0, 0, 0 } };
        VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, kinds[i].layers };
        vkCmdClearColorImage(c, dummy_image[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &range);
        transition(c, &tmp, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    VkImageViewType types[] = { VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_IMAGE_VIEW_TYPE_CUBE, VK_IMAGE_VIEW_TYPE_3D };
    int image_of[] = { 0, 0, 1, 2 };
    uint32_t layers_of[] = { 1, 1, 6, 1 };
    for (int i = 0; i < 4; ++i) {
        VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, dummy_image[image_of[i]], types[i],
                                     VK_FORMAT_R8G8B8A8_UNORM, { 0, 0, 0, 0 }, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers_of[i] } };
        if (vkCreateImageView(device, &vi, NULL, &dummy_view[types[i]]) != VK_SUCCESS) return 0;
    }
    VkSamplerCreateInfo si = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.maxLod = VK_LOD_CLAMP_NONE;
    vkCreateSampler(device, &si, NULL, &dummy_sampler);
    VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, 65536, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                              VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
    vkCreateBuffer(device, &bi, NULL, &dummy_ubo);
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(device, dummy_ubo, &req);
    if (!mem_alloc(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 1, MK_OTHER, &dummy_ubo_mem)) return 0;
    memset(dummy_ubo_mem.map, 0, 65536);
    vkBindBufferMemory(device, dummy_ubo, dummy_ubo_mem.block->memory, dummy_ubo_mem.offset);
    return 1;
}

/* ------------------------------------------------------------------ swap chain */
static VkSurfaceKHR surface;
static VkSwapchainKHR swapchain;
static VkPresentModeKHR swap_present_mode = VK_PRESENT_MODE_FIFO_KHR;
/* Render-done semaphores per swap chain image: the presentation engine holds one until that image is
 * acquired again, which a per-frame-slot semaphore cannot guarantee. */
static struct swap_image {
    VkImageView view;
    VkFramebuffer framebuffer;
    VkSemaphore done;
} *swap_images;
static uint32_t swap_count, swap_w, swap_h;
static VkFormat swap_format;
static VkSurfaceTransformFlagBitsKHR swap_transform;
static VkRenderPass present_pass;
extern void r10_gamma_curve(float out[24]);   /* r10_dxgi.c */
static VkPipeline present_pipeline;
/* HDR output (option BIOSHOCK_HDR_OUTPUT: 1 = HDR10 swap chain, 2 = QA, the normal picture with the bright parts marked).
 * The game tone-maps its floating point scene into the 8 bit back buffer and cuts everything above white. With the option on
 * tonemap.frag keeps the lost brightness in the back buffer's alpha, HUD draws fade it out (hdr_blend) and present_hdr.frag
 * uses it. Without HDR10 in the surface's format list the normal picture stays. */
static int hdr_wanted, hdr_refused;
static VkColorSpaceKHR swap_colorspace, present_colorspace;
static VkFormat present_format;
static uint64_t hdr_frame;       /* d->frame + 1 of the last tonemap draw that wrote its alpha */
static PFN_vkSetHdrMetadataEXT set_hdr_metadata;
static int hdr_live(void) { return hdr_wanted == 2 || (hdr_wanted && swap_colorspace == VK_COLOR_SPACE_HDR10_ST2084_EXT); }
static int create_present_pipeline(void);
static VkPipelineLayout present_layout;
static VkDescriptorSetLayout present_set_layout;
static VkSampler present_sampler;
static ANativeWindow *swap_window;
static uint32_t window_serial = 0xFFFFFFFFu;
static int swap_broken;
/* BIOSHOCK_WINDOW_BUFFER: 0 = the window's buffers have the size of the window, the present pass enlarges the game's picture;
 * 1 = if that picture is smaller than the window and has its shape, the buffers get its size (rotated as before), the present pass
 * copies pixel for pixel and the system enlarges: the display controller or, if it does not take the layer, the GPU outside the
 * game. Which one cannot be asked here. 2 = QA: 0 and 1 in turn, five seconds each. */
static uint32_t picture_w, picture_h;        /* the back buffer that is being presented */
static struct {
    uint32_t picture_w, picture_h; int asked, smaller;   /* of the swap chain in use */
    uint32_t presents;                                   /* with it */
    int refused, broken;                                 /* given up; small swap chains that were out of date at once */
    VkExtent2D window;                                   /* the size to go back to */
} window_buffer;

static int window_buffer_wanted(void)
{
    static int mode = -1;
    if (mode < 0) mode = r10_env_int("BIOSHOCK_WINDOW_BUFFER", 0, 0, 2);
    return mode && !window_buffer.refused && (mode == 1 || (r10_now_ns() / 5000000000ull & 1));
}
/* The swap chain in use was made for another picture size or the other setting. */
static int window_buffer_stale(void)
{
    int wanted = window_buffer_wanted();
    return wanted != window_buffer.asked || (wanted && (picture_w != window_buffer.picture_w || picture_h != window_buffer.picture_h));
}
static void window_buffer_refuse(const char *why)
{
    window_buffer.refused = 1;
    R10_LOG("Vulkan: window buffers of the picture's size given up: %s", why);
}
/* The size of the buffers for a window of w x h (both as the window lies); w x h itself where the picture does not fill it or is not smaller. */
static VkExtent2D window_buffer_extent(uint32_t w, uint32_t h, const VkSurfaceCapabilitiesKHR *caps)
{
    window_buffer.asked = window_buffer_wanted();
    window_buffer.picture_w = picture_w; window_buffer.picture_h = picture_h;
    window_buffer.smaller = 0;
    window_buffer.presents = 0;
    if (!window_buffer.asked || !picture_w || !picture_h || picture_w >= w || picture_h >= h) return (VkExtent2D){ w, h };
    int32_t x, y, fw, fh;
    r10_fit(picture_w, picture_h, w, h, &x, &y, &fw, &fh);   /* the rule of the present pass: bars, or the whole window */
    const VkExtent2D lo = caps->minImageExtent, hi = caps->maxImageExtent;
    uint32_t least = lo.width > lo.height ? lo.width : lo.height, most = hi.width < hi.height ? hi.width : hi.height;
    if (x || y || (uint32_t)fw != w || (uint32_t)fh != h || picture_w < least || picture_h < least || picture_w > most || picture_h > most)
        return (VkExtent2D){ w, h };
    window_buffer.smaller = 1;
    return (VkExtent2D){ picture_w, picture_h };
}

/* Present on its own thread: vkQueuePresentKHR of the Adreno 618's driver took 1.48 ms of the game thread every
 * frame, a CPU-bound game's time.  The game thread hands over the image and goes on; every other use of the
 * queue or the swap chain (submits, acquires, waits for idle, swap chain changes) first waits for that present
 * (Vulkan's external synchronisation), which has long finished by then.  BIOSHOCK_R10_DEBUG bit 65536 presents
 * on the game thread. */
static pthread_mutex_t present_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t present_cond = PTHREAD_COND_INITIALIZER;
static int present_pending, present_started, present_async = -1;
static uint32_t present_index;
static VkSemaphore present_wait;
static uint32_t present_worker_us;
static uint64_t present_position;   /* command worker: the submit that signals present_wait was executed */

static void *present_main(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&present_lock);
    for (;;) {
        while (!present_pending) pthread_cond_wait(&present_cond, &present_lock);
        uint32_t index = present_index;
        VkSemaphore wait = present_wait;
        uint64_t position = present_position;
        pthread_mutex_unlock(&present_lock);
        vkd_wait(position);
        VkPresentInfoKHR pi = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, NULL, 1, &wait, 1, &swapchain, &index, NULL };
        uint64_t start = r10_now_ns();
        if (vkd.on) pthread_mutex_lock(&vkd_queue_lock);
        VkResult r = vkQueuePresentKHR(queue, &pi);
        if (vkd.on) pthread_mutex_unlock(&vkd_queue_lock);
        if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) r10_note_present();
        vk_lost(r, "vkQueuePresentKHR");
        __atomic_add_fetch(&present_worker_us, (uint32_t)((r10_now_ns() - start) / 1000), __ATOMIC_RELAXED);
        pthread_mutex_lock(&present_lock);
        if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_ERROR_SURFACE_LOST_KHR) swap_broken = 1;
        else if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) R10_LOG("Vulkan: present %d", r);
        present_pending = 0;
        pthread_cond_broadcast(&present_cond);
    }
    return NULL;
}

/* Waits until no present is in flight (before the queue or the swap chain is used). */
static void present_drain(void)
{
    if (!present_started) return;
    pthread_mutex_lock(&present_lock);
    if (present_pending) {
        pthread_mutex_unlock(&present_lock);
        uint64_t start = r10_now_ns();
        void_machine_lend_begin();
        pthread_mutex_lock(&present_lock);
        while (present_pending) pthread_cond_wait(&present_cond, &present_lock);
        pthread_mutex_unlock(&present_lock);
        void_machine_lend_end();
        if (r10_dev) r10_dev->stats.wait_us += (uint32_t)((r10_now_ns() - start) / 1000);
        return;
    }
    pthread_mutex_unlock(&present_lock);
}

static uint64_t present_submitted;   /* the position after the frame's last submit (vk_present_inner) */

/* 1 when the present was handed to the worker; 0 to present here. */
static int present_handoff(uint32_t index, VkSemaphore wait)
{
    if (present_async < 0) {
        present_async = !(debug_flags() & 65536);
        R10_LOG("Vulkan: present on %s", present_async ? "its own thread" : "the game thread");
    }
    if (!present_async) return 0;
    if (!present_started) {
        pthread_t thread;
        void_native_worker_offload_begin();   /* the present worker runs on a big core beside the guest core */
        int failed = pthread_create(&thread, NULL, present_main, NULL);
        void_native_worker_affinity_end();
        if (failed) { present_async = 0; return 0; }
        pthread_detach(thread);
        present_started = 1;
    }
    pthread_mutex_lock(&present_lock);
    while (present_pending) pthread_cond_wait(&present_cond, &present_lock);
    present_index = index;
    present_wait = wait;
    present_position = present_submitted;
    present_pending = 1;
    pthread_cond_broadcast(&present_cond);
    pthread_mutex_unlock(&present_lock);
    return 1;
}

static void destroy_swapchain(void)
{
    present_drain();
    if (device) vkDeviceWaitIdle(device);
    for (uint32_t i = 0; swap_images && i < swap_count; ++i) {
        struct swap_image *im = &swap_images[i];
        if (im->framebuffer) vkDestroyFramebuffer(device, im->framebuffer, NULL);
        if (im->view) vkDestroyImageView(device, im->view, NULL);
        if (im->done) vkDestroySemaphore(device, im->done, NULL);
    }
    free(swap_images);
    swap_images = NULL;
    swap_count = 0;
    if (swapchain) vkDestroySwapchainKHR(device, swapchain, NULL);
    swapchain = VK_NULL_HANDLE;
}

static void destroy_surface(void)
{
    destroy_swapchain();
    if (surface) vkDestroySurfaceKHR(instance, surface, NULL);
    surface = VK_NULL_HANDLE;
    if (swap_window) ANativeWindow_release(swap_window);
    swap_window = NULL;
}

static VkPresentModeKHR select_present_mode(void)
{
    /* Mali's Android FIFO can block vkQueuePresentKHR even when the GPU is keeping up. */
    const char *override = getenv("BIOSHOCK_VK_PRESENT");
    if (override && !strcmp(override, "fifo")) return VK_PRESENT_MODE_FIFO_KHR;
    if ((override && !strcmp(override, "mailbox")) || gpu_props.vendorID == 0x13B5) {
        VkPresentModeKHR modes[16];
        uint32_t count = sizeof modes / sizeof *modes;
        VkResult result = vkGetPhysicalDeviceSurfacePresentModesKHR(gpu, surface, &count, modes);
        if (result == VK_SUCCESS || result == VK_INCOMPLETE)
            for (uint32_t i = 0; i < count; ++i)
                if (modes[i] == VK_PRESENT_MODE_MAILBOX_KHR) return modes[i];
    }
    return VK_PRESENT_MODE_FIFO_KHR;
}

static VkResult create_swapchain_images(VkSwapchainCreateInfoKHR *info)
{
    VkResult result = vkCreateSwapchainKHR(device, info, NULL, &swapchain);
    if (result != VK_SUCCESS) { swapchain = VK_NULL_HANDLE; return result; }
    result = vkGetSwapchainImagesKHR(device, swapchain, &swap_count, NULL);
    if (result != VK_SUCCESS || !swap_count) {
        destroy_swapchain();
        return result == VK_SUCCESS ? VK_ERROR_INITIALIZATION_FAILED : result;
    }
    VkImage *images = calloc(swap_count, sizeof *images);
    swap_images = calloc(swap_count, sizeof *swap_images);
    result = images && swap_images ? vkGetSwapchainImagesKHR(device, swapchain, &swap_count, images) : VK_ERROR_OUT_OF_HOST_MEMORY;
    swap_w = info->imageExtent.width;
    swap_h = info->imageExtent.height;
    for (uint32_t i = 0; result == VK_SUCCESS && i < swap_count; ++i) {
        struct swap_image *im = &swap_images[i];
        VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, images[i], VK_IMAGE_VIEW_TYPE_2D, swap_format,
                                     { 0, 0, 0, 0 }, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
        result = vkCreateImageView(device, &vi, NULL, &im->view);
        if (result != VK_SUCCESS) break;
        VkFramebufferCreateInfo fi = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, present_pass, 1, &im->view, swap_w, swap_h, 1 };
        result = vkCreateFramebuffer(device, &fi, NULL, &im->framebuffer);
        if (result != VK_SUCCESS) break;
        VkSemaphoreCreateInfo sci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
        result = vkCreateSemaphore(device, &sci, NULL, &im->done);
    }
    free(images);
    if (result != VK_SUCCESS) destroy_swapchain();
    return result;
}

static int create_swapchain(void)
{
    VkSurfaceCapabilitiesKHR caps;
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, surface, &caps) != VK_SUCCESS) return 0;
    uint32_t n = 0;
    VkSurfaceFormatKHR formats[256];   /* with VK_EXT_swapchain_colorspace a phone lists every format once per color space */
    vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &n, NULL);
    if (n > 256) n = 256;
    vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &n, formats);
    swap_format = VK_FORMAT_R8G8B8A8_UNORM;
    int found = 0;
    for (uint32_t i = 0; i < n; ++i) if (formats[i].format == VK_FORMAT_R8G8B8A8_UNORM) found = 1;
    if (!found && n) swap_format = formats[0].format;
    swap_colorspace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    if (hdr_wanted == 1 && !hdr_refused) {
        for (uint32_t i = 0; i < n; ++i)
            if (formats[i].colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT && formats[i].format == VK_FORMAT_A2B10G10R10_UNORM_PACK32) {
                swap_format = formats[i].format;
                swap_colorspace = formats[i].colorSpace;
            }
        static int listed;
        if (!listed++) for (uint32_t i = 0; i < n; ++i) if (formats[i].format != VK_FORMAT_R8G8B8A8_UNORM && formats[i].format != VK_FORMAT_R8G8B8A8_SRGB) R10_LOG("HDR output: surface format %d color space %d", (int)formats[i].format, (int)formats[i].colorSpace);
        R10_LOG("HDR output: %s", swap_colorspace == VK_COLOR_SPACE_HDR10_ST2084_EXT ? "HDR10 swap chain" : "not offered by this surface, normal picture");
    }
    if (swap_format != present_format || swap_colorspace != present_colorspace) {
        vkDeviceWaitIdle(device);
        if (!create_present_pipeline()) { R10_LOG("Vulkan: present pipeline for format %d failed", (int)swap_format); return 0; }
    }
    swap_transform = caps.currentTransform;
    VkExtent2D extent = caps.currentExtent;
    if (extent.width == 0xFFFFFFFFu) { extent.width = (uint32_t)ANativeWindow_getWidth(swap_window); extent.height = (uint32_t)ANativeWindow_getHeight(swap_window); }
    if (!extent.width || !extent.height) return 0;
    if (window_buffer.window.width) { extent = window_buffer.window; window_buffer.window.width = 0; }
    const VkExtent2D window_size = extent;
    int native_w = ANativeWindow_getWidth(swap_window), native_h = ANativeWindow_getHeight(swap_window);
    extent = window_buffer_extent(extent.width, extent.height, &caps);
    /* Pre-rotation: Android reports the extent in the window's orientation; a swap chain that takes
     * over a 90/270 degree rotation has the display's native orientation, and the present pass rotates. */
    if (swap_transform & (VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR)) {
        uint32_t w = extent.width;
        extent.width = extent.height;
        extent.height = w;
    }
    uint32_t images = caps.minImageCount < 3 ? 3 : caps.minImageCount;
    if (caps.maxImageCount && images > caps.maxImageCount) images = caps.maxImageCount;
    VkCompositeAlphaFlagBitsKHR alpha = (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR
                                      : (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR) ? VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR
                                      : VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
    VkSwapchainCreateInfoKHR ci = { VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, NULL, 0, surface, images, swap_format,
                                    swap_colorspace, extent, 1, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                                    VK_SHARING_MODE_EXCLUSIVE, 0, NULL, swap_transform, alpha, select_present_mode(), VK_TRUE,
                                    VK_NULL_HANDLE };
    VkResult r = create_swapchain_images(&ci);
    if (r != VK_SUCCESS && ci.presentMode == VK_PRESENT_MODE_MAILBOX_KHR) {
        R10_LOG("Vulkan: MAILBOX unavailable (%d), trying FIFO", r);
        ci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
        r = create_swapchain_images(&ci);
    }
    if (window_buffer.smaller) {
        /* The window must go on telling its own size: the game's modes, the HUD and the next swap chain are made from it. */
        VkSurfaceCapabilitiesKHR now;
        const char *why = NULL;
        if (r != VK_SUCCESS) why = "no swap chain of that size";
        else if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, surface, &now) == VK_SUCCESS &&
                 (now.currentExtent.width != caps.currentExtent.width || now.currentExtent.height != caps.currentExtent.height)) why = "the surface tells their size as its own";
        else if (ANativeWindow_getWidth(swap_window) != native_w || ANativeWindow_getHeight(swap_window) != native_h) why = "the window tells their size as its own";
        if (why) {
            window_buffer_refuse(why);
            window_buffer.window = window_size;   /* the surface may tell another one now */
            destroy_swapchain();
            return create_swapchain();
        }
    }
    if (r != VK_SUCCESS && swap_colorspace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
        R10_LOG("HDR output: the HDR10 swap chain failed (%d), normal picture", (int)r);
        hdr_refused = 1;
        return create_swapchain();
    }
    if (r != VK_SUCCESS) {
        const char *driver = getenv("BIOSHOCK_VULKAN_DRIVER");
        const char *linear = getenv("MESA_GRALLOC_LINEAR");
        char what[160];
        int explained = driver && !strcmp(driver, "panvk") && (int)r == -1000072003 &&
                        r10_panvk_external_handle_reason(what, sizeof what, linear);
        if (explained)
            R10_LOG("Vulkan: vkCreateSwapchainKHR %d, MESA_GRALLOC_LINEAR=%s", (int)r, linear ? linear : "unset");
        else R10_LOG("Vulkan: swap chain creation %d", r);
        /* This ICD latches MESA_GRALLOC_LINEAR on the first gralloc-usage call inside this failure. Do not retry. */
        vk_present_refused(r, explained ? what : "vkCreateSwapchainKHR");
        return 0;
    }
    swap_present_mode = ci.presentMode;
    if (swap_colorspace == VK_COLOR_SPACE_HDR10_ST2084_EXT && set_hdr_metadata) {
        float peak = (float)r10_env_int("BIOSHOCK_HDR_PEAK", 540, 100, 10000);
        VkHdrMetadataEXT meta = { VK_STRUCTURE_TYPE_HDR_METADATA_EXT, NULL, { 0.64f, 0.33f }, { 0.30f, 0.60f }, { 0.15f, 0.06f }, { 0.3127f, 0.3290f },
                                  peak, 0.01f, peak, peak * 0.5f };   /* the game's colours stay inside BT.709 */
        set_hdr_metadata(device, 1, &swapchain, &meta);
    }
    R10_LOG("Vulkan: swap chain %ux%u, %u images, transform %u, present mode %s", swap_w, swap_h, swap_count,
            (unsigned)swap_transform, ci.presentMode == VK_PRESENT_MODE_MAILBOX_KHR ? "MAILBOX" : "FIFO");
    if (window_buffer.asked) R10_LOG("Vulkan: window %ux%u, picture %ux%u: %s", window_size.width, window_size.height, picture_w, picture_h,
                                     window_buffer.smaller ? "the system enlarges" : "buffers of the window's size (the picture is not smaller, or has another shape)");
    return 1;
}

/* Follows the activity's window; 0 while there is none (the caller skips the present). */
static int follow_window(void)
{
    uint32_t serial = 0;
    void *current = void_android_window_current ? void_android_window_current(&serial, 0) : NULL;
    present_drain();
    if (serial == window_serial && swapchain && !swap_broken && !window_buffer_stale()) { ++window_buffer.presents; return 1; }
    if (serial != window_serial || !swap_broken || !window_buffer.smaller || window_buffer.presents > 3) window_buffer.broken = 0;
    else if (++window_buffer.broken == 3) window_buffer_refuse("three swap chains in a row were out of date at once");
    if (serial != window_serial || !current) {
        destroy_surface();
        window_serial = serial;
        if (void_android_window_ack) void_android_window_ack(serial);
        if (!current) {
            R10_LOG("Vulkan: surface gone, the game waits for the activity");
            void_blocking_begin_reason(MACHINE_PRESENT_WAIT);
            current = void_android_window_current(&serial, 1);
            void_blocking_end();
            window_serial = serial;
        }
        swap_window = ut3_dxvk_native_window ? (ANativeWindow *)ut3_dxvk_native_window() : NULL;
        if (!swap_window) return 0;
        VkAndroidSurfaceCreateInfoKHR si = { VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR, NULL, 0, swap_window };
        VkResult created = vkCreateAndroidSurfaceKHR(instance, &si, NULL, &surface);
        if (created != VK_SUCCESS) {
            R10_LOG("Vulkan: surface creation failed (%d)", created);
            surface = VK_NULL_HANDLE;
            if (void_android_window_ack) void_android_window_ack(serial);   /* the activity never waits for a failed start */
            vk_present_refused(created, "vkCreateAndroidSurfaceKHR");
            return 0;
        }
        VkBool32 ok = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(gpu, queue_family, surface, &ok);
        if (void_android_window_ack) void_android_window_ack(serial);
    } else destroy_swapchain();
    swap_broken = 0;
    return create_swapchain();
}

/* ------------------------------------------------------------------ init */
static int load_instance_funcs(void)
{
    int ok = 1;
#define LOAD_I(name) name = (PFN_##name)vkGetInstanceProcAddr_(instance, #name); if (!name && strcmp(#name, "vkGetPhysicalDeviceProperties2")) { R10_LOG("Vulkan: missing %s", #name); ok = 0; }
    VK_INSTANCE_FUNCS(LOAD_I)
#undef LOAD_I
    return ok;
}

static int load_device_funcs(void)
{
    int ok = 1;
#define LOAD_D(name) name = (PFN_##name)vkGetDeviceProcAddr(device, #name); if (!name) { R10_LOG("Vulkan: missing %s", #name); ok = 0; }
    VK_DEVICE_FUNCS(LOAD_D)
#undef LOAD_D
    if (ok) vkd_install(dl_diag() || dl_split() ? 0 : r10_env_int("BIOSHOCK_R10_VK_WORKER", 1, 0, 1024));
    draw_cache = r10_env_int("BIOSHOCK_R10_DRAW_CACHE", 1, 0, 2);
    if (ok) R10_LOG("Vulkan: draw cache %d", draw_cache);
    return ok;
}

static VkShaderModule module_from(const uint32_t *code, size_t bytes)
{
    VkShaderModuleCreateInfo ci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, bytes, code };
    VkShaderModule m = VK_NULL_HANDLE;
    vkCreateShaderModule(device, &ci, NULL, &m);
    return m;
}

static int create_present_pipeline(void)   /* again when a new surface brings another format; the caller waited for the device */
{
    if (present_pipeline) { vkDestroyPipeline(device, present_pipeline, NULL); present_pipeline = VK_NULL_HANDLE; }
    if (present_pass) { vkDestroyRenderPass(device, present_pass, NULL); present_pass = VK_NULL_HANDLE; }
    int first = !present_layout;
    VkAttachmentDescription a = { 0, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
                                  VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED,
                                  VK_IMAGE_LAYOUT_PRESENT_SRC_KHR };
    a.format = swap_format ? swap_format : VK_FORMAT_R8G8B8A8_UNORM;
    VkAttachmentReference ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sub = { 0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, NULL, 1, &ref, NULL, NULL, 0, NULL };
    VkSubpassDependency dep = { VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0 };
    VkRenderPassCreateInfo rp = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, NULL, 0, 1, &a, 1, &sub, 1, &dep };
    if (vkCreateRenderPass(device, &rp, NULL, &present_pass) != VK_SUCCESS) return 0;
    VkDescriptorSetLayoutBinding b = { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo sl = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 1, &b };
    if (first) vkCreateDescriptorSetLayout(device, &sl, NULL, &present_set_layout);
    /* vertex: transform (32 bytes); fragment: the display gamma curve (r10_dxgi.c), 128 bytes in all = the guaranteed limit */
    VkPushConstantRange pr[2] = { { VK_SHADER_STAGE_VERTEX_BIT, 0, 32 }, { VK_SHADER_STAGE_FRAGMENT_BIT, 32, 96 } };
    VkPipelineLayoutCreateInfo pl = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &present_set_layout, 2, pr };
    if (first) vkCreatePipelineLayout(device, &pl, NULL, &present_layout);
    int hdr = hdr_live();
    struct { float white, peak; int32_t marks; } hdr_values = { (float)r10_env_int("BIOSHOCK_HDR_WHITE", 203, 40, 1000),
        (float)r10_env_int("BIOSHOCK_HDR_PEAK", 540, 100, 10000), hdr_wanted == 2 };
    VkSpecializationMapEntry hdr_map[3] = { { 0, 0, 4 }, { 1, 4, 4 }, { 2, 8, 4 } };
    VkSpecializationInfo hdr_spec = { 3, hdr_map, sizeof hdr_values, &hdr_values };
    VkShaderModule vs = module_from(r10_present_vert, sizeof r10_present_vert),
                   fs = hdr ? module_from(r10_present_hdr_frag, sizeof r10_present_hdr_frag) : module_from(r10_present_frag, sizeof r10_present_frag);
    VkPipelineShaderStageCreateInfo stages[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", NULL },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", hdr ? &hdr_spec : NULL } };
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_FALSE };
    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL };
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE; rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState cba = { 0 };
    cba.colorWriteMask = 0xF;
    VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, VK_FALSE, VK_LOGIC_OP_COPY, 1, &cba };
    VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2, dyn };
    VkGraphicsPipelineCreateInfo pi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, NULL, 0, 2, stages, &vi, &ia, NULL, &vp, &rs, &ms, NULL, &cb, &ds,
                                        present_layout, present_pass, 0, VK_NULL_HANDLE, -1 };
    VkResult r = vkCreateGraphicsPipelines(device, pipeline_cache, 1, &pi, NULL, &present_pipeline);
    vkDestroyShaderModule(device, vs, NULL);
    vkDestroyShaderModule(device, fs, NULL);
    VkSamplerCreateInfo si = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (first) vkCreateSampler(device, &si, NULL, &present_sampler);
    present_format = a.format;
    present_colorspace = swap_colorspace;
    return r == VK_SUCCESS;
}

/* Shared disk/export range; the upper bound is exclusive. */
static int pipeline_cache_size_valid(size_t size)
{
    return size >= 32 && size < (size_t)64 * 1024 * 1024;
}

static void load_pipeline_cache(void)
{
    const char *dir = void_data_dir();
    const char *driver = getenv("BIOSHOCK_VULKAN_DRIVER");
    if (!r10_pipeline_cache_path(pipeline_cache_path, sizeof pipeline_cache_path, dir, driver,
                                 gpu_props.vendorID, gpu_props.deviceID, gpu_props.driverVersion,
                                 gpu_props.pipelineCacheUUID)) {
        pipeline_cache_path[0] = 0;
        R10_LOG("Vulkan: pipeline cache path does not fit");
    }
    void *data = NULL;
    size_t size = 0;
    FILE *f = pipeline_cache_path[0] ? fopen(pipeline_cache_path, "rb") : NULL;
    if (f) {
        long n = -1;
        if (fseek(f, 0, SEEK_END) == 0) n = ftell(f);
        if (fseek(f, 0, SEEK_SET) != 0) n = -1;
        if (n >= 0 && pipeline_cache_size_valid((size_t)n)) {
            data = malloc((size_t)n);
            if (data && fread(data, 1, (size_t)n, f) == (size_t)n) size = (size_t)n;
            else { free(data); data = NULL; }
        } else if (n < 0) {
            R10_LOG("Vulkan: pipeline cache load failed (seek/tell)");
        } else {
            R10_LOG("Vulkan: pipeline cache size out of range (%ld bytes, vendor %08X, device %08X)",
                    n, gpu_props.vendorID, gpu_props.deviceID);
        }
        fclose(f);
    }
    /* Reject a header whose version, vendor, device, or pipelineCacheUUID is not this GPU.
     * The file name already includes that identity, so a foreign cache is not overwritten. */
    if (data && !r10_pipeline_cache_header_matches(data, size, gpu_props.vendorID, gpu_props.deviceID,
                                                   gpu_props.pipelineCacheUUID)) {
        R10_LOG("Vulkan: pipeline cache rejected (header, %zu bytes, vendor %08X, device %08X)",
                size, gpu_props.vendorID, gpu_props.deviceID);
        free(data);
        data = NULL;
        size = 0;
    }
    VkPipelineCacheCreateInfo ci = { VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, NULL, 0, size, data };
    VkResult result = vkCreatePipelineCache(device, &ci, NULL, &pipeline_cache);
    if (result != VK_SUCCESS && size) {
        R10_LOG("Vulkan: pipeline cache create failed (%d); trying empty cache", (int)result);
        ci.initialDataSize = 0; ci.pInitialData = NULL;
        result = vkCreatePipelineCache(device, &ci, NULL, &pipeline_cache);
    }
    if (result != VK_SUCCESS) pipeline_cache = VK_NULL_HANDLE;
    R10_LOG("Vulkan: pipeline cache %s (%zu initial bytes supplied to successful call, result %d)", pipeline_cache_path,
            result == VK_SUCCESS ? ci.initialDataSize : (size_t)0, (int)result);
    free(data);
}

static void save_pipeline_cache(void);
extern void void_native_worker_affinity_begin(void);   /* threads.c */
extern void void_native_worker_affinity_end(void);
static uint32_t pipelines_since_save;   /* pipelines created since the cache was last written */
static int save_running;                /* a background save is writing the cache */

static void *save_worker(void *arg)
{
    (void)arg;
    uint64_t start = r10_now_ns();
    save_pipeline_cache();
    static unsigned logged;
    if (logged++ < 8) R10_LOG("Vulkan: pipeline cache background save attempt finished in %.1f ms", (r10_now_ns() - start) / 1e6);
    __atomic_store_n(&save_running, 0, __ATOMIC_RELEASE);
    return NULL;
}

/* The periodic save runs beside the game: vkGetPipelineCacheData is internally synchronized with the pipeline
 * creations of the game thread (no VK_PIPELINE_CACHE_CREATE_EXTERNALLY_SYNCHRONIZED_BIT), and the serialization
 * and file writes took 80-280 ms of the game thread every minute (POCO X3 NFC).  Only new pipelines start one. */
static void save_pipeline_cache_async(void)
{
    if (!pipeline_cache || !pipeline_cache_path[0] || !__atomic_load_n(&pipelines_since_save, __ATOMIC_RELAXED)) return;
    if (__atomic_exchange_n(&save_running, 1, __ATOMIC_ACQ_REL)) return;
    __atomic_exchange_n(&pipelines_since_save, 0, __ATOMIC_RELAXED);
    pthread_t t;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    void_native_worker_affinity_begin();   /* a native worker: Android's mask, not the guest's core */
    int error = pthread_create(&t, &attr, save_worker, NULL);
    void_native_worker_affinity_end();
    pthread_attr_destroy(&attr);
    if (error) { save_pipeline_cache(); __atomic_store_n(&save_running, 0, __ATOMIC_RELEASE); }
}

/* Shutdown: a background save finishes first (the device and the cache outlive it). */
static int save_pipeline_cache_wait(void)
{
    /* The detached saver uses the global device/cache. Never reset either while it runs. */
    while (__atomic_load_n(&save_running, __ATOMIC_ACQUIRE)) usleep(1000);
    return 1;
}

static void save_pipeline_cache(void)
{
    if (!pipeline_cache || !pipeline_cache_path[0]) return;
    size_t required = 0;
    VkResult result = vkGetPipelineCacheData(device, pipeline_cache, &required, NULL);
    if (result != VK_SUCCESS || !pipeline_cache_size_valid(required)) {
        R10_LOG("Vulkan: pipeline cache save skipped (query %d, %zu bytes)", (int)result, required);
        return;
    }
    const size_t capacity = required;
    void *data = malloc(capacity);
    if (!data) {
        R10_LOG("Vulkan: pipeline cache save skipped (allocation, %zu bytes)", capacity);
        return;
    }
    size_t written = capacity;
    result = vkGetPipelineCacheData(device, pipeline_cache, &written, data);
    if (result != VK_SUCCESS || written > capacity || !pipeline_cache_size_valid(written) ||
        !r10_pipeline_cache_header_matches(data, written, gpu_props.vendorID, gpu_props.deviceID,
                                           gpu_props.pipelineCacheUUID)) {
        R10_LOG("Vulkan: pipeline cache save skipped (export %d, %zu bytes, capacity %zu)",
                (int)result, written, capacity);
        free(data);
        return;
    }
    char tmp[1220];
    snprintf(tmp, sizeof tmp, "%s.tmp", pipeline_cache_path);
    FILE *f = fopen(tmp, "wb");
    if (f) {
        int complete = fwrite(data, 1, written, f) == written;
        int closed = fclose(f) == 0;
        if (complete && closed && rename(tmp, pipeline_cache_path) == 0) {
            R10_LOG("Vulkan: pipeline cache saved (%zu bytes)", written);
        } else {
            unlink(tmp);
            R10_LOG("Vulkan: pipeline cache save failed (write/close/rename)");
        }
    } else {
        R10_LOG("Vulkan: pipeline cache save failed (open)");
    }
    free(data);
}

/* Sampled and linearly filtered as it is.  Per format, not per feature: textureCompressionBC promises every one
 * of BC1-7, and a driver without BC6H/BC7 (PowerVR D-Series) still samples BC1-3, which its format queries
 * report - the specification's way to use single formats. */
static int texture_format_ok(VkFormat f)
{
    static VkFormat checked[32];
    static int result[32];
    static unsigned count;
    for (unsigned i = 0; i < count; ++i) if (checked[i] == f) return result[i];
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(gpu, f, &fp);
    int ok = port_vulkan_samples(fp);
    if (count < 32) { checked[count] = f; result[count] = ok; ++count; }
    return ok;
}

/* The driver's own threads (Mali's event handler, completion threads) are born inside the instance and device
 * creation on the calling guest thread, pinned to the guest machine's prime core: they inherited cpu 7 on the
 * Dimensity 8300 and queued behind the game thread (and it behind them).  They get the big cores beside it. */
static int vk_init_inner(r10_device *d);
static void warm_pipelines(void);
static int vk_init(r10_device *d)
{
    void_native_worker_offload_begin();
    int ok = vk_init_inner(d);
    void_native_worker_affinity_end();
    return ok;
}

static int vk_init_inner(r10_device *d)
{
    (void)d;
    char error[512] = "";
    vkGetInstanceProcAddr_ = r10_vk_loader(error, sizeof error, &panvk_options);
    if (!vkGetInstanceProcAddr_) { R10_LOG("Vulkan: %s", error); r10_start_error("%s", error); return 0; }
    vkCreateInstance_ = (PFN_vkCreateInstance)vkGetInstanceProcAddr_(NULL, "vkCreateInstance");
    PFN_vkEnumerateInstanceVersion instance_version = (PFN_vkEnumerateInstanceVersion)vkGetInstanceProcAddr_(NULL, "vkEnumerateInstanceVersion");
    uint32_t loader_api = VK_API_VERSION_1_0;
    if (instance_version) instance_version(&loader_api);
    const char *exts[] = { "VK_KHR_surface", "VK_KHR_android_surface", "VK_KHR_get_physical_device_properties2", "VK_EXT_swapchain_colorspace" };
    hdr_wanted = r10_env_int("BIOSHOCK_HDR_OUTPUT", 0, 0, 2);
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "BioShock", 1, "BioShock", 1,
                              loader_api >= VK_API_VERSION_1_1 ? VK_API_VERSION_1_1 : VK_API_VERSION_1_0 };
    VkInstanceCreateInfo ii = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, hdr_wanted == 1 ? 4u : 3u, exts };
    VkResult r = vkCreateInstance_ ? vkCreateInstance_(&ii, NULL, &instance) : VK_ERROR_INITIALIZATION_FAILED;
    if (r != VK_SUCCESS && hdr_wanted == 1) {
        R10_LOG("HDR output: no VK_EXT_swapchain_colorspace (%d), normal picture", (int)r);
        hdr_wanted = 0;
        ii.enabledExtensionCount = 3;
        r = vkCreateInstance_ ? vkCreateInstance_(&ii, NULL, &instance) : r;
    }
    if (r != VK_SUCCESS) { ii.enabledExtensionCount = 2; r = vkCreateInstance_ ? vkCreateInstance_(&ii, NULL, &instance) : r; }
    if (r != VK_SUCCESS) { R10_LOG("Vulkan: vkCreateInstance %d", r); r10_start_error("vkCreateInstance: %d", r); return 0; }
    if (!load_instance_funcs()) { r10_start_error("the Vulkan driver lacks instance functions (see bioshock.log)"); return 0; }
    gpu = port_vulkan_physical_device(instance, vkEnumeratePhysicalDevices, vkGetPhysicalDeviceProperties, &gpu_props);
    if (!gpu) { R10_LOG("Vulkan: no GPU"); r10_start_error("vkEnumeratePhysicalDevices: no GPU"); return 0; }
    if (!r10_vk_driver_active(vkGetInstanceProcAddr_, instance, gpu, &gpu_props, app.apiVersion)) {
        r10_start_error("the %s driver is not active (device %s)", getenv("BIOSHOCK_VULKAN_DRIVER") ? getenv("BIOSHOCK_VULKAN_DRIVER") : "system",
                        gpu_props.deviceName);
        return 0;
    }
    {
        const char *driver = getenv("BIOSHOCK_VULKAN_DRIVER");
        uint32_t qa_mask = 0;
        int qa = driver && !strcmp(driver, "panvk") && r10_panvk_parse_options(getenv("BIOSHOCK_PANVK_OPTS"), &qa_mask);
        uint32_t requested = qa ? qa_mask : panvk_options;
        uint32_t effective = r10_panvk_options_for_driver(driver, requested, qa, gpu_props.deviceID, gpu_props.deviceName);
        panvk_options = effective;
        if (driver && !strcmp(driver, "panvk")) {
            if (effective != requested)
                R10_LOG("Vulkan: PanVK opts filtered requested 0x%x effective 0x%x GPU id %08X (%s)",
                        requested, effective, gpu_props.deviceID, gpu_props.deviceName);
            if (setenv("R10_PANVK_DEFER_OCCLUSION", r10_panvk_defer_occlusion_value(effective), 1) != 0) {
                r10_start_error("cannot set R10_PANVK_DEFER_OCCLUSION");
                return 0;
            }
            /* Gralloc usage, which caches MESA_GRALLOC_LINEAR, runs later inside swapchain creation. */
            const char *linear = getenv("MESA_GRALLOC_LINEAR");
            if (r10_panvk_force_linear(driver, gpu_props.deviceName, linear)) {
                char previous_linear[16];
                snprintf(previous_linear, sizeof previous_linear, "%s", linear ? linear : "unset");
                if (setenv("MESA_GRALLOC_LINEAR", "1", 1) != 0) {
                    r10_start_error("cannot set MESA_GRALLOC_LINEAR");
                    return 0;
                }
                R10_LOG("Vulkan: PanVK %s forces linear window buffers (was %s)",
                        gpu_props.deviceName, previous_linear);
            }
        }
    }
    vkGetPhysicalDeviceFeatures(gpu, &gpu_features);
    vkGetPhysicalDeviceMemoryProperties(gpu, &mem_props);
    int core11 = app.apiVersion >= VK_API_VERSION_1_1 && gpu_props.apiVersion >= VK_API_VERSION_1_1;
    uint32_t timestamp_bits = 0;
    queue_family = port_vulkan_graphics_queue(gpu, vkGetPhysicalDeviceQueueFamilyProperties, &timestamp_bits);
    if (queue_family == UINT32_MAX) { R10_LOG("Vulkan: no graphics queue"); r10_start_error("no graphics queue"); return 0; }
    VkPhysicalDeviceFeatures enable = { 0 };
    /* Direct3D reads past the end of a bound constant or vertex buffer as zero, and the game binds
     * constant buffers smaller than its shaders declare: without robust access that is undefined (no
     * picture on Adreno's driver, a GPU fault on Turnip).  DXVK requires the feature for the same reason. */
    if (!gpu_features.robustBufferAccess) { R10_LOG("Vulkan: robustBufferAccess is required"); r10_start_error("robustBufferAccess is required"); return 0; }
    enable.robustBufferAccess = VK_TRUE;
    { const char *e = getenv("BIOSHOCK_R10_DEBUG"); if (e && (atoi(e) & 128)) enable.robustBufferAccess = VK_FALSE; }   /* measurements */
    enable.shaderClipDistance = gpu_features.shaderClipDistance;
    enable.samplerAnisotropy = gpu_features.samplerAnisotropy;
    enable.textureCompressionBC = gpu_features.textureCompressionBC;
    /* The converted texture pack (r10_pack.c) is ASTC 4x4 or ETC2; single formats are also checked as below. */
    enable.textureCompressionASTC_LDR = gpu_features.textureCompressionASTC_LDR;
    enable.textureCompressionETC2 = gpu_features.textureCompressionETC2;
    enable.depthClamp = gpu_features.depthClamp;
    enable.depthBiasClamp = gpu_features.depthBiasClamp;
    enable.independentBlend = gpu_features.independentBlend;
    enable.fillModeNonSolid = gpu_features.fillModeNonSolid;
    enable.fragmentStoresAndAtomics = gpu_features.fragmentStoresAndAtomics;
    float priority = 1.0f;
    VkDeviceQueueCreateInfo qi = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, queue_family, 1, &priority };
    if (debug_flags()) R10_LOG("Vulkan: debug flags %d", debug_flags());
    const char *audit_env = getenv("BIOSHOCK_R10_PIPE_AUDIT");
    pipe_reuse = r10_env_int("BIOSHOCK_R10_PIPE_REUSE", 1, 0, 1);
    pipe_async = r10_env_int("BIOSHOCK_R10_PIPE_ASYNC", 1, 0, 1);
    pipe_async_wait_us = r10_env_int("BIOSHOCK_R10_PIPE_ASYNC_WAIT_US", 4000, 0, 100000);
    moving_wait.limit = (uint64_t)r10_env_int("BIOSHOCK_R10_PIPE_ASYNC_MOVING_US", 64000, 0, 500000) * 1000u;
    partners_on = r10_env_int("BIOSHOCK_R10_PIPE_PARTNERS", 1, 0, 1);
    hold = (r10_hold){ .play = (uint64_t)r10_env_int("BIOSHOCK_R10_PIPE_HOLD_MS", 500, 0, 5000) * 1000000u,
                       .scene = (uint64_t)r10_env_int("BIOSHOCK_R10_PIPE_HOLD_SCENE_MS", 6000, 0, 30000) * 1000000u };
    pipe_canon = r10_env_int("BIOSHOCK_R10_PIPE_CANON", 1, 0, 1);
    native_r32f = r10_env_int("BIOSHOCK_R10_NATIVE_R32F", 1, 0, 1) && !(debug_flags() & 67108864);
    pipe_warmup = r10_env_int("BIOSHOCK_R10_PIPE_WARMUP", 1, 0, 1) &&
                  !(debug_flags() & (R10_DEBUG_RECORD_WARMUP | R10_DEBUG_NO_WARMUP));
    R10_LOG("Vulkan: native R32F %d, background pipeline warmup %d, retained-reuse option %d",
            native_r32f, pipe_warmup, pipe_reuse && pipe_warmup);
    pipe_audit = audit_env && !strcmp(audit_env, "1");
    pipe_feedback = 0;
    const char *dexts[10] = { "VK_KHR_swapchain" };
    uint32_t dext_count = 1;
    /* FP16 arithmetic (the FSR1 EASU filter in half precision, double rate on mobile GPUs). */
    VkPhysicalDeviceShaderFloat16Int8FeaturesKHR f16 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES_KHR };
    VkPhysicalDeviceHostQueryResetFeaturesEXT host_reset = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES_EXT };
    VkPhysicalDeviceFaultFeaturesEXT fault = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT };
    VkPhysicalDeviceRobustness2FeaturesEXT robust2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT };
    {
        uint32_t n = 0;
        vkEnumerateDeviceExtensionProperties(gpu, NULL, &n, NULL);
        VkExtensionProperties *ext = n ? (VkExtensionProperties *)calloc(n, sizeof *ext) : NULL;
        int has_hdr_metadata = 0;
        int has_f16 = 0, has_maintenance1 = 0, has_host_reset = 0, has_fault = 0, has_robust2 = 0;
        if (ext && vkEnumerateDeviceExtensionProperties(gpu, NULL, &n, ext) >= 0)
            for (uint32_t i = 0; i < n; ++i) {
                pipe_feedback |= pipe_audit && !strcmp(ext[i].extensionName, VK_EXT_PIPELINE_CREATION_FEEDBACK_EXTENSION_NAME);
                has_f16 |= !strcmp(ext[i].extensionName, VK_KHR_SHADER_FLOAT16_INT8_EXTENSION_NAME);
                has_maintenance1 |= !strcmp(ext[i].extensionName, VK_KHR_MAINTENANCE_1_EXTENSION_NAME);
                has_host_reset |= !strcmp(ext[i].extensionName, VK_EXT_HOST_QUERY_RESET_EXTENSION_NAME);
                astc_decode8 |= !strcmp(ext[i].extensionName, VK_EXT_ASTC_DECODE_MODE_EXTENSION_NAME) && r10_transcode_on();
                has_fault |= !strcmp(ext[i].extensionName, VK_EXT_DEVICE_FAULT_EXTENSION_NAME);
                has_hdr_metadata |= !strcmp(ext[i].extensionName, VK_EXT_HDR_METADATA_EXTENSION_NAME);
                has_robust2 |= !strcmp(ext[i].extensionName, VK_EXT_ROBUSTNESS_2_EXTENSION_NAME);
            }
        free(ext);
        if (astc_decode8) dexts[dext_count++] = VK_EXT_ASTC_DECODE_MODE_EXTENSION_NAME;
        if (pipe_feedback) dexts[dext_count++] = VK_EXT_PIPELINE_CREATION_FEEDBACK_EXTENSION_NAME;
        if (hdr_wanted == 1 && has_hdr_metadata) dexts[dext_count++] = VK_EXT_HDR_METADATA_EXTENSION_NAME;
        if (!core11) {
            if (!has_maintenance1) { R10_LOG("Vulkan: 1.0 requires VK_KHR_maintenance1"); r10_start_error("Vulkan 1.0 without VK_KHR_maintenance1"); return 0; }
            dexts[dext_count++] = VK_KHR_MAINTENANCE_1_EXTENSION_NAME;
        }
        PFN_vkGetPhysicalDeviceFeatures2 features2 = (PFN_vkGetPhysicalDeviceFeatures2)vkGetInstanceProcAddr_(instance, "vkGetPhysicalDeviceFeatures2");
        if (!features2) features2 = (PFN_vkGetPhysicalDeviceFeatures2)vkGetInstanceProcAddr_(instance, "vkGetPhysicalDeviceFeatures2KHR");
        if (core11 && has_fault && features2 && !r10_env_int("BIOSHOCK_VK_NO_DEVICE_FAULT", 0, 0, 1)) {
            VkPhysicalDeviceFeatures2 all = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &fault };
            features2(gpu, &all);
            int binary = r10_env_int("BIOSHOCK_VK_DL_VENDOR_BINARY", 0, 0, 1);
            R10_LOG("VK_DL device fault capabilities reporting=%u binary=%u requested_binary=%d", fault.deviceFault, fault.deviceFaultVendorBinary, binary);
            if (!binary) fault.deviceFaultVendorBinary = VK_FALSE;
            if (fault.deviceFault) dexts[dext_count++] = VK_EXT_DEVICE_FAULT_EXTENSION_NAME;
        }
        /* Probe stricter robustness for diagnostics, without changing device
         * features on untested Mali drivers. The Pixel stock ICD exposes neither. */
        if (gpu_props.vendorID == 0x13b5 && core11 && has_robust2 && features2) {
            VkPhysicalDeviceFeatures2 all = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &robust2 };
            features2(gpu, &all);
        }
        R10_LOG("Vulkan: robustBufferAccess enabled=%u; robustness2 supported buffer=%u image=%u; device fault extension=%d reporting=%u",
                enable.robustBufferAccess, robust2.robustBufferAccess2, robust2.robustImageAccess2,
                has_fault, fault.deviceFault);
        /* The instance requests 1.1, so use the EXT contract even on a 1.2+ physical device. */
        if (panvk_opt(PANVK_QUERY_AVAILABILITY) && core11 && has_host_reset && features2) {
            VkPhysicalDeviceFeatures2 all = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &host_reset };
            features2(gpu, &all);
            if (host_reset.hostQueryReset) dexts[dext_count++] = VK_EXT_HOST_QUERY_RESET_EXTENSION_NAME;
        }
        /* Requested for measurements only: Adreno 618's driver runs the fp16 EASU at half the speed of fp32. */
        if (core11 && has_f16 && features2 && gpu_features.shaderInt16 && (debug_flags() & 8192)) {
            VkPhysicalDeviceFeatures2 all = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f16 };
            features2(gpu, &all);
            if (f16.shaderFloat16) {
                f16.shaderInt8 = VK_FALSE;
                f16.pNext = NULL;
                enable.shaderInt16 = VK_TRUE;
                dexts[dext_count++] = "VK_KHR_shader_float16_int8";
                half_shaders = 1;
            }
        }
    }
    VkDeviceCreateInfo di = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, half_shaders ? &f16 : NULL, 0, 1, &qi, 0, NULL, dext_count, dexts, &enable };
    if (host_reset.hostQueryReset) {
        host_reset.pNext = half_shaders ? &f16 : NULL;
        di.pNext = &host_reset;
    }
    if (fault.deviceFault) { fault.pNext = (void *)di.pNext; di.pNext = &fault; }
    r = vkCreateDevice(gpu, &di, NULL, &device);
    if (r != VK_SUCCESS) { R10_LOG("Vulkan: vkCreateDevice %d", r); r10_start_error("vkCreateDevice: %d", r); return 0; }
    if (!load_device_funcs()) { r10_start_error("the Vulkan driver lacks device functions (see bioshock.log)"); return 0; }
    if (hdr_wanted == 1) set_hdr_metadata = (PFN_vkSetHdrMetadataEXT)vkGetDeviceProcAddr(device, "vkSetHdrMetadataEXT");
    if (fault.deviceFault) {
        device_fault_info = (PFN_vkGetDeviceFaultInfoEXT)vkGetDeviceProcAddr(device, "vkGetDeviceFaultInfoEXT");
        R10_LOG("VK_DL device fault reporting %s", device_fault_info ? "enabled" : "unavailable");
    }
    host_reset_queries = host_reset.hostQueryReset ? (PFN_vkResetQueryPoolEXT)vkGetDeviceProcAddr(device, "vkResetQueryPoolEXT") : NULL;
    if (panvk_opt(PANVK_QUERY_AVAILABILITY)) R10_LOG("Vulkan: PanVK per-query availability %s", host_reset_queries ? "enabled" : "unavailable");
    vkGetDeviceQueue(device, queue_family, 0, &queue);
    if (timestamp_bits && gpu_props.limits.timestampPeriod > 0.0f) {
        VkQueryPoolCreateInfo qi2 = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_TIMESTAMP, 2 * FRAMES, 0 };
        if (vkCreateQueryPool(device, &qi2, NULL, &gpu_timer_pool) != VK_SUCCESS) gpu_timer_pool = VK_NULL_HANDLE;
        gpu_timer_ns_per_tick = gpu_props.limits.timestampPeriod;
    }
    VkFormatProperties fp;
    /* BC per format (vk_samples): "BC" in the line below counts BC1-3 sampled as they are, whatever the
     * textureCompressionBC feature says (it promises all of BC1-7; PowerVR samples BC1-3 without it). */
    bc_ok = 1;
    static const VkFormat bc13[6] = { VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_FORMAT_BC1_RGBA_SRGB_BLOCK, VK_FORMAT_BC2_UNORM_BLOCK,
                                      VK_FORMAT_BC2_SRGB_BLOCK, VK_FORMAT_BC3_UNORM_BLOCK, VK_FORMAT_BC3_SRGB_BLOCK };
    for (int i = 0; i < 6; ++i) bc_ok &= texture_format_ok(bc13[i]);
    vkGetPhysicalDeviceFormatProperties(gpu, VK_FORMAT_BC3_SRGB_BLOCK, &fp);
    uint32_t bc_features = fp.optimalTilingFeatures;
    vkGetPhysicalDeviceFormatProperties(gpu, VK_FORMAT_D24_UNORM_S8_UINT, &fp);
    d24s8_ok = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0;
    r10_vulkan_backend.bc_supported = bc_ok;
    r10_vulkan_backend.pack_formats =
        (texture_format_ok(VK_FORMAT_ASTC_4x4_UNORM_BLOCK) && texture_format_ok(VK_FORMAT_ASTC_4x4_SRGB_BLOCK) ? R10_PACK_ASTC : 0) |
        (texture_format_ok(VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK) && texture_format_ok(VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK) ? R10_PACK_ETC2 : 0);
    R10_LOG("Vulkan: textureCompressionBC %u (BC3 sRGB features %08X), ASTC LDR %u, ETC2 %u; converted pack formats %d%s",
            gpu_features.textureCompressionBC, bc_features, gpu_features.textureCompressionASTC_LDR, gpu_features.textureCompressionETC2,
            r10_vulkan_backend.pack_formats, (debug_flags() & 131072) ? "; BC decoded on the CPU (BIOSHOCK_R10_DEBUG 131072)" : "");
    char version[96];
    snprintf(version, sizeof version, "Vulkan %u.%u.%u, driver %08X", VK_API_VERSION_MAJOR(gpu_props.apiVersion),
             VK_API_VERSION_MINOR(gpu_props.apiVersion), VK_API_VERSION_PATCH(gpu_props.apiVersion), gpu_props.driverVersion);
    R10_LOG("Vulkan: %s, %s; BC %d, D24S8 %d, robust %d, fp16 %d, clip distance %d, anisotropy %d, depth clamp %d, UBO alignment %llu",
            gpu_props.deviceName, version, bc_ok, d24s8_ok, enable.robustBufferAccess, half_shaders, gpu_features.shaderClipDistance, gpu_features.samplerAnisotropy,
            gpu_features.depthClamp, (unsigned long long)gpu_props.limits.minUniformBufferOffsetAlignment);
    if (void_android_gpu_strings) void_android_gpu_strings(gpu_props.deviceName, version);
    for (int i = 0; i < FRAMES; ++i) {
        VkCommandPoolCreateInfo pi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, queue_family };
        vkCreateCommandPool(device, &pi, NULL, &frames[i].pool);
        VkSemaphoreCreateInfo si = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
        vkCreateSemaphore(device, &si, NULL, &frames[i].acquire);
        vkCreateSemaphore(device, &si, NULL, &frames[i].done);
    }
    load_pipeline_cache();
    begin_frame_commands();
    if (!create_dummies()) { R10_LOG("Vulkan: dummy resources failed"); r10_start_error("Vulkan default resources could not be created"); return 0; }
    swap_format = VK_FORMAT_R8G8B8A8_UNORM;
    if (!create_present_pipeline()) { R10_LOG("Vulkan: present pipeline failed"); r10_start_error("the Vulkan present pipeline could not be created"); return 0; }
    if (pipe_audit && void_data_dir()) {
        char path[1200];
        snprintf(path, sizeof path, "%s/r10-pipe-audit.log", void_data_dir());
        audit_file = fopen(path, "wb");
        if (audit_file) setvbuf(audit_file, NULL, _IOFBF, 65536);
        R10_LOG("Vulkan: pipeline audit %s, creation feedback %s", audit_file ? path : "unavailable", pipe_feedback ? "enabled" : "unavailable");
    }
    warm_pipelines();
    return 1;
}

static void warm_stop(void);
static void async_stop(void);
static void pipe_shutdown(void);
static void vk_shutdown(r10_device *d)
{
    (void)d;
    warm_stop();
    async_stop();
    pipe_shutdown();
    if (save_pipeline_cache_wait()) save_pipeline_cache();
}

/* ------------------------------------------------------------------ resources */
static int vk_samples(const r10_format *f);

/* What the image stores: the format itself, the converted pack's blocks (r10_pack.c) or decoded RGBA8. */
static VkFormat store_format(const r10_resource *r, int *decoded, int *converted)
{
    const r10_format *f = r->fmt;
    *decoded = *converted = 0;
    if (f->kind == R10_FMT_BC && r->converted) {
        *converted = 1;
        if (!r->transcoded && r10_pack_family() == R10_PACK_ETC2) return f->srgb ? VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK : VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK;
        return f->srgb ? VK_FORMAT_ASTC_4x4_SRGB_BLOCK : VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
    }
    if (f->bc == 5 && f->kind == R10_FMT_BC && f->dxgi != 84 && r10_transcode_on() && !vk_samples(f)) { *decoded = 2; return VK_FORMAT_R8G8_UNORM; }
    if (f->kind == R10_FMT_BC && !vk_samples(f)) { *decoded = 1; return f->srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM; }
    if ((VkFormat)f->vk == VK_FORMAT_D24_UNORM_S8_UINT && !d24s8_ok) return VK_FORMAT_D32_SFLOAT_S8_UINT;
    return (VkFormat)f->vk;
}

/* Render target formats need COLOR_ATTACHMENT and BLEND (the game blends into its HDR target), which
 * Vulkan does not require for every format; one without them is stored in a wider format of the same
 * channels, which views, clears and draws then use as well. */
static VkFormat color_target_format(VkFormat f)
{
    static VkFormat checked[16], result[16];
    static unsigned count;
    for (unsigned i = 0; i < count; ++i) if (checked[i] == f) return result[i];
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(gpu, f, &fp);
    const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
                                      VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    VkFormat use = f;
    if (f == VK_FORMAT_B10G11R11_UFLOAT_PACK32 && (debug_flags() & 1024)) fp.optimalTilingFeatures = 0;   /* measurements */
    const VkFormatFeatureFlags drawn = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    if (f == VK_FORMAT_R32_SFLOAT && (fp.optimalTilingFeatures & need) != need && (fp.optimalTilingFeatures & drawn) == drawn &&
        native_r32f) {
        /* The shadow and depth maps are R32F and never blended; RGBA16F would halve their precision and
         * double their memory and bandwidth (Mali: no 32-bit float blending). Pipelines drawing into it
         * drop blending (pipeline_create: format_blends); BIOSHOCK_R10_DEBUG 67108864 restores the substitute. */
        R10_LOG("Vulkan: format %d kept as an unblended render target (features %08X)", (int)f, (unsigned)fp.optimalTilingFeatures);
    } else if ((fp.optimalTilingFeatures & need) != need) {
        switch (f) {
        case VK_FORMAT_B10G11R11_UFLOAT_PACK32: case VK_FORMAT_R16G16_SFLOAT: case VK_FORMAT_R16_SFLOAT:
        case VK_FORMAT_R32_SFLOAT: case VK_FORMAT_R32G32_SFLOAT: use = VK_FORMAT_R16G16B16A16_SFLOAT; break;
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32: case VK_FORMAT_R16G16B16A16_UNORM: use = VK_FORMAT_R16G16B16A16_SFLOAT; break;
        default: use = VK_FORMAT_R8G8B8A8_UNORM; break;
        }
        R10_LOG("Vulkan: format %d cannot be a blended render target (features %08X); stored as %d", (int)f,
                (unsigned)fp.optimalTilingFeatures, (int)use);
    }
    if (count < 16) { checked[count] = f; result[count] = use; ++count; }
    return use;
}

/* Whether a stored render target format supports blending (a kept R32F does not on Mali). */
static int format_blends(VkFormat f)
{
    /* Called concurrently by foreground and warm workers. The former static cache
     * raced on the count and both arrays without a publication barrier. */
    if (f == VK_FORMAT_UNDEFINED) return 1;
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(gpu, f, &fp);
    return (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT) != 0;
}

static VkFormat unorm_of(VkFormat f)
{
    switch (f) {
    case VK_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_B8G8R8A8_UNORM;
    case VK_FORMAT_BC1_RGBA_SRGB_BLOCK: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
    case VK_FORMAT_BC2_SRGB_BLOCK: return VK_FORMAT_BC2_UNORM_BLOCK;
    case VK_FORMAT_BC3_SRGB_BLOCK: return VK_FORMAT_BC3_UNORM_BLOCK;
    case VK_FORMAT_ASTC_4x4_SRGB_BLOCK: return VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
    case VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK: return VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK;
    default: return f;
    }
}

/* BC formats sampled as they are; sRGB ones need their UNORM twin too (the view of "HDR off"). */
static int vk_samples(const r10_format *f)
{
    if (f->kind != R10_FMT_BC) return 1;
    if (debug_flags() & 131072) return 0;   /* measurements: BC decoded on the CPU as before 2026-11-21 */
    VkFormat own = (VkFormat)f->vk, unorm = unorm_of(own);
    return texture_format_ok(own) && (unorm == own || texture_format_ok(unorm));
}

static VkCommandBuffer upload_image(VkCommandBuffer c, r10_resource *r, uint32_t sub, uint32_t x, uint32_t y, uint32_t z, uint32_t w, uint32_t h,
                         uint32_t depth, const void *data, uint32_t pitch, uint32_t slice);
static int image_create(r10_resource *r, vk_image *im);

static int create_buffer_home(r10_resource *r, vk_buffer *b)
{
    ++upload_homes;
    VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, r->desc.width,
        VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
    /* Buffer updates and copies into this home use its CPU mapping. On Bifrost v7
     * TRANSFER_DST tells PanVK it cannot inspect the indices at record time. */
    if (panvk_opt(PANVK_STATIC_INDICES) && (r->desc.bind & D3D10_BIND_INDEX_BUFFER)) bi.usage &= ~VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (vkCreateBuffer(device, &bi, NULL, &b->buffer) != VK_SUCCESS) return 0;
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(device, b->buffer, &req);
    if ((!mem_alloc(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 1, MK_BUFFER, &b->mem) &&
         !mem_alloc(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 1, MK_BUFFER, &b->mem)) ||
        vkBindBufferMemory(device, b->buffer, b->mem.block->memory, b->mem.offset) != VK_SUCCESS) {
        vkDestroyBuffer(device, b->buffer, NULL);
        mem_free(&b->mem);
        b->buffer = VK_NULL_HANDLE;
        return 0;
    }
    return 1;
}

static int vk_resource_create(r10_device *d, r10_resource *r, const uint32_t *init)
{
    (void)d;
    if (r->desc.dim == R10_DIM_BUFFER) {
        vk_buffer *b = (vk_buffer *)calloc(1, sizeof *b);
        if (!b) return 0;
        r->be = b;
        if (r->desc.usage == D3D10_USAGE_DYNAMIC && init && init[0]) {
            if (!r10_resource_shadow(d, r)) return 0;
            memcpy(GPTR(r->shadow), GPTR(init[0]), r->desc.width);
        }
        if (r->desc.bind & D3D10_BIND_CONSTANT_BUFFER) {
            if (r->desc.usage != D3D10_USAGE_DYNAMIC) {
                b->data = (uint8_t *)calloc(1, r->desc.width);
                if (!b->data) return 0;
                if (init && init[0]) memcpy(b->data, GPTR(init[0]), r->desc.width);
            }
            return 1;
        }
        if (r->desc.usage == D3D10_USAGE_STAGING || r->desc.usage == D3D10_USAGE_DYNAMIC) return 1;   /* homes appear at the first static upload */
        if (!create_buffer_home(r, b)) return 0;
        if (init && init[0]) memcpy(b->mem.map, GPTR(init[0]), r->desc.width);
        return 1;
    }
    vk_image *im = (vk_image *)calloc(1, sizeof *im);
    if (!im) return 0;
    r->be = im;
    if (r->desc.usage == D3D10_USAGE_STAGING) return 1;   /* staging textures live in their shadow */
    if (!image_create(r, im)) return 0;
    {   /* once per format: the BC ones are the list the launcher shows (port.json "textureFormats") */
        static uint32_t seen[4];   /* DXGI 0..127 */
        uint32_t f = r->desc.format;
        if (f < 128 && !(seen[f >> 5] >> (f & 31) & 1u)) {
            seen[f >> 5] |= UINT32_C(1) << (f & 31);
            R10_LOG("[tex-format] %s first %ux%u mips=%u bind=%x", r->fmt->name, r->desc.width, r->desc.height, im->mips, r->desc.bind);
        }
    }
    if (r->fmt->kind == R10_FMT_BC && r->desc.width >= 1024 && im->mips > 1) {
        /* Playtest B diagnostic: the red map paper (BC3 2048x1024) samples mips 1+. */
        static unsigned bc_logs;
        if (bc_logs++ < 24) {
            uint32_t given = 0;
            if (init) for (uint32_t s = 0; s < r->subresources; ++s) if (init[3 * s]) ++given;
            R10_LOG("[vk-bc] create %s %ux%u mips %u subresources %u init %u",
                    r->fmt->name, r->desc.width, r->desc.height, im->mips, r->subresources, given);
        }
    }
    if (init) {
        VkCommandBuffer c = uploads();
        for (uint32_t s = 0; s < r->subresources; ++s) {
            const uint32_t *sd = init + 3 * s;
            if (!sd[0]) continue;
            uint32_t w, h, dd;
            r10_subresource_size(r, s, &w, &h, &dd);
            c = upload_image(c, r, s, 0, 0, 0, w, h, dd, GPTR(sd[0]), sd[1], sd[2]);
        }
        transition(c, im, read_layout(im));
    }
    return 1;
}

/* The image of a texture for its current storage (vk_resource_create, vk_resource_store). */
static int image_create(r10_resource *r, vk_image *im)
{
    const r10_format *f = r->fmt;
    im->format = store_format(r, &im->decoded, &im->converted);
    if ((r->desc.bind & D3D10_BIND_RENDER_TARGET) && f->kind != R10_FMT_DEPTH && !im->decoded) {
        VkFormat use = color_target_format(im->format);
        im->substituted = use != im->format;
        im->format = use;
    }
    im->unorm_format = unorm_of(im->format);
    im->srgb = im->unorm_format != im->format;
    im->depth_kind = f->kind == R10_FMT_DEPTH;
    im->aspect = im->depth_kind ? (f->stencil ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT) : VK_IMAGE_ASPECT_COLOR_BIT;
    im->width = r->desc.width; im->height = r->desc.height; im->depth = r->desc.depth;
    im->mips = r->desc.mips; im->layers = r->desc.layers;
    im->cube = (r->desc.misc & D3D10_RESOURCE_MISC_TEXTURECUBE) != 0;
    VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if ((debug_flags() & 4096) && !(r->desc.bind & (D3D10_BIND_RENDER_TARGET | D3D10_BIND_DEPTH_STENCIL)))   /* measurements */
        usage &= ~(VkImageUsageFlags)VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (r->desc.bind & D3D10_BIND_RENDER_TARGET) usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (im->depth_kind) usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    VkImageCreateFlags flags = im->cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
    if (im->srgb && !(debug_flags() & 4096)) flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, flags,
                             r->desc.dim == R10_DIM_TEXTURE3D ? VK_IMAGE_TYPE_3D : r->desc.dim == R10_DIM_TEXTURE1D ? VK_IMAGE_TYPE_1D : VK_IMAGE_TYPE_2D,
                             im->format, { r->desc.width, r->desc.height, r->desc.depth }, r->desc.mips, r->desc.layers,
                             VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL, usage, VK_SHARING_MODE_EXCLUSIVE, 0, NULL,
                             VK_IMAGE_LAYOUT_UNDEFINED };
    if (r->desc.dim == R10_DIM_TEXTURE1D) { ci.imageType = VK_IMAGE_TYPE_2D; }
    VkResult res = vkCreateImage(device, &ci, NULL, &im->image);
    if (res != VK_SUCCESS) { R10_LOG("Vulkan: vkCreateImage %s %ux%u: %d", f->name, r->desc.width, r->desc.height, res); return 0; }
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(device, im->image, &req);
    int kind = im->converted ? MK_CONVERTED : im->decoded ? MK_DECODED : im->depth_kind ? MK_DEPTH
             : (r->desc.bind & D3D10_BIND_RENDER_TARGET) ? MK_TARGET : MK_TEXTURE;
    im->target = kind == MK_TARGET;
    /* The game makes every target of every effect at the start, whatever its settings use: on the Mali-G615 at
     * 2944x1840 19 targets took 174 MiB and 9 depth buffers 61 MiB, while a frame of the LowQuality preset drew
     * into three of them.  A large one gets its memory at its first use (attachment, copy, read, upload); a clear
     * alone stays a pending clear and needs none.  BIOSHOCK_R10_DEBUG 1048576 allocates them at once. */
    if ((kind == MK_TARGET || kind == MK_DEPTH) && req.size >= (2u << 20) && !r->is_backbuffer && !(debug_flags() & 1048576)) {
        im->lazy = 1;
        im->lazy_kind = kind;
        im->lazy_req = req;
        im->lazy_w = r->desc.width;
        im->lazy_h = r->desc.height;
        im->lazy_name = f->name;
        im->layout = VK_IMAGE_LAYOUT_UNDEFINED;
        ++lazy_waiting;
        lazy_waiting_bytes += req.size;
        return 1;
    }
    if (!mem_alloc(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, kind, &im->mem)) {
        vkDestroyImage(device, im->image, NULL);
        im->image = VK_NULL_HANDLE;
        return 0;
    }
    if ((kind == MK_TARGET || kind == MK_DEPTH) && req.size >= (1u << 20)) {
        static unsigned logged;
        if (logged++ < 48)
            R10_LOG("Vulkan: %s %ux%u %s (format %d, bind %02X): %.1f MiB; targets %.1f MiB (%u), depth %.1f MiB (%u)",
                    kind == MK_DEPTH ? "depth" : "target", r->desc.width, r->desc.height, f->name, (int)im->format, r->desc.bind,
                    (double)req.size / 1048576.0, (double)mk_bytes[MK_TARGET] / 1048576.0, mk_count[MK_TARGET],
                    (double)mk_bytes[MK_DEPTH] / 1048576.0, mk_count[MK_DEPTH]);
    }
    vkBindImageMemory(device, im->image, im->mem.block->memory, im->mem.offset);
    im->layout = VK_IMAGE_LAYOUT_UNDEFINED;
    return 1;
}

/* The memory of a lazy target, at its first use; views are made where they are bound (view_current). */
static int image_ready(vk_image *im)
{
    if (!im->lazy) return 1;
    if (!mem_alloc(im->lazy_req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, im->lazy_kind, &im->mem)) {
        R10_LOG("Vulkan: no memory for the %ux%u %s target at its first use", im->lazy_w, im->lazy_h, im->lazy_name);
        return 0;
    }
    vkBindImageMemory(device, im->image, im->mem.block->memory, im->mem.offset);
    im->lazy = 0;
    ++image_epoch;
    --lazy_waiting;
    lazy_waiting_bytes -= im->lazy_req.size;
    static unsigned logged;
    if (logged++ < 32)
        R10_LOG("Vulkan: %s %ux%u %s first used at frame %llu: %.1f MiB; %u large targets still without memory (%.1f MiB)",
                im->lazy_kind == MK_DEPTH ? "depth" : "target", im->lazy_w, im->lazy_h, im->lazy_name,
                (unsigned long long)(r10_dev ? r10_dev->frame : 0), (double)im->lazy_req.size / 1048576.0, lazy_waiting,
                (double)lazy_waiting_bytes / 1048576.0);
    return 1;
}

/* A converted texture leaves the pack (r10_pack.c): a new image for its storage, the old one is destroyed
 * when the frames recorded with it are done; views are rebuilt where they are bound (view_current). */
static int vk_resource_store(r10_device *d, r10_resource *r)
{
    (void)d;
    vk_image *im = img(r);
    if (!im || r->desc.dim == R10_DIM_BUFFER || r->desc.usage == D3D10_USAGE_STAGING) return 0;
    pending_flush_resource(r);
    if (im->image) dead_push(DEAD_IMAGE, (uint64_t)im->image, &im->mem);
    uint32_t generation = im->generation + 1;
    memset(im, 0, sizeof *im);
    im->generation = generation;
    ++image_epoch;
    return image_create(r, im);
}

static void vk_resource_destroy(r10_device *d, r10_resource *r)
{
    (void)d;
    pending_flush_resource(r);
    if (r->desc.dim == R10_DIM_BUFFER) {
        vk_buffer *b = buf(r);
        if (!b) return;
        if (b->buffer) dead_push(DEAD_BUFFER, (uint64_t)b->buffer, &b->mem);
        free(b->data);
        free(b);
    } else {
        vk_image *im = img(r);
        if (!im) return;
        if (im->lazy) { --lazy_waiting; lazy_waiting_bytes -= im->lazy_req.size; }
        if (im->image) dead_push(DEAD_IMAGE, (uint64_t)im->image, &im->mem);
        free(im);
    }
    r->be = NULL;
}

/* One subresource (or a box of it) from host memory through the frame ring into the image. */
static VkCommandBuffer upload_image(VkCommandBuffer c, r10_resource *r, uint32_t sub, uint32_t x, uint32_t y, uint32_t z, uint32_t w, uint32_t h,
                         uint32_t depth, const void *data, uint32_t pitch, uint32_t slice)
{
    vk_image *im = img(r);
    const r10_format *f = r->fmt;
    if (im->substituted) {
        static unsigned logged;
        if (logged++ < 4) R10_LOG("Vulkan: upload into a %s render target stored in another format is skipped", f->name);
        return c;
    }
    uint32_t mip = sub % r->desc.mips, layer = sub / r->desc.mips;
    uint32_t lw, lh, ld;
    r10_subresource_size(r, sub, &lw, &lh, &ld);
    uint32_t rows, row_bytes, texel_w = w, texel_h = h;
    if (im->converted) { rows = (h + 3) / 4; row_bytes = ((w + 3) / 4) * R10_PACK_BLOCK_BYTES; }   /* the pack's blocks */
    else if (f->block > 1 && !im->decoded) { rows = (h + 3) / 4; row_bytes = ((w + 3) / 4) * f->bytes; }
    else if (im->decoded) { rows = h; row_bytes = w * (im->decoded == 2 ? 2 : 4); }
    else { rows = h; row_bytes = w * f->bytes; }
    uint32_t bytes = rows * row_bytes * depth;
    int was_upload = c == upload_cmd;
    ring_prepare((uint64_t)(bytes ? bytes : 4) + 15);
    c = was_upload ? uploads() : cmd;
    vk_slice s;
    if (!ring_alloc(bytes ? bytes : 4, 16, &s)) return c;
    for (uint32_t k = 0; k < depth; ++k) {
        const uint8_t *src = (const uint8_t *)data + (size_t)k * slice;
        uint8_t *dst = s.map + (size_t)k * rows * row_bytes;
        if (im->decoded == 2) r10_bc5_to_rg8(src, w, h, pitch, dst, row_bytes);
        else if (im->decoded) r10_bc_decode(f->bc, f->dxgi == 81 || f->dxgi == 84, src, w, h, pitch, dst, row_bytes);
        else for (uint32_t row = 0; row < rows; ++row) memcpy(dst + (size_t)row * row_bytes, src + (size_t)row * pitch, row_bytes);
    }
    if (r10_dev) r10_dev->stats.uploads_kb += bytes >> 10;
    transition(c, im, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    if (x + texel_w > lw) texel_w = lw - x;
    if (y + texel_h > lh) texel_h = lh - y;
    VkBufferImageCopy region = { s.offset, 0, 0,
                                 { im->depth_kind ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, mip,
                                   r->desc.dim == R10_DIM_TEXTURE3D ? 0 : layer, 1 },
                                 { (int32_t)x, (int32_t)y, (int32_t)z }, { texel_w, texel_h, depth } };
    vkCmdCopyBufferToImage(c, s.buffer, im->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    return c;
}

/* BIOSHOCK_VK_DL_UPLOAD (diagnostics): every texture upload is submitted and waited for on its own, so the log names the one the
 * driver loses the device on. */
static void dl_upload(r10_resource *r, uint32_t sub, uint32_t w, uint32_t h, uint32_t depth, uint32_t pitch)
{
    static int on = -1;
    static uint32_t count;
    if (on < 0) on = dl_diag() ? r10_env_int("BIOSHOCK_VK_DL_UPLOAD", 0, 0, 1) : 0;
    if (!on) return;
    vk_image *im = img(r);
    R10_LOG("VK_DL upload %u: %s %ux%ux%u of %ux%u mip %u/%u layer %u/%u format %d decoded %d converted %d target %d pitch %u", ++count,
            r->fmt->name, w, h, depth, im->width, im->height, sub % r->desc.mips, im->mips, sub / r->desc.mips, im->layers, (int)im->format,
            im->decoded, im->converted, im->target, pitch);
    uint64_t serial = submit_serial;
    submit_partial();
    wait_serial(serial);
}

static void vk_resource_update(r10_device *d, r10_resource *r, uint32_t sub, uint32_t x, uint32_t y, uint32_t z, uint32_t w,
                               uint32_t h, uint32_t depth, const void *data, uint32_t row_pitch, uint32_t slice_pitch)
{
    (void)d;
    if (r->desc.dim == R10_DIM_BUFFER) {
        vk_buffer *b = buf(r);
        if (!b) return;
        upload_note_map(r, b);
        if (b->data) {
            if (draw_cache && b->data_version && !memcmp(b->data + x, data, w)) { ++set_stats.constants_same; return; }
            memcpy(b->data + x, data, w);
            ++b->data_version;
            return;
        }
        /* Dynamic maps already wrote the canonical guest shadow. Do not give NO_OVERWRITE
         * buffers a renamed full-width home: draws snapshot only the bytes they consume. */
        if (r->desc.usage == D3D10_USAGE_DYNAMIC) {
            /* UpdateSubresource/CopyResource need a shadow even before the first Map.
             * Unmap passes the shadow itself and needs no copy. */
            if (!r->shadow && !r10_resource_shadow(d, r)) vk_failed(VK_ERROR_OUT_OF_HOST_MEMORY, "dynamic buffer shadow");
            uint8_t *shadow = (uint8_t *)GPTR(r->shadow);
            if (data != shadow + x) memmove(shadow + x, data, w);
            ++b->update_serial;
            return;
        }
        /* A static home is written in place unless frames in flight still read it: then it is renamed
         * and gets the whole content (the game's mapped memory holds all of it; without a shadow, released
         * by r10_shadow_sweep, the old home does: it stays mapped until the dead list frees it). */
        int fresh = 0;
        const uint8_t *old = NULL;
        if (b->buffer && b->gpu_use > completed_serial) {
            ++upload_renames;
            upload_rename_bytes += r->desc.width;
            old = b->mem.map;
            dead_push(DEAD_BUFFER, (uint64_t)b->buffer, &b->mem);
            b->buffer = VK_NULL_HANDLE;
        }
        if (!b->buffer) { if (!create_buffer_home(r, b)) return; fresh = 1; }
        upload_copied += fresh ? r->desc.width : w;
        upload_report();
        if (fresh && r->shadow) memcpy(b->mem.map, GPTR(r->shadow), r->desc.width);
        else {
            if (fresh && old) memcpy(b->mem.map, old, r->desc.width);
            memcpy(b->mem.map + x, data, w);
        }
        return;
    }
    if (r->desc.usage == D3D10_USAGE_STAGING || !img(r) || !img(r)->image || !w) return;
    vk_image *im = img(r);
    pending_flush_resource(r);
    /* The game loads every texture with UpdateSubresource.  One that the commands being recorded do
     * not use yet is written by the upload command buffer (it runs first), so no pass is split. */
    if (im->gpu_use < submit_serial && im->layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
        im->layout != VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL) {
        VkCommandBuffer c = uploads();
        c = upload_image(c, r, sub, x, y, z, w, h, depth, data, row_pitch, slice_pitch);
        transition(c, im, read_layout(im));
        dl_upload(r, sub, w, h, depth, row_pitch);
        return;
    }
    end_pass();
    upload_image(cmd, r, sub, x, y, z, w, h, depth, data, row_pitch, slice_pitch);
    transition(cmd, im, read_layout(im));
    dl_upload(r, sub, w, h, depth, row_pitch);
}

/* r10_shadow_sweep: a static buffer's home is host-visible and coherent (create_buffer_home) and holds all the
 * game wrote (Unmap uploads the whole buffer, updates write it in place or into a renamed home with the rest);
 * out NULL only asks whether it can be read. */
static int vk_buffer_read(r10_device *d, r10_resource *r, void *out)
{
    (void)d;
    vk_buffer *b = buf(r);
    if (!b || b->data || !b->buffer || !b->mem.map) return 0;
    if (out) memcpy(out, b->mem.map, r->desc.width);
    return 1;
}

/* Staging textures: copies into them are recorded into a buffer, Map(READ) waits for it. */
typedef struct staging_read { r10_resource *dst; uint32_t sub; VkBuffer buffer; vk_alloc mem; uint64_t serial; uint32_t row_bytes, rows, offset; } staging_read;
static staging_read reads[16];

static int vk_resource_read(r10_device *d, r10_resource *r, uint32_t sub, void *out, uint32_t row_pitch, uint32_t slice_pitch)
{
    (void)d; (void)slice_pitch;
    for (int i = 0; i < 16; ++i) {
        staging_read *s = &reads[i];
        if (s->dst != r || s->sub != sub || !s->buffer) continue;
        if (s->serial >= submit_serial) submit_partial();
        wait_serial(s->serial);
        /* The copy's rectangle at its offset in the level (vk_copy_inner kept it inside). */
        for (uint32_t row = 0; row < s->rows; ++row)
            memcpy((uint8_t *)out + s->offset + (size_t)row * row_pitch, s->mem.map + (size_t)row * s->row_bytes,
                   s->row_bytes < row_pitch ? s->row_bytes : row_pitch);
        dead_push(DEAD_BUFFER, (uint64_t)s->buffer, &s->mem);
        s->buffer = VK_NULL_HANDLE;
        s->dst = NULL;
        return 1;
    }
    return 1;
}

static void vk_copy_inner(r10_device *d, r10_resource *dst, uint32_t dst_sub, uint32_t x, uint32_t y, uint32_t z, r10_resource *src,
                          uint32_t src_sub, const uint32_t *box, int timed);
static void vk_copy(r10_device *d, r10_resource *dst, uint32_t dst_sub, uint32_t x, uint32_t y, uint32_t z, r10_resource *src,
                    uint32_t src_sub, const uint32_t *box)
{
    int open = op_timer_begin(box ? "copy region" : "copy", box ? box[3] - box[0] : src->desc.width, box ? box[4] - box[1] : src->desc.height);
    if (d->tracing) {
        const r10_format *sf = r10_format_get(src->desc.format), *df = r10_format_get(dst->desc.format);
        R10_LOG("TRACE copy after draw %u: %s %ux%u sub %u -> %s %ux%u sub %u at %u,%u box %s (#%llu -> #%llu, guest %08X)", d->stats.draws,
                sf ? sf->name : "?", src->desc.width, src->desc.height, src_sub, df ? df->name : "?", dst->desc.width,
                dst->desc.height, dst_sub, x, y, box ? "yes" : "whole", (unsigned long long)src->obj.id,
                (unsigned long long)dst->obj.id, g_cur_func);
        /* Who asked for it: the guest's last indirect calls (target <- calling function), newest first. */
        char calls[400];
        size_t n = 0;
        uint32_t last = __atomic_load_n(&g_icall_trace_idx, __ATOMIC_RELAXED);
        for (uint32_t k = 1; k <= 8 && n + 40 < sizeof calls; ++k) {
            uint32_t at = (last - k) & (ICALL_TRACE_SIZE - 1u);
            n += (size_t)snprintf(calls + n, sizeof calls - n, " %08X<-%08X", g_icall_trace[at], g_icall_from[at]);
        }
        R10_LOG("TRACE   copy asked by the guest's last indirect calls:%s", n ? calls : " none");
    }
    vk_copy_inner(d, dst, dst_sub, x, y, z, src, src_sub, box, open);
    op_timer_end(open);
}

/* Modes 2 and 3: a depth no part of a scene has (0.5 is about twice as far as the near plane), over a copy in its reading layout. */
static void depth_copy_spoil(VkCommandBuffer c, const vk_image *im)
{
    VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                               read_layout(im), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, im->image,
                               { im->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS } };
    vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    VkClearDepthStencilValue wrong = { 0.5f, 0 };
    VkImageSubresourceRange all = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS };
    vkCmdClearDepthStencilImage(c, im->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &wrong, 1, &all);
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    b.newLayout = b.oldLayout; b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}

/* The game copies the scene depth four times per picture and overwrites the first copies before a shader reads them.
 * Such a copy is recorded at its own point into its own command buffer, so later draws may change the source. Everything
 * that uses an image goes through prepare_srv or transition, and both keep the copy. Only if the next whole copy into the same
 * image finds it unused, and in the same submission, its command buffer is left out. Nothing is known in advance or guessed. */
static VkCommandBuffer depth_copy_commands(r10_device *d, const vk_image *src, const vk_image *dst, int timed)
{
    int mode = depth_unread();
    vk_frame *f = &frames[frame_index];
    for (uint32_t i = 0; i < depth_copy_count; ++i) {
        if (depth_copy[i].dst != dst->image) continue;
        depth_copy[i].dst = VK_NULL_HANDLE;
        ++depth_unread_stats.left_out;
        depth_unread_stats.bound += depth_copy[i].bound != 0;
        if (depth_copy[i].reads) {
            if (depth_unread_stats.wrong++ < 16) R10_LOG("DEPTH UNREAD: WRONG, %u draws read a copy that would be left out (before draw %u)", depth_copy[i].reads, d->stats.draws);
        }
        depth_copy[i].copy = VK_NULL_HANDLE;
        if (mode == 2) {
            depth_copy_spoil(depth_copy[i].copy = new_cb(f), dst);
            vkEndCommandBuffer(depth_copy[i].copy);
        }
        if (depth_copy[i].timer) pass_info[depth_copy[i].timer - 1].op = "elided depth copy";
        if (d->tracing) R10_LOG("TRACE   earlier depth copy overwritten before use");
    }
    ++depth_unread_stats.copies;
    if (d->frame >= depth_unread_stats.next) {
        if (!depth_unread_stats.first) depth_unread_stats.first = d->frame;
        else R10_LOG("DEPTH UNREAD mode %d: %llu pictures, %u depth copies, %u tried, %u left out (%u of them bound to a slot the shader does not use); reads of a left-out copy %u (wanted 0)", mode,
                     (unsigned long long)(d->frame - depth_unread_stats.first), depth_unread_stats.copies, depth_unread_stats.tried, depth_unread_stats.left_out,
                     depth_unread_stats.bound, depth_unread_stats.wrong);
        depth_unread_stats.next = d->frame + (mode >= 2 ? 300 : 1200);
    }
    if (mode == 3 || f->depth_copy_tried >= DEPTH_COPIES || depth_copy_count >= DEPTH_COPIES || src->layout != VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL ||
        dst->layout != read_layout(dst))
        return cmd;
    ++f->depth_copy_tried;
    ++depth_unread_stats.tried;
    depth_copy[depth_copy_count].prefix = cmd;
    depth_copy[depth_copy_count].timer = timed ? pass_timer_count + 1 : 0;
    vkEndCommandBuffer(cmd);
    VkCommandBuffer own = depth_copy[depth_copy_count++].copy = new_cb(f);
    cmd = new_cb(f);
    bound_cmd = VK_NULL_HANDLE;
    return own;
}

static void vk_copy_inner(r10_device *d, r10_resource *dst, uint32_t dst_sub, uint32_t x, uint32_t y, uint32_t z, r10_resource *src,
                          uint32_t src_sub, const uint32_t *box, int timed)
{
    work_recorded = 1;
    if (dst->desc.dim == R10_DIM_BUFFER) {
        vk_buffer *bs = buf(src), *bd = buf(dst);
        uint32_t sx = box ? box[0] : 0, w = box ? box[3] - box[0] : src->desc.width;
        if (!bs || !bd || sx > src->desc.width || w > src->desc.width - sx || x > dst->desc.width || w > dst->desc.width - x) return;
        r10_shadow_settle(dst);
        const uint8_t *host = bs->data ? bs->data : r10_buffer_shadow(src);
        if (!host && !src->discards && bs->buffer && bs->mem.map) host = bs->mem.map;   /* a released shadow */
        int stream = d->stream_fix && (dst->desc.bind & (D3D10_BIND_VERTEX_BUFFER | D3D10_BIND_INDEX_BUFFER));
        if (stream && !host) host = src->host_copy;
        if (host) {
            if (dst->shadow) memcpy(GPTR(dst->shadow + x), host + sx, w);
            if (stream) {
                if (dst->host_copy) memcpy(dst->host_copy + x, host + sx, w);
                ++dst->version;
            }
            vk_resource_update(d, dst, 0, x, 0, 0, w, 1, 1, host + sx, w, w);
        }
        return;
    }
    pending_flush_resource(src);
    pending_flush_resource(dst);
    uint32_t w, h, dd;
    r10_subresource_size(src, src_sub, &w, &h, &dd);
    uint32_t sx = 0, sy = 0, sz = 0;
    if (box) { sx = box[0]; sy = box[1]; sz = box[2]; w = box[3] - box[0]; h = box[4] - box[1]; dd = box[5] - box[2]; }
    if (src->desc.usage == D3D10_USAGE_STAGING) {
        if (!src->shadow) return;
        const uint8_t *base = (const uint8_t *)GPTR(src->shadow + src->sub_offset[src_sub]);
        uint32_t pitch = src->sub_pitch[src_sub];
        vk_resource_update(d, dst, dst_sub, x, y, z, w, h, dd,
                           base + (size_t)(sy / src->fmt->block) * pitch + (size_t)(sx / src->fmt->block) * src->fmt->bytes,
                           pitch, src->sub_slice[src_sub]);
        return;
    }
    vk_image *is = img(src);
    if (!is || !is->image) return;
    end_pass();
    uint32_t smip = src_sub % src->desc.mips, slayer = src_sub / src->desc.mips;
    if (dst->desc.usage == D3D10_USAGE_STAGING) {
        /* GPU -> CPU: into a host buffer that Map(READ) copies to the shadow; never more than the staging level
         * holds at x,y (D3DX10LoadTextureFromTexture once copied a 2944x1840 back buffer into a 256x256 one). */
        if (is->decoded || is->converted || is->depth_kind) return;
        uint32_t lw, lh, ld;
        r10_subresource_size(dst, dst_sub, &lw, &lh, &ld);
        if (x >= lw || y >= lh || x % dst->fmt->block || y % dst->fmt->block) return;
        if (w > lw - x) w = lw - x;
        if (h > lh - y) h = lh - y;
        uint32_t row_bytes = r10_format_row_pitch(src->fmt, w), rows = r10_format_rows(src->fmt, h);
        uint32_t offset = (y / dst->fmt->block) * dst->sub_pitch[dst_sub] + (x / dst->fmt->block) * dst->fmt->bytes;
        staging_read *s = NULL;
        for (int i = 0; i < 16 && !s; ++i) if (!reads[i].buffer || (reads[i].dst == dst && reads[i].sub == dst_sub)) s = &reads[i];
        if (!s) s = &reads[0];
        if (s->buffer) { dead_push(DEAD_BUFFER, (uint64_t)s->buffer, &s->mem); s->buffer = VK_NULL_HANDLE; }
        VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, (VkDeviceSize)row_bytes * rows, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                  VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
        vkCreateBuffer(device, &bi, NULL, &s->buffer);
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(device, s->buffer, &req);
        if (!mem_alloc(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 1, MK_STAGING, &s->mem) &&
            !mem_alloc(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 1, MK_STAGING, &s->mem)) {
            vkDestroyBuffer(device, s->buffer, NULL); s->buffer = VK_NULL_HANDLE; return;
        }
        vkBindBufferMemory(device, s->buffer, s->mem.block->memory, s->mem.offset);
        transition(cmd, is, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy region = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, smip, slayer, 1 }, { (int32_t)sx, (int32_t)sy, (int32_t)sz }, { w, h, 1 } };
        vkCmdCopyImageToBuffer(cmd, is->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s->buffer, 1, &region);
        VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        s->dst = dst; s->sub = dst_sub; s->serial = submit_serial; s->row_bytes = row_bytes; s->rows = rows; s->offset = offset;
        is->gpu_use = submit_serial;
        return;
    }
    vk_image *id = img(dst);
    if (!id || !id->image) return;
    uint32_t dmip = dst_sub % dst->desc.mips, dlayer = dst_sub / dst->desc.mips;
    if (is == id) { R10_LOG("Vulkan: copy within one image skipped"); return; }
    VkImageAspectFlags aspect = is->aspect & id->aspect;
    /* R24_UNORM_X8_TYPELESS has no stencil anyone can read: the game copies its depth buffer into such a texture
     * up to three times a frame (2944x1840 on the Mali-G615), and the stencil plane need not follow. */
    if (dst->desc.format == 46 && (aspect & VK_IMAGE_ASPECT_DEPTH_BIT) && !(debug_flags() & 2097152)) aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
    VkCommandBuffer c = cmd;
    int depth_snapshot = depth_unread() && aspect == VK_IMAGE_ASPECT_DEPTH_BIT && !(debug_flags() & 33554432) &&
        src->desc.format == 45 && dst->desc.format == 46 && dst->desc.bind == D3D10_BIND_SHADER_RESOURCE &&
        src->desc.dim == R10_DIM_TEXTURE2D && dst->desc.dim == R10_DIM_TEXTURE2D &&
        src->subresources == 1 && dst->subresources == 1 && src->desc.samples == 1 && dst->desc.samples == 1 &&
        !box && !dst_sub && !src_sub && !x && !y && !z && w == id->width && h == id->height &&
        !is->lazy && !id->lazy && is->format == id->format;
    if (depth_snapshot) c = depth_copy_commands(d, is, id, timed);
    VkImageLayout src_layout = c == cmd ? read_layout(is) : is->layout;
    transition(c, is, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    transition(c, id, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    if (is->format == id->format || (!r10_copy_converts(src->fmt, dst->fmt) && is->decoded == id->decoded && src->fmt->bytes == dst->fmt->bytes && src->fmt->block == dst->fmt->block)) {
        VkImageCopy region = { { aspect, smip, src->desc.dim == R10_DIM_TEXTURE3D ? 0 : slayer, 1 }, { (int32_t)sx, (int32_t)sy, (int32_t)sz },
                               { aspect, dmip, dst->desc.dim == R10_DIM_TEXTURE3D ? 0 : dlayer, 1 }, { (int32_t)x, (int32_t)y, (int32_t)z }, { w, h, dd } };
        vkCmdCopyImage(c, is->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, id->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    } else {
        VkImageBlit blit = { { aspect, smip, slayer, 1 }, { { (int32_t)sx, (int32_t)sy, 0 }, { (int32_t)(sx + w), (int32_t)(sy + h), 1 } },
                             { aspect, dmip, dlayer, 1 }, { { (int32_t)x, (int32_t)y, 0 }, { (int32_t)(x + w), (int32_t)(y + h), 1 } } };
        vkCmdBlitImage(c, is->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, id->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
    }
    is->gpu_use = id->gpu_use = submit_serial;
    transition(c, is, src_layout);
    transition(c, id, read_layout(id));
    if (c != cmd) {
        vkEndCommandBuffer(c);
        depth_copy[depth_copy_count - 1].dst = id->image;
        if (depth_unread() == 2) depth_copy[depth_copy_count - 1].watched = id->image;
        ++image_epoch;
    } else if (depth_snapshot && depth_unread() == 3) depth_copy_spoil(cmd, id);
}

static void vk_resolve(r10_device *d, r10_resource *dst, uint32_t dst_sub, r10_resource *src, uint32_t src_sub)
{
    work_recorded = 1;
    vk_copy(d, dst, dst_sub, 0, 0, 0, src, src_sub, NULL);
}

static void vk_generate_mips_inner(r10_device *d, r10_view *v);
static void vk_generate_mips(r10_device *d, r10_view *v)
{
    int open = op_timer_begin("mips", v->res->desc.width, v->res->desc.height);
    vk_generate_mips_inner(d, v);
    op_timer_end(open);
}
static void vk_generate_mips_inner(r10_device *d, r10_view *v)
{
    work_recorded = 1;
    (void)d;
    vk_image *im = img(v->res);
    if (!im || !im->image || im->mips < 2) return;
    if (im->decoded || v->res->fmt->kind == R10_FMT_BC) {
        /* Playtest B diagnostic: a dropped GenerateMips leaves mips 1+ undefined. */
        static unsigned skipped;
        if (skipped++ < 32)
            R10_LOG("[vk-mips] GenerateMips skipped: %s %ux%u mips %u decoded %d",
                    v->res->fmt->name, v->res->desc.width, v->res->desc.height, im->mips, im->decoded ? 1 : 0);
        return;
    }
    if (im->lazy && !image_ready(im)) return;
    pending_flush_resource(v->res);
    end_pass();
    for (uint32_t m = 1; m < im->mips; ++m) {
        VkImageMemoryBarrier b[2] = {
            { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, layout_access(im->layout), VK_ACCESS_TRANSFER_READ_BIT, im->layout,
              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, im->image, { im->aspect, m - 1, 1, 0, im->layers } },
            { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, layout_access(im->layout), VK_ACCESS_TRANSFER_WRITE_BIT, im->layout,
              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, im->image, { im->aspect, m, 1, 0, im->layers } } };
        if (m > 1) b[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, b[0].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 2, b);
        int32_t sw = (int32_t)(im->width >> (m - 1)), sh = (int32_t)(im->height >> (m - 1)), dw = (int32_t)(im->width >> m), dh = (int32_t)(im->height >> m);
        VkImageBlit blit = { { im->aspect, m - 1, 0, im->layers }, { { 0, 0, 0 }, { sw ? sw : 1, sh ? sh : 1, 1 } },
                             { im->aspect, m, 0, im->layers }, { { 0, 0, 0 }, { dw ? dw : 1, dh ? dh : 1, 1 } } };
        vkCmdBlitImage(cmd, im->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, im->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
    }
    /* Levels are now SRC (0..n-2) and DST (n-1): one barrier brings all to the read layout. */
    VkImageMemoryBarrier all[2] = {
        { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
          read_layout(im), VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, im->image, { im->aspect, 0, im->mips - 1, 0, im->layers } },
        { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
          read_layout(im), VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, im->image, { im->aspect, im->mips - 1, 1, 0, im->layers } } };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 2, all);
    im->layout = read_layout(im);
    ++image_epoch;
    im->gpu_use = submit_serial;
}

/* ------------------------------------------------------------------ views */
static VkImageViewType srv_view_type(const r10_view *v, const vk_image *im)
{
    switch (v->dimension) {
    case D3D10_SRV_DIMENSION_TEXTURE1D: case D3D10_SRV_DIMENSION_TEXTURE2D: case D3D10_SRV_DIMENSION_TEXTURE2DMS: return VK_IMAGE_VIEW_TYPE_2D;
    case D3D10_SRV_DIMENSION_TEXTURE1DARRAY: case D3D10_SRV_DIMENSION_TEXTURE2DARRAY: case D3D10_SRV_DIMENSION_TEXTURE2DMSARRAY: return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    case D3D10_SRV_DIMENSION_TEXTURE3D: return VK_IMAGE_VIEW_TYPE_3D;
    case D3D10_SRV_DIMENSION_TEXTURECUBE: return VK_IMAGE_VIEW_TYPE_CUBE;
    default: (void)im; return VK_IMAGE_VIEW_TYPE_2D;
    }
}

static VkComponentMapping swizzle_of(const r10_format *f)
{
    VkComponentMapping m = { VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY };
    if (f->gl_r_to_a) { m.r = m.g = m.b = VK_COMPONENT_SWIZZLE_ZERO; m.a = VK_COMPONENT_SWIZZLE_R; }
    if (f->gl_alpha_one) m.a = VK_COMPONENT_SWIZZLE_ONE;
    return m;
}

static int view_build(r10_view *v, vk_view *bv, vk_image *im);

static int vk_view_create(r10_device *d, r10_view *v)
{
    (void)d;
    vk_image *im = img(v->res);
    vk_view *bv = (vk_view *)calloc(1, sizeof *bv);
    if (!bv) return 0;
    v->be = bv;
    if (!im || !im->image) return 1;   /* staging or buffer views have nothing to view */
    if (im->lazy) {
        bv->generation = im->generation;
        bv->lazy_view = 1;
        uint32_t mip = v->first_mip;
        bv->width = im->width >> mip ? im->width >> mip : 1;
        bv->height = im->height >> mip ? im->height >> mip : 1;
        bv->type = v->obj.kind == R10_KIND_SRV ? srv_view_type(v, im) : VK_IMAGE_VIEW_TYPE_2D;
        return 1;
    }
    return view_build(v, bv, im);
}

/* A view of a texture whose storage was recreated (vk_resource_store: it left the converted pack) is made
 * again for the new image where it is bound; the old image views go when their frames are done. */
static vk_view *view_current(r10_view *v)
{
    vk_view *bv = v ? (vk_view *)v->be : NULL;
    vk_image *im = v ? img(v->res) : NULL;
    if (!bv || !im) return bv;
    if (bv->generation == im->generation && !bv->lazy_view) return bv;
    if (im->lazy && !image_ready(im)) return bv;
    if (bv->generation != im->generation) {
        if (bv->view) { forget_framebuffers(bv->view); dead_push(DEAD_VIEW, (uint64_t)bv->view, NULL); }
        if (bv->view_unorm) dead_push(DEAD_VIEW, (uint64_t)bv->view_unorm, NULL);
        bv->view = bv->view_unorm = VK_NULL_HANDLE;
    }
    bv->generation = im->generation;
    bv->lazy_view = 0;
    if (im->image && !bv->view) view_build(v, bv, im);
    return bv;
}

static int view_build(r10_view *v, vk_view *bv, vk_image *im)
{
    bv->generation = im->generation;
    uint32_t mip = v->first_mip;
    bv->width = im->width >> mip ? im->width >> mip : 1;
    bv->height = im->height >> mip ? im->height >> mip : 1;
    VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, im->image, VK_IMAGE_VIEW_TYPE_2D, im->format,
                                 swizzle_of(v->fmt), { im->aspect, v->first_mip, v->mips, v->first_layer, v->layers } };
    if (v->obj.kind == R10_KIND_SRV) {
        bv->type = srv_view_type(v, im);
        vi.viewType = bv->type;
        if (im->depth_kind) vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        if (bv->type == VK_IMAGE_VIEW_TYPE_CUBE) vi.subresourceRange.layerCount = 6;
        if (bv->type == VK_IMAGE_VIEW_TYPE_3D) { vi.subresourceRange.baseArrayLayer = 0; vi.subresourceRange.layerCount = 1; }
        /* The view's own sRGB-ness: an sRGB view of an sRGB image decodes, a UNORM view does not. */
        if (im->srgb && !v->fmt->srgb && !(debug_flags() & 4096)) vi.format = im->unorm_format;
    } else {
        vi.components.r = vi.components.g = vi.components.b = vi.components.a = VK_COMPONENT_SWIZZLE_IDENTITY;
        vi.subresourceRange.levelCount = 1;
        vi.viewType = v->layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
        if (v->layers == 1) vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        if (v->res->desc.dim == R10_DIM_TEXTURE3D) { vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.subresourceRange.baseArrayLayer = 0; vi.subresourceRange.layerCount = 1; }
        bv->type = vi.viewType;
    }
    const VkImageViewASTCDecodeModeEXT decode = { VK_STRUCTURE_TYPE_IMAGE_VIEW_ASTC_DECODE_MODE_EXT, NULL, VK_FORMAT_R8G8B8A8_UNORM };
    if (astc_decode8 && vi.format == VK_FORMAT_ASTC_4x4_UNORM_BLOCK) vi.pNext = &decode;
    if (vkCreateImageView(device, &vi, NULL, &bv->view) != VK_SUCCESS) { R10_LOG("Vulkan: image view of %s failed", v->fmt->name); return 0; }
    if (v->obj.kind == R10_KIND_SRV && im->srgb && v->fmt->srgb && !(debug_flags() & 4096)) {
        vi.format = im->unorm_format;
        if (astc_decode8 && vi.format == VK_FORMAT_ASTC_4x4_UNORM_BLOCK) vi.pNext = &decode;
        vkCreateImageView(device, &vi, NULL, &bv->view_unorm);
    }
    return 1;
}

static void vk_view_destroy(r10_device *d, r10_view *v)
{
    (void)d;
    vk_view *bv = (vk_view *)v->be;
    if (!bv) return;
    /* The view owns a reference to the resource. If it owns the last one, no later use can observe its clear. */
    if (bv->pending_clear && !(img(v->res) && img(v->res)->lazy) &&
        !(panvk_opt(PANVK_ATTACHMENT_LOADS) && v->res->obj.com.refs == 1)) pending_clear_flush(v);
    pending_forget(v);
    if (left_clear == v) left_clear = NULL;
    if (left_pass == v) left_pass = NULL;
    if (is_attachment(v)) end_pass();
    if (bv->view) { forget_framebuffers(bv->view); dead_push(DEAD_VIEW, (uint64_t)bv->view, NULL); }
    if (bv->view_unorm) dead_push(DEAD_VIEW, (uint64_t)bv->view_unorm, NULL);
    free(bv);
    v->be = NULL;
}

/* ------------------------------------------------------------------ samplers */
static VkSamplerAddressMode vk_address(uint32_t a)
{
    switch (a) {
    case D3D10_TEXTURE_ADDRESS_MIRROR: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case D3D10_TEXTURE_ADDRESS_CLAMP: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    case D3D10_TEXTURE_ADDRESS_BORDER: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    case D3D10_TEXTURE_ADDRESS_MIRROR_ONCE: return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
    default: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    }
}
static VkCompareOp vk_compare(uint32_t f)
{
    static const VkCompareOp t[] = { VK_COMPARE_OP_ALWAYS, VK_COMPARE_OP_NEVER, VK_COMPARE_OP_LESS, VK_COMPARE_OP_EQUAL, VK_COMPARE_OP_LESS_OR_EQUAL,
                                     VK_COMPARE_OP_GREATER, VK_COMPARE_OP_NOT_EQUAL, VK_COMPARE_OP_GREATER_OR_EQUAL, VK_COMPARE_OP_ALWAYS };
    return f < 9 ? t[f] : VK_COMPARE_OP_ALWAYS;
}

static int vk_sampler_create(r10_device *d, r10_state_object *s)
{
    (void)d;
    const r10_sampler_desc *sd = &s->d.sampler;
    uint32_t max_anisotropy, f = r10_sampler_filter(sd, &max_anisotropy);
    int anisotropic = (f & 0x40) != 0;
    VkSamplerCreateInfo si = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    si.magFilter = (f & 0x04) || anisotropic ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    si.minFilter = (f & 0x10) || anisotropic ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    si.mipmapMode = (f & 0x01) || anisotropic ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = vk_address(sd->address_u);
    si.addressModeV = vk_address(sd->address_v);
    si.addressModeW = vk_address(sd->address_w);
    si.mipLodBias = r10_sampler_lod_bias(sd, f);
    si.anisotropyEnable = anisotropic && gpu_features.samplerAnisotropy;
    float a = (float)max_anisotropy;
    si.maxAnisotropy = a > gpu_props.limits.maxSamplerAnisotropy ? gpu_props.limits.maxSamplerAnisotropy : a;
    if (dl_diag()) {
        int cap = r10_env_int("BIOSHOCK_VK_DL_ANISO", 0, 0, 16);
        if (cap) {
            if (si.maxAnisotropy > (float)cap) si.maxAnisotropy = (float)cap;
            if (cap == 1) si.anisotropyEnable = VK_FALSE;
        }
    }
    si.compareEnable = (f & 0x80) != 0;
    si.compareOp = vk_compare(sd->comparison);
    si.minLod = sd->min_lod;
    si.maxLod = sd->max_lod > 1000.0f ? VK_LOD_CLAMP_NONE : sd->max_lod;
    si.borderColor = sd->border[3] == 0.0f ? VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK
                   : sd->border[0] == 0.0f ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK : VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
    vk_sampler *vs = (vk_sampler *)calloc(1, sizeof *vs);
    if (!vs) return 0;
    if (vkCreateSampler(device, &si, NULL, &vs->sampler) != VK_SUCCESS) { free(vs); return 0; }
    s->be = vs;
    return 1;
}

static void vk_sampler_destroy(r10_device *d, r10_state_object *s)
{
    (void)d;
    vk_sampler *vs = (vk_sampler *)s->be;
    if (vs) { dead_push(DEAD_SAMPLER, (uint64_t)vs->sampler, NULL); free(vs); }
    s->be = NULL;
}

/* ------------------------------------------------------------------ shaders and programs */
/* The shader module of a game shader, made at its first pipeline.  A level load creates every shader its
 * materials might use (4089 in the Arcadia save) and the driver keeps each module's SPIR-V on the host heap, while
 * a scene draws a few hundred: on the Mali-G615 the host heap went from 54 MiB at the menu to 111-123 MiB in play.
 * BIOSHOCK_R10_DEBUG 524288 makes every module when the game creates the shader (as before, for A/B). */
/* Registers of constant buffer 0 that a program of the library reads (r10_spirv_constants.h), 0: not known.  By program, not by shader object: a
 * pipeline kept from the warm-up serves objects whose own module is never made. */
static uint16_t cb0_registers[32768];
static uint16_t *cb0_registers_of(const r10_lib_shader *s)
{
    const ptrdiff_t i = r10_lib && s ? s - (const r10_lib_shader *)r10_lib_at(((const r10_lib_header *)r10_lib)->shaders) : -1;
    return i >= 0 && i < (ptrdiff_t)(sizeof cb0_registers / sizeof *cb0_registers) ? &cb0_registers[i] : NULL;
}

static VkShaderModule shader_module(r10_shader *s)
{
    vk_shader *vs = s ? (vk_shader *)s->be : NULL;
    if (!vs || vs->module || vs->module_failed) return vs ? vs->module : VK_NULL_HANDLE;
    uint32_t words = 0;
    uint32_t *code = r10_shaderlib_spirv(s->lib, !gpu_features.shaderClipDistance || (debug_flags() & 32), &words);
    if (code) {
        if ((debug_flags() & 64) && s->type == 0 && __builtin_popcount(s->lib->input_mask) >= 4)   /* scene shaders, not the copies */
            vs->module = module_from(r10_debug_frag, sizeof r10_debug_frag);
        else if (hdr_wanted && s->hash == R10_TONEMAP_PS) {
            vs->module = r10_shadow_detail(s->hash) ? module_from(r10_tonemap_hdr_frag, sizeof r10_tonemap_hdr_frag)
                                                    : module_from(r10_tonemap_hdr_plain_frag, sizeof r10_tonemap_hdr_plain_frag);
            R10_LOG("HDR output: tonemap keeps the light above white");
        }
        else if (r10_shadow_detail(s->hash)) { vs->module = module_from(r10_tonemap_frag, sizeof r10_tonemap_frag); R10_LOG("shadow detail: tonemap replaced"); }
        else {
            uint16_t *registers = s->hash == R10_TONEMAP_PS ? NULL : cb0_registers_of(s->lib);      /* that one has other programs too */
            if (registers && !__atomic_load_n(registers, __ATOMIC_RELAXED)) __atomic_store_n(registers, (uint16_t)(r10_spirv_constants(code, words) / 16u), __ATOMIC_RELAXED);
            vs->module = module_from(code, (size_t)words * 4);
        }
        free(code);
    }
    if (vs->module) __atomic_add_fetch(&shader_modules, 1, __ATOMIC_RELAXED);
    else {
        vs->module_failed = 1;
        R10_LOG("Vulkan: shader module %016llx could not be made", (unsigned long long)s->hash);
    }
    return vs->module;
}

static int vk_shader_create(r10_device *d, r10_shader *s)
{
    (void)d;
    if (s->type > 1) return 0;
    vk_shader *vs = (vk_shader *)calloc(1, sizeof *vs);
    if (!vs) return 0;
    s->be = vs;
    if (debug_flags() & 524288) { if (!shader_module(s)) { s->be = NULL; free(vs); return 0; } }
    if (s->lib->icb_size) {
        VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, s->lib->icb_size, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                                  VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
        VkResult r = vkCreateBuffer(device, &bi, NULL, &vs->icb);
        if (r != VK_SUCCESS) vk_failed(r, "vkCreateBuffer for shader constants");
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(device, vs->icb, &req);
        if (!mem_alloc(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 1, MK_OTHER, &vs->icb_mem))
            vk_failed(VK_ERROR_OUT_OF_DEVICE_MEMORY, "allocating Vulkan shader constants");
        memcpy(vs->icb_mem.map, r10_lib_at(s->lib->icb), s->lib->icb_size);
        r = vkBindBufferMemory(device, vs->icb, vs->icb_mem.block->memory, vs->icb_mem.offset);
        if (r != VK_SUCCESS) vk_failed(r, "vkBindBufferMemory for shader constants");
    }
    return 1;
}

/* A program is the pair of shaders: its descriptor set layout, pipeline layout and pipelines. */
typedef struct vk_binding { uint32_t binding, type, stage, slot, view_type; } vk_binding;
typedef struct audit_key audit_key;
static void audit_retire(audit_key *a);
typedef struct vk_pipeline { audit_key *audit; uint8_t key[320]; uint32_t shared, hash; VkPipeline pipeline; struct vk_pipeline *next; } vk_pipeline;
typedef struct vk_program {
    r10_shader *vs, *ps;
    VkDescriptorSetLayout set_layout;
    VkPipelineLayout layout;
    vk_binding bindings[96]; uint32_t binding_count;
    uint32_t dynamic_count;
    vk_pipeline *pipelines[64];
    vk_pipeline *last;           /* the pipeline of the program's previous draw */
    struct vk_program *next;
    /* the last descriptor set and what it held */
    VkDescriptorSet set; uint64_t set_frame; uint64_t set_hash;
    /* draw_cache: a number never used twice; the bindings vk_draw fills, uniform buffers first; the last set */
    uint64_t id;
    uint8_t order[96]; uint32_t ubo_count, order_count;
    vk_set_ref set_ref;
} vk_program;
#define PROGRAM_BUCKETS 4096
static vk_program *programs[PROGRAM_BUCKETS];

static void program_destroy(vk_program *p)
{
    for (int i = 0; i < 64; ++i)
        while (p->pipelines[i]) {
            vk_pipeline *e = p->pipelines[i];
            p->pipelines[i] = e->next;
            if (e->audit) audit_retire(e->audit);
            if (!e->shared && e->pipeline) dead_push(DEAD_PIPELINE, (uint64_t)e->pipeline, NULL);
            free(e);
        }
    /* Layouts may still be used by recorded commands: they are tiny, keep them. */
    free(p);
}

static void vk_shader_destroy(r10_device *d, r10_shader *s)
{
    (void)d;
    vk_shader *vs = (vk_shader *)s->be;
    for (unsigned b = 0; b < PROGRAM_BUCKETS; ++b)
        for (vk_program **p = &programs[b]; *p;) {
            if ((*p)->vs == s || (*p)->ps == s) { vk_program *e = *p; *p = e->next; program_destroy(e); }
            else p = &(*p)->next;
        }
    if (vs) {
        if (vs->module) { vkDestroyShaderModule(device, vs->module, NULL); __atomic_sub_fetch(&shader_modules, 1, __ATOMIC_RELAXED); }
        if (vs->icb) dead_push(DEAD_BUFFER, (uint64_t)vs->icb, &vs->icb_mem);
        free(vs);
    }
    s->be = NULL;
}

static void program_layout(vk_program *p)
{
    r10_shader *vs = p->vs, *ps = p->ps;
    VkDescriptorSetLayoutBinding lb[96];
    uint32_t n = 0;
    r10_shader *stages[2] = { vs, ps };
    uint32_t max_dynamic = gpu_props.limits.maxDescriptorSetUniformBuffersDynamic;
    for (int s = 0; s < 2; ++s) {
        if (!stages[s] || !stages[s]->lib) continue;
        const r10_lib_binding *b = (const r10_lib_binding *)r10_lib_at(stages[s]->lib->bindings);
        uint32_t stage_offset = stages[s]->type * 160u;
        for (uint32_t i = 0; i < stages[s]->lib->binding_count && n < 96; ++i) {
            uint32_t type = b[i].descriptor_type;
            if (type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && p->dynamic_count < max_dynamic) { type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; ++p->dynamic_count; }
            lb[n].binding = b[i].binding;
            lb[n].descriptorType = (VkDescriptorType)type;
            lb[n].descriptorCount = 1;
            lb[n].stageFlags = stages[s]->type == 1 ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT;
            lb[n].pImmutableSamplers = NULL;
            uint32_t local = b[i].binding - stage_offset;
            p->bindings[n].binding = b[i].binding;
            p->bindings[n].type = type;
            p->bindings[n].stage = stages[s]->type;
            p->bindings[n].slot = local < 16 ? local : local < 32 ? local - 16 : local - 32;
            p->bindings[n].view_type = b[i].view_type;
            ++n;
        }
    }
    p->binding_count = n;
    /* Dynamic offsets apply in increasing binding number, and vk_draw fills them in the order of
     * p->bindings: the vertex stage's buffers (160+) must not come first. */
    for (uint32_t i = 1; i < n; ++i)
        for (uint32_t j = i; j > 0 && p->bindings[j].binding < p->bindings[j - 1].binding; --j) {
            vk_binding t = p->bindings[j]; p->bindings[j] = p->bindings[j - 1]; p->bindings[j - 1] = t;
        }
    p->order_count = 0;
    for (int ubo = 1; ubo >= 0; --ubo) {
        for (uint32_t i = 0; i < n; ++i) {
            uint32_t type = p->bindings[i].type;
            int is_ubo = type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC || type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            if (is_ubo == ubo && (ubo || type == VK_DESCRIPTOR_TYPE_SAMPLER || type == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE))
                p->order[p->order_count++] = (uint8_t)i;
        }
        if (ubo) p->ubo_count = p->order_count;
    }
    VkDescriptorSetLayoutCreateInfo sl = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, n, lb };
    vkCreateDescriptorSetLayout(device, &sl, NULL, &p->set_layout);
    VkPipelineLayoutCreateInfo pl = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &p->set_layout, 0, NULL };
    vkCreatePipelineLayout(device, &pl, NULL, &p->layout);
}

static inline unsigned program_bucket(const r10_shader *vs, const r10_shader *ps) { return (unsigned)((((uintptr_t)vs >> 4) * 31u) ^ ((uintptr_t)ps >> 4)) % PROGRAM_BUCKETS; }
static vk_program *program_for(r10_shader *vs, r10_shader *ps)
{
    unsigned bucket = program_bucket(vs, ps);
    for (vk_program *p = programs[bucket]; p; p = p->next) if (p->vs == vs && p->ps == ps) return p;
    vk_program *p = (vk_program *)calloc(1, sizeof *p);
    if (!p) vk_failed(VK_ERROR_OUT_OF_HOST_MEMORY, "allocating Vulkan program metadata");
    static uint64_t program_ids;
    p->id = ++program_ids;
    p->vs = vs; p->ps = ps;
    program_layout(p);
    p->next = programs[bucket];
    programs[bucket] = p;
    return p;
}

/* ------------------------------------------------------------------ pipelines */
static const r10_blend_desc default_blend = { 0, { 0 }, D3D10_BLEND_ONE, D3D10_BLEND_ZERO, D3D10_BLEND_OP_ADD, D3D10_BLEND_ONE,
                                              D3D10_BLEND_ZERO, D3D10_BLEND_OP_ADD, { 15, 15, 15, 15, 15, 15, 15, 15 } };
static const r10_depth_desc default_depth = { 1, 1, D3D10_COMPARISON_LESS, 0, 0xFF, 0xFF, { 0, 0 },
                                              { 1, 1, 1, D3D10_COMPARISON_ALWAYS }, { 1, 1, 1, D3D10_COMPARISON_ALWAYS } };
static const r10_raster_desc default_raster = { D3D10_FILL_SOLID, D3D10_CULL_BACK, 0, 0, 0, 0, 1, 0, 0, 0 };

typedef struct pipe_key {
    uint64_t layout_id;
    uint32_t topology;
    uint32_t strides[R10_VB_SLOTS];
    r10_blend_desc blend;
    r10_depth_desc depth;
    r10_raster_desc raster;
    pass_key pass;
    uint32_t sample_mask;
} pipe_key;

typedef struct warm_pipeline {
    uint64_t vs, ps;
    pipe_key state;
    uint32_t element_count, stencil;
    r10_element elements[32];
} warm_pipeline;

/* Render-thread-owned fixed-record journal, bounded and repaired on open. */
#define LEARNED_MAX 8192u
typedef struct learned_header {
    char magic[8];
    uint32_t version, stride;
    uint64_t library;
} learned_header;
_Static_assert(sizeof(learned_header) == 24, "learned header layout");
static FILE *learned_file;
static uint32_t learned_records, learned_format_skips;

/* Reject structurally torn records, not device-dependent unsupported formats. */
static int learned_record_valid(const warm_pipeline *r)
{
    if (!r10_shaderlib_by_hash(r->vs, 1) || (r->ps && !r10_shaderlib_by_hash(r->ps, 0)) ||
        r->state.layout_id || r->element_count > 32 || r->stencil > 1 || r->state.pass.color_count > 8 ||
        r->state.pass.depth_load > VK_ATTACHMENT_LOAD_OP_DONT_CARE ||
        r->state.pass.stencil_load > VK_ATTACHMENT_LOAD_OP_DONT_CARE) return 0;
    for (uint32_t i = 0; i < r->state.pass.color_count; ++i)
        if (r->state.pass.color_load[i] > VK_ATTACHMENT_LOAD_OP_DONT_CARE ||
            r->state.pass.color[i] > VK_FORMAT_ASTC_12x12_SRGB_BLOCK) return 0;
    return 1;
}

static warm_pipeline *learned_open(uint32_t *count)
{
    *count = 0;
    uint64_t key = r10_shaderlib_key();
    if (!key || !void_data_dir()) return NULL;
    char path[1200];
    int n = snprintf(path, sizeof path, "%s/r10-learned.bin", void_data_dir());
    if (n < 0 || (size_t)n >= sizeof path) return NULL;
    learned_header expected = {"BS2VKLR", 2, sizeof(warm_pipeline), key};
    uint32_t records = 0;
    FILE *f = r10_journal_open(path, &expected, sizeof expected, sizeof(warm_pipeline), LEARNED_MAX, &records);
    if (!f) { R10_LOG("Vulkan: learned journal unavailable: %s", path); return NULL; }
    warm_pipeline *items = records ? malloc((size_t)records * sizeof *items) : NULL;
    if (records && (!items || fseek(f, sizeof expected, SEEK_SET) || fread(items, sizeof *items, records, f) != records)) {
        free(items); fclose(f); return NULL;
    }
    uint32_t valid = 0;
    while (valid < records && learned_record_valid(&items[valid])) ++valid;
    if (valid < records) {
        long end = (long)(sizeof expected + (size_t)valid * sizeof *items);
        if (fseek(f, end, SEEK_SET) || ftruncate(fileno(f), end)) { free(items); fclose(f); return NULL; }
        R10_LOG("Vulkan: discarded %u corrupt journal tail records", records - valid);
        records = valid;
    }
    if (fseek(f, 0, SEEK_END)) { free(items); fclose(f); return NULL; }
    *count = learned_records = records;
    learned_file = f;
    return items;
}

static void learned_append(const warm_pipeline *recipe)
{
    if (!learned_file || learned_records >= LEARNED_MAX) return;
    if (fwrite(recipe, sizeof *recipe, 1, learned_file) != 1) {
        fclose(learned_file);
        learned_file = NULL;
    } else ++learned_records;
}

static warm_pipeline live_recipe(r10_device *d, const vk_program *program, const pipe_key *key)
{
    warm_pipeline recipe = {0};
    recipe.vs = program->vs->hash;
    recipe.ps = program->ps ? program->ps->hash : 0;
    recipe.state = *key;
    recipe.state.layout_id = 0;
    recipe.stencil = cur.dsv && cur.dsv->fmt->stencil;
    if (d->st.layout) {
        recipe.element_count = d->st.layout->count;
        memcpy(recipe.elements, d->st.layout->el, recipe.element_count * sizeof recipe.elements[0]);
    }
    return recipe;
}

/* The one recipe for all states that draw the same. Its formats are this device's; the journal and the seed keep the game's state. */
static void canon_recipe(warm_pipeline *r)
{
    if (!pipe_canon) return;
    uint32_t no_alpha = 0;
    for (uint32_t i = 0; i < r->state.pass.color_count && i < 8; ++i)
        switch (r->state.pass.color[i]) {
        case VK_FORMAT_B10G11R11_UFLOAT_PACK32: case VK_FORMAT_R8_UNORM: case VK_FORMAT_R8G8_UNORM: case VK_FORMAT_R16_SFLOAT:
        case VK_FORMAT_R16G16_SFLOAT: case VK_FORMAT_R32_SFLOAT: case VK_FORMAT_R32G32_SFLOAT: no_alpha |= 1u << i; break;
        default: break;
        }
    r10_canon_blend(&r->state.blend, r->state.pass.color_count, no_alpha);
    r10_canon_depth(&r->state.depth, r->stencil != 0);
    r10_canon_raster(&r->state.raster);
    const r10_lib_shader *vs = r10_shaderlib_by_hash(r->vs, 1);
    if (vs) r10_canon_inputs(r->elements, &r->element_count, r->state.strides, vs->input_mask);
}

/* Serialize requested image formats, but only if the target's mapping reproduces
 * the exact live pipeline key. BC/converted and unusual resources are skipped. */
static int logical_recipe(warm_pipeline *recipe)
{
    pass_key *pass = &recipe->state.pass;
    for (uint32_t i = 0; i < pass->color_count; ++i) {
        if (!cur.rtv[i]) continue;
        const r10_format *fmt = cur.rtv[i]->res->fmt;
        if (!fmt || fmt->kind != R10_FMT_COLOR || !fmt->vk ||
            (uint32_t)color_target_format((VkFormat)fmt->vk) != pass->color[i]) return 0;
        pass->color[i] = fmt->vk;
    }
    if (cur.dsv) {
        const r10_format *fmt = cur.dsv->res->fmt;
        if (!fmt || fmt->kind != R10_FMT_DEPTH || !fmt->vk) return 0;
        VkFormat physical = (VkFormat)fmt->vk;
        if (physical == VK_FORMAT_D24_UNORM_S8_UINT && !d24s8_ok) physical = VK_FORMAT_D32_SFLOAT_S8_UINT;
        if ((uint32_t)physical != pass->depth) return 0;
        pass->depth = fmt->vk;
    }
    return 1;
}

static void trace_warm_pipeline(uint64_t frame, const warm_pipeline *recipe)
{
    if (!void_data_dir()) return;
    if (!recipe_file) {
        char path[1200];
        snprintf(path, sizeof path, "%s/r10-pipelines.raw", void_data_dir());
        recipe_file = fopen(path, "wb");
        if (recipe_file && fwrite("BS2VKR2\0", 8, 1, recipe_file) != 1) { fclose(recipe_file); recipe_file = NULL; }
    }
    if (!recipe_file) return;
    fwrite(&frame, sizeof frame, 1, recipe_file);
    fwrite(recipe, sizeof *recipe, 1, recipe_file);
    if (!pipe_audit) fflush(recipe_file);
}

#define AUDIT_BUCKETS 16384u
struct audit_key {
    warm_pipeline recipe;
    uint64_t hash;
    int seed, ready, seen, retired;
    audit_key *next;
};
static audit_key *audit_keys[AUDIT_BUCKETS];

static uint64_t recipe_hash(const warm_pipeline *recipe)
{
    const unsigned char *p = (const unsigned char *)recipe;
    uint64_t h = 0x9e3779b97f4a7c15ull;
    for (size_t i = 0; i < sizeof *recipe; i += 8) {
        uint64_t w; memcpy(&w, p + i, sizeof w);
        h = (h ^ w) * 0xff51afd7ed558ccdull;
        h ^= h >> 32;
    }
    return h;
}
static pthread_mutex_t audit_lock = PTHREAD_MUTEX_INITIALIZER;
typedef struct pipe_timing { int hit; uint64_t ns, driver_ns; } pipe_timing;

/* Workers only publish readiness. The draw thread owns the log and the foreground counters. */
static audit_key *audit_lookup(const warm_pipeline *recipe)
{
    uint64_t hash = recipe_hash(recipe);
    unsigned bucket = (unsigned)hash & (AUDIT_BUCKETS - 1);
    for (audit_key *a = audit_keys[bucket]; a; a = a->next)
        if (a->hash == hash && !memcmp(&a->recipe, recipe, sizeof *recipe)) return a;
    audit_key *a = calloc(1, sizeof *a);
    if (a) { a->hash = hash; a->recipe = *recipe; a->next = audit_keys[bucket]; audit_keys[bucket] = a; }
    return a;
}

/* Nearest prepared seed with this shader pair, by number of differing field groups.
 * Bits 0..8: topology, strides, blend, depth, raster, pass, sample mask, elements, stencil.
 * Bit 9: no such pair. Compare recipe bytes on lookup even when these groups agree. */
static unsigned audit_seed_diff(const warm_pipeline *r)
{
    unsigned best = 1u << 9, fewest = 10;
    /* Debug-only nearest-match search; normal lookups hash the full recipe. */
    for (unsigned bucket = 0; bucket < AUDIT_BUCKETS; ++bucket)
    for (audit_key *a = audit_keys[bucket]; a; a = a->next) {
        const warm_pipeline *s = &a->recipe;
        if (!a->seed || s->vs != r->vs || s->ps != r->ps) continue;
        unsigned mask = (r->state.topology != s->state.topology)
            | (!!memcmp(r->state.strides, s->state.strides, sizeof r->state.strides) << 1)
            | (!!memcmp(&r->state.blend, &s->state.blend, sizeof r->state.blend) << 2)
            | (!!memcmp(&r->state.depth, &s->state.depth, sizeof r->state.depth) << 3)
            | (!!memcmp(&r->state.raster, &s->state.raster, sizeof r->state.raster) << 4)
            | (!!memcmp(&r->state.pass, &s->state.pass, sizeof r->state.pass) << 5)
            | ((r->state.sample_mask != s->state.sample_mask) << 6)
            | ((r->element_count != s->element_count || memcmp(r->elements, s->elements, sizeof r->elements)) << 7)
            | ((r->stencil != s->stencil) << 8);
        unsigned n = __builtin_popcount(mask);
        if (n < fewest) { best = mask; fewest = n; }
    }
    return best;
}

static void audit_seed(const warm_pipeline *recipe, int ready)
{
    pthread_mutex_lock(&audit_lock);
    audit_key *a = audit_lookup(recipe);
    if (a) { a->seed = 1; a->ready |= ready; }
    pthread_mutex_unlock(&audit_lock);
}

/* Startup marks the prepared identities before workers or draws can observe them. */
static int recipe_remember(const warm_pipeline *recipe)
{
    pthread_mutex_lock(&audit_lock);
    audit_key *a = audit_lookup(recipe);
    int fresh = a && !a->seed;
    if (a) a->seed = 1;
    pthread_mutex_unlock(&audit_lock);
    return fresh;
}

static void audit_retire(audit_key *a) { ++a->retired; }

/* A device owns the warmed recipes and, up to RETAINED_LIVE, those first met during play. A slot's recipe is
 * immutable once its bucket head is published. A library record selects both SPIR-V and descriptor layout; clip/debug variants
 * and descriptor limits are fixed for this device. Always compare the entire prepared recipe. */
#define RETAINED_LIVE 4096u    /* slots kept free for pipelines first met during play (async_request) */
#define RETAINED_LIMIT 60000u  /* `next` is 16 bits */
typedef struct retained_pipeline {
    warm_pipeline recipe;
    const r10_lib_shader *vs, *ps;
    VkPipeline pipeline;
    VkPipelineLayout warm_layout;
    VkDescriptorSetLayout warm_set_layout;
    int state;                 /* on-demand compile: 0 idle, 1 queued, 2 finished, 3 failed (async.lock) */
    uint16_t next;
} retained_pipeline;
static retained_pipeline *retained;
static uint16_t retained_heads[256], retained_count;
static uint32_t retained_capacity;

static unsigned retained_bucket(const warm_pipeline *r)
{
    return (unsigned)((r->vs >> 32) ^ r->ps ^ r->state.topology) & 255;
}

static retained_pipeline *retained_find(const warm_pipeline *r, const r10_lib_shader *vs, const r10_lib_shader *ps)
{
    /* The render thread may add a slot meanwhile: a head is published after its slot is complete. */
    for (uint16_t i = __atomic_load_n(&retained_heads[retained_bucket(r)], __ATOMIC_ACQUIRE); i; i = retained[i - 1].next) {
        retained_pipeline *slot = &retained[i - 1];
        if (slot->vs == vs && slot->ps == ps && !memcmp(&slot->recipe, r, sizeof *r)) return slot;
    }
    return NULL;
}

/* One writer: the startup thread while it prepares the seed, afterwards the render thread (async_request). */
static retained_pipeline *retained_add(const warm_pipeline *r, const r10_lib_shader *vs, const r10_lib_shader *ps)
{
    if (!retained || retained_count >= retained_capacity) return NULL;
    unsigned bucket = retained_bucket(r);
    retained_pipeline *slot = &retained[retained_count];
    slot->recipe = *r;
    slot->vs = vs;
    slot->ps = ps;
    slot->next = retained_heads[bucket];
    uint16_t index = (uint16_t)(retained_count + 1);
    __atomic_store_n(&retained_count, index, __ATOMIC_RELEASE);
    __atomic_store_n(&retained_heads[bucket], index, __ATOMIC_RELEASE);
    return slot;
}

/* The first publisher wins. Neither contender has recorded a command with its new handle yet.
 * Keep a worker's layouts with its winning handle, including on devices without maintenance4.
 * Draw-thread layouts already live past program retirement. Shutdown joins the publishers. */
static VkPipeline retained_publish(retained_pipeline *slot, VkPipeline pipeline, vk_program *warm_owner)
{
    VkPipeline current = VK_NULL_HANDLE;
    if (__atomic_compare_exchange_n(&slot->pipeline, &current, pipeline, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        if (warm_owner) {
            slot->warm_layout = warm_owner->layout;
            slot->warm_set_layout = warm_owner->set_layout;
            warm_owner->layout = VK_NULL_HANDLE;
            warm_owner->set_layout = VK_NULL_HANDLE;
        }
        return pipeline;
    }
    vkDestroyPipeline(device, pipeline, NULL);
    return current;
}

static void pipe_shutdown(void)
{
    {
        for (unsigned b = 0; b < PROGRAM_BUCKETS; ++b)
            for (vk_program *p = programs[b]; p; p = p->next) {
                for (unsigned i = 0; i < 64; ++i)
                    for (vk_pipeline **it = &p->pipelines[i]; *it;) {
                        vk_pipeline *e = *it;
                        e->audit = NULL;
                        if (!e->shared) { it = &e->next; continue; }
                        if (p->last == e) p->last = NULL;
                        *it = e->next;
                        free(e);
                    }
            }
    }
    if (retained) {
        present_drain();
        vkDeviceWaitIdle(device);
        for (unsigned i = 0; i < retained_count; ++i) {
            retained_pipeline *slot = &retained[i];
            if (slot->pipeline) vkDestroyPipeline(device, slot->pipeline, NULL);
            if (slot->warm_layout) vkDestroyPipelineLayout(device, slot->warm_layout, NULL);
            if (slot->warm_set_layout) vkDestroyDescriptorSetLayout(device, slot->warm_set_layout, NULL);
        }
        free(retained);
        retained = NULL;
        retained_count = 0;
        retained_capacity = 0;
        memset(retained_heads, 0, sizeof retained_heads);
    }
    if (audit_file) { fclose(audit_file); audit_file = NULL; }
    if (recipe_file) { fclose(recipe_file); recipe_file = NULL; }
    if (learned_file) { fclose(learned_file); learned_file = NULL; }
    if (learned_format_skips) R10_LOG("Vulkan: skipped %u recipes with unsupported or ambiguous logical formats", learned_format_skips);
    learned_records = learned_format_skips = 0;
    for (unsigned i = 0; i < AUDIT_BUCKETS; ++i)
        while (audit_keys[i]) { audit_key *a = audit_keys[i]; audit_keys[i] = a->next; free(a); }
}

static VkBlendFactor vk_blend(uint32_t b, int alpha)
{
    switch (b) {
    case D3D10_BLEND_ZERO: return VK_BLEND_FACTOR_ZERO;
    case D3D10_BLEND_ONE: return VK_BLEND_FACTOR_ONE;
    case D3D10_BLEND_SRC_COLOR: return alpha ? VK_BLEND_FACTOR_SRC_ALPHA : VK_BLEND_FACTOR_SRC_COLOR;
    case D3D10_BLEND_INV_SRC_COLOR: return alpha ? VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA : VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case D3D10_BLEND_SRC_ALPHA: return VK_BLEND_FACTOR_SRC_ALPHA;
    case D3D10_BLEND_INV_SRC_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case D3D10_BLEND_DEST_ALPHA: return VK_BLEND_FACTOR_DST_ALPHA;
    case D3D10_BLEND_INV_DEST_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case D3D10_BLEND_DEST_COLOR: return alpha ? VK_BLEND_FACTOR_DST_ALPHA : VK_BLEND_FACTOR_DST_COLOR;
    case D3D10_BLEND_INV_DEST_COLOR: return alpha ? VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA : VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case D3D10_BLEND_SRC_ALPHA_SAT: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case D3D10_BLEND_BLEND_FACTOR: return alpha ? VK_BLEND_FACTOR_CONSTANT_ALPHA : VK_BLEND_FACTOR_CONSTANT_COLOR;
    case D3D10_BLEND_INV_BLEND_FACTOR: return alpha ? VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA : VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case D3D10_BLEND_SRC1_COLOR: return VK_BLEND_FACTOR_SRC1_COLOR;
    case D3D10_BLEND_INV_SRC1_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
    case D3D10_BLEND_SRC1_ALPHA: return VK_BLEND_FACTOR_SRC1_ALPHA;
    case D3D10_BLEND_INV_SRC1_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
    default: return VK_BLEND_FACTOR_ONE;
    }
}
static VkBlendOp vk_blend_op(uint32_t op)
{
    switch (op) {
    case D3D10_BLEND_OP_SUBTRACT: return VK_BLEND_OP_SUBTRACT;
    case D3D10_BLEND_OP_REV_SUBTRACT: return VK_BLEND_OP_REVERSE_SUBTRACT;
    case D3D10_BLEND_OP_MIN: return VK_BLEND_OP_MIN;
    case D3D10_BLEND_OP_MAX: return VK_BLEND_OP_MAX;
    default: return VK_BLEND_OP_ADD;
    }
}
static VkStencilOp vk_stencil_op(uint32_t op)
{
    static const VkStencilOp t[] = { VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_ZERO, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_INCREMENT_AND_CLAMP,
                                     VK_STENCIL_OP_DECREMENT_AND_CLAMP, VK_STENCIL_OP_INVERT, VK_STENCIL_OP_INCREMENT_AND_WRAP, VK_STENCIL_OP_DECREMENT_AND_WRAP };
    return op < 9 ? t[op] : VK_STENCIL_OP_KEEP;
}

/* BIOSHOCK_NO_EFFECT: 0 = every draw as the game asks for it; 1 = a draw that can change neither colour nor depth nor stencil
 * is left out, and a pipeline whose blending gives back the old colour writes no colour; 2 = QA: nothing is changed, now and
 * then the target of such a draw is read before and after it, a difference is logged; 3 = control for 2: the same with
 * ordinary draws, differences must be logged. */
#define R10_SHADOW_STENCIL_PS 0xB86E11DE2428D90Cull   /* DepthShadows ShadowDepthStencilPS: mov o0, l(1, 0, 0, 0) */
static int no_effect(void)
{
    static int mode = -1;
    if (mode < 0) mode = r10_env_int("BIOSHOCK_NO_EFFECT", 0, 0, 3);   /* the warm workers may ask first: the same answer for all */
    return mode;
}

/* Whether nothing a draw does can change target `i` of format `f`. Either no written channel exists in the format, or the
 * blending is new * 0 + old * 1. The latter needs a finite `new`: fixed point targets clamp it, for the float target the
 * pixel shader must be known to put out constants. */
static int colour_unchanged(const r10_blend_desc *b, uint32_t i, VkFormat f, uint64_t ps)
{
    if (!gpu_features.independentBlend) i = 0;
    uint32_t mask = b->mask[i] & 0xF;
    if (f == VK_FORMAT_B10G11R11_UFLOAT_PACK32) mask &= 7;   /* no alpha */
    if (!mask) return 1;
    if (f == VK_FORMAT_B10G11R11_UFLOAT_PACK32) { if (ps != R10_SHADOW_STENCIL_PS) return 0; }
    else if (f != VK_FORMAT_R8G8B8A8_UNORM && f != VK_FORMAT_B8G8R8A8_UNORM) return 0;
    if (!b->enable[i] || !ps || !format_blends(f)) return 0;
    if ((mask & 7) && (b->op != D3D10_BLEND_OP_ADD || b->src != D3D10_BLEND_ZERO || b->dst != D3D10_BLEND_ONE)) return 0;
    if ((mask & 8) && (b->op_alpha != D3D10_BLEND_OP_ADD || b->src_alpha != D3D10_BLEND_ZERO || b->dst_alpha != D3D10_BLEND_ONE)) return 0;
    return 1;
}

/* `background`: a warm worker (warm_worker) makes it for the pipeline cache; the frame statistics and the
 * long-frame attribution count only the render thread's own compiles. */
static VkPipeline compile_pipeline(vk_program *p, const pipe_key *key, const r10_layout *layout,
                                   VkRenderPass pass, int stencil, int background, pipe_timing *timing)
{
    pipe_key k = *key;
    if (!pass || !p->layout) return VK_NULL_HANDLE;
    VkShaderModule vs_module = shader_module(p->vs), fs_module = p->ps ? shader_module(p->ps) : VK_NULL_HANDLE;
    if (!vs_module || (p->ps && !fs_module)) return VK_NULL_HANDLE;
    vk_shader *fs = p->ps ? (vk_shader *)p->ps->be : NULL;
    VkPipelineShaderStageCreateInfo stages[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vs_module, "main", NULL },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs_module, "main", NULL } };
    VkVertexInputBindingDescription vb[R10_VB_SLOTS];
    VkVertexInputAttributeDescription va[32];
    uint32_t nb = 0, na = 0;
    if (layout) {
        for (uint32_t slot = 0; slot < R10_VB_SLOTS; ++slot) {
            if (!(layout->slot_mask & (1u << slot))) continue;
            int instanced = 0;
            for (uint32_t i = 0; i < layout->count; ++i) if (layout->el[i].slot == slot && layout->el[i].instanced) instanced = 1;
            vb[nb].binding = slot; vb[nb].stride = k.strides[slot];
            vb[nb].inputRate = instanced ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX;
            ++nb;
        }
        for (uint32_t i = 0; i < layout->count && na < 32; ++i) {
            const r10_element *e = &layout->el[i];
            if (dl_diag() && r10_env_int("BIOSHOCK_VK_DL_ACTIVE_INPUTS", 0, 0, 1) &&
                e->location < 32 && p->vs->lib && !(p->vs->lib->input_mask & (1u << e->location))) continue;
            const r10_format *f = r10_format_get(e->format);
            va[na].location = e->location; va[na].binding = e->slot;
            va[na].format = f ? (VkFormat)f->vk : VK_FORMAT_R32G32B32A32_SFLOAT;
            va[na].offset = e->offset;
            ++na;
        }
    }
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, NULL, 0, nb, vb, na, va };
    VkPrimitiveTopology topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    switch (k.topology) {
    case D3D10_PRIMITIVE_TOPOLOGY_POINTLIST: topo = VK_PRIMITIVE_TOPOLOGY_POINT_LIST; break;
    case D3D10_PRIMITIVE_TOPOLOGY_LINELIST: topo = VK_PRIMITIVE_TOPOLOGY_LINE_LIST; break;
    case D3D10_PRIMITIVE_TOPOLOGY_LINESTRIP: topo = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP; break;
    case D3D10_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP: topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; break;
    default: break;
    }
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, topo,
                                                  topo == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP || topo == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP };
    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL };
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.depthClampEnable = !k.raster.depth_clip && gpu_features.depthClamp;
    if (dl_diag() && r10_env_int("BIOSHOCK_VK_DL_NO_DEPTH_CLAMP", 0, 0, 1)) rs.depthClampEnable = VK_FALSE;
    rs.polygonMode = k.raster.fill == D3D10_FILL_WIREFRAME && gpu_features.fillModeNonSolid ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
    rs.cullMode = k.raster.cull == D3D10_CULL_FRONT ? VK_CULL_MODE_FRONT_BIT : k.raster.cull == D3D10_CULL_BACK ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE;
    rs.frontFace = k.raster.front_ccw ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
    rs.depthBiasEnable = k.raster.depth_bias || k.raster.slope_scaled_depth_bias != 0.0f;
    if (dl_diag() && r10_env_int("BIOSHOCK_VK_DL_NO_DEPTH_BIAS", 0, 0, 1)) rs.depthBiasEnable = VK_FALSE;
    rs.depthBiasConstantFactor = (float)k.raster.depth_bias;
    rs.depthBiasClamp = gpu_features.depthBiasClamp ? k.raster.depth_bias_clamp : 0.0f;
    rs.depthBiasSlopeFactor = k.raster.slope_scaled_depth_bias;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    ms.pSampleMask = &k.sample_mask;
    VkStencilOpState front = { vk_stencil_op(k.depth.front.fail), vk_stencil_op(k.depth.front.pass), vk_stencil_op(k.depth.front.depth_fail),
                               vk_compare(k.depth.front.func), k.depth.stencil_read_mask, k.depth.stencil_write_mask, 0 };
    VkStencilOpState back = { vk_stencil_op(k.depth.back.fail), vk_stencil_op(k.depth.back.pass), vk_stencil_op(k.depth.back.depth_fail),
                              vk_compare(k.depth.back.func), k.depth.stencil_read_mask, k.depth.stencil_write_mask, 0 };
    VkPipelineDepthStencilStateCreateInfo dss = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, NULL, 0,
        (VkBool32)(k.depth.depth_enable != 0), (VkBool32)(k.depth.depth_enable && k.depth.depth_write_mask), vk_compare(k.depth.depth_func),
        VK_FALSE, (VkBool32)(k.depth.stencil_enable && stencil), front, back, 0.0f, 1.0f };
    /* BIOSHOCK_R10_DEBUG (QA profiles' perf-flags.env): 1 no depth test, 2 no culling. */
    int debug = debug_flags();
    if (debug & 1) dss.depthCompareOp = VK_COMPARE_OP_ALWAYS;
    if (debug & 2) rs.cullMode = VK_CULL_MODE_NONE;
    static const uint32_t all_samples = 0xFFFFFFFFu;
    if (debug & 16) ms.pSampleMask = &all_samples;
    VkPipelineColorBlendAttachmentState att[8];
    for (uint32_t i = 0; i < 8; ++i) {
        const r10_blend_desc *b = &k.blend;
        att[i].blendEnable = b->enable[i] != 0;
        att[i].srcColorBlendFactor = vk_blend(b->src, 0);
        att[i].dstColorBlendFactor = vk_blend(b->dst, 0);
        att[i].colorBlendOp = vk_blend_op(b->op);
        att[i].srcAlphaBlendFactor = vk_blend(b->src_alpha, 1);
        att[i].dstAlphaBlendFactor = vk_blend(b->dst_alpha, 1);
        att[i].alphaBlendOp = vk_blend_op(b->op_alpha);
        att[i].colorWriteMask = b->mask[i] & 0xF;
        if (!gpu_features.independentBlend && i) att[i] = att[0];
        if (att[i].blendEnable && i < k.pass.color_count && !format_blends((VkFormat)k.pass.color[i])) {
            static unsigned dropped;
            if (__atomic_fetch_add(&dropped, 1, __ATOMIC_RELAXED) < 4) R10_LOG("Vulkan: blending dropped for attachment %u of format %u", i, (unsigned)k.pass.color[i]);
            att[i].blendEnable = VK_FALSE;
        }
    }
    /* The key keeps the game's state, so the warmup recipes still meet the draws. */
    if (no_effect() == 1 && k.pass.color_count == 1 && k.pass.color[0] &&
        colour_unchanged(&k.blend, 0, (VkFormat)k.pass.color[0], p->ps ? p->ps->hash : 0)) {
        att[0].blendEnable = VK_FALSE;
        att[0].colorWriteMask = 0;
    }
    VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, VK_FALSE, VK_LOGIC_OP_COPY,
                                               k.pass.color_count, att, { 0, 0, 0, 0 } };
    VkDynamicState dyn[4] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_STENCIL_REFERENCE };
    VkPipelineDynamicStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 4, dyn };
    VkGraphicsPipelineCreateInfo pi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, NULL, 0, fs ? 2u : 1u, stages, &vi, &ia, NULL, &vp, &rs, &ms,
                                        &dss, &cb, &ds, p->layout, pass, 0, VK_NULL_HANDLE, -1 };
    if (dl_diag() && (dl_hash_list(getenv("BIOSHOCK_VK_DL_NOOPT_PS"), p->ps && p->ps->lib ? p->ps->lib->hash : 0) ||
                     dl_hash_list(getenv("BIOSHOCK_VK_DL_NOOPT_VS"), p->vs && p->vs->lib ? p->vs->lib->hash : 0)))
        pi.flags |= VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT;
    VkPipelineCreationFeedbackEXT feedback = {0};
    VkPipelineCreationFeedbackCreateInfoEXT feedback_info = {VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO_EXT, NULL, &feedback, 0, NULL};
    if (timing && pipe_feedback) pi.pNext = &feedback_info;
    VkPipeline pipeline = VK_NULL_HANDLE;
    uint64_t start = r10_now_ns();
    if (!background) void_machine_lend_begin();
    VkResult r = vkCreateGraphicsPipelines(device, pipeline_cache, 1, &pi, NULL, &pipeline);
    if (!background) {
        if (timing) {
            timing->ns = r10_now_ns() - start;
            if (feedback.flags & VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT_EXT) {
                timing->hit = !!(feedback.flags & VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT_EXT);
                timing->driver_ns = feedback.duration;
            }
        }
        void_machine_lend_end();
        void_perf_add(VOID_PERF_PROGRAM_LINK, r10_now_ns() - start, 0);
    }
    __atomic_add_fetch(&pipelines_since_save, 1, __ATOMIC_RELAXED);
    if (r != VK_SUCCESS && r != VK_INCOMPLETE) {
        static unsigned logged;
        if (__atomic_fetch_add(&logged, 1, __ATOMIC_RELAXED) < 16) R10_LOG("Vulkan: pipeline of %016llx + %016llx failed: %d", (unsigned long long)p->vs->hash,
                                   (unsigned long long)(p->ps ? p->ps->hash : 0), r);
        pipeline = VK_NULL_HANDLE;
    }
    return pipeline;
}

static VkPipeline async_request(uint64_t frame, retained_pipeline *slot, int moving, int *skip);
static int async_failed_first(retained_pipeline *slot);

/* A mesh whose vertices the game has written for this picture or the last: people, the hands. */
static int async_moving(const r10_device *d)
{
    const r10_state *st = &d->st;
    for (uint32_t m = st->layout ? st->layout->slot_mask : 0; m; m &= m - 1) {
        const r10_resource *r = st->vb[__builtin_ctz(m)].buf;
        if (r && r->desc.usage == D3D10_USAGE_DYNAMIC && r->lock_hi && r->map_frame + 1 >= d->frame && !buf((r10_resource *)r)->buffer) return 1;
    }
    return 0;
}

static uint64_t partner_key(const r10_state *st, const r10_draw *dr)
{
    const uint64_t word[4] = { (uint64_t)(uintptr_t)st->ib, (uint64_t)st->ib_offset << 32 | dr->first, (uint64_t)dr->count << 32 | (uint32_t)dr->base_vertex,
                               (uint64_t)(uintptr_t)st->vb[0].buf ^ (uint64_t)st->vb[0].offset << 40 };
    return r10_partner_key(word, 4);
}
/* A pass on top of a base pass that is missing. Its own pipeline was asked for before, so that both are there soon. */
static int partner_left_out(const r10_device *d, const r10_draw *dr)
{
    const r10_state *st = &d->st;
    const r10_depth_desc *z = st->depth ? &st->depth->d.depth : &default_depth;
    if (!z->depth_enable || z->depth_write_mask || !cur.dsv || !r10_partners_has(&partners, d->frame + 1, partner_key(st, dr))) return 0;
    ++left_out.partners;
    return 1;
}

/* Scene geometry into a full-size colour target with a depth test: the guest draws it again next frame. */
static int async_may_skip(const pipe_key *k)
{
    return cur.dsv && cur.rtv_count && cur.rtv[0] && k->pass.color_count && k->depth.depth_enable &&
           k->topology == 4 && cur.width >= 640 && cur.width > cur.height;
}

/* The first draw of the 3D scene in this picture: into a full-size colour target, with depth writes. */
static void scene_draw(const r10_device *d)
{
    const r10_state *st = &d->st;
    if (cur.dsv && cur.rtv_count && cur.rtv[0] && st->topology == 4 && cur.width >= 640 && cur.width > cur.height &&
        st->depth && st->depth->d.depth.depth_enable && st->depth->d.depth.depth_write_mask) scene_picture = d->frame + 1;
}

/* Journal a recipe the seed did not have, so that the next start warms it. */
static void learn_recipe(const warm_pipeline *recorded, const warm_pipeline *recipe)
{
    if (!learned_file || learned_records >= LEARNED_MAX) return;
    pthread_mutex_lock(&audit_lock);
    audit_key *a = audit_lookup(recipe);
    int known = !a || a->seed;
    pthread_mutex_unlock(&audit_lock);
    if (known) return;
    warm_pipeline logical = *recorded;
    if (logical_recipe(&logical)) { learned_append(&logical); recipe_remember(recipe); }
    else ++learned_format_skips;
}

/* HDR output: the tonemap draw writes its alpha (the light above white); what the game draws over the picture afterwards (HUD,
 * menus, fades) covers that light by its own alpha instead of glowing. The game itself never writes this alpha (mask 7). */
static void hdr_blend(r10_device *d, const vk_program *p, pipe_key *k)
{
    if (!hdr_live() || cur.rtv_count < 1 || !cur.rtv[0] || !cur.rtv[0]->res->is_backbuffer || !(k->blend.mask[0] & 7)) return;
    if (p->ps && p->ps->hash == R10_TONEMAP_PS) {
        if (k->blend.enable[0]) return;
        k->blend.mask[0] |= 8;
        hdr_frame = d->frame + 1;
        return;
    }
    if (hdr_frame != d->frame + 1) return;
    if (!k->blend.enable[0]) {
        k->blend.enable[0] = 1;
        k->blend.src = D3D10_BLEND_ONE; k->blend.dst = D3D10_BLEND_ZERO; k->blend.op = D3D10_BLEND_OP_ADD;
        k->blend.dst_alpha = D3D10_BLEND_ZERO;
    } else k->blend.dst_alpha = D3D10_BLEND_INV_SRC_ALPHA;
    k->blend.src_alpha = D3D10_BLEND_ZERO;
    k->blend.op_alpha = D3D10_BLEND_OP_ADD;
    k->blend.mask[0] |= 8;
}

static VkPipeline pipeline_for(r10_device *d, vk_program *p)
{
    r10_state *st = &d->st;
    if (p->last) for (uint32_t i = 0; i < sizeof *p->last; i += 64) r10_note((const char *)p->last + i);     /* its key is compared below */
    pipe_key k;
    memset(&k, 0, sizeof k);
    k.layout_id = st->layout ? st->layout->obj.id : 0;
    k.topology = st->topology;
    if (st->layout) for (int i = 0; i < R10_VB_SLOTS; ++i) if (st->layout->slot_mask & (1u << i)) k.strides[i] = st->vb[i].stride;
    k.blend = st->blend ? st->blend->d.blend : default_blend;
    k.depth = st->depth ? st->depth->d.depth : default_depth;
    k.raster = st->raster ? st->raster->d.raster : default_raster;
    k.pass = targets_key(cur.rtv, cur.rtv_count, cur.dsv, 0);
    k.sample_mask = st->sample_mask;
    if (hdr_wanted) hdr_blend(d, p, &k);
    if (!cur.dsv) { k.depth.depth_enable = 0; k.depth.depth_write_mask = 0; k.depth.stencil_enable = 0; }
    /* Most draws repeat their program's previous state: compare with it before hashing.  The key was hashed one
     * byte per step before (296 multiplies per draw, the hottest loop of vk_draw on the Adreno 618's CPU). */
    if (p->last && !memcmp(p->last->key, &k, sizeof k)) return p->last->pipeline;
    uint64_t h64 = 0x9E3779B97F4A7C15ull;
    const uint8_t *kb = (const uint8_t *)&k;
    size_t i = 0;
    for (; i + 8 <= sizeof k; i += 8) { uint64_t w; memcpy(&w, kb + i, 8); h64 = (h64 ^ w) * 0xFF51AFD7ED558CCDull; h64 ^= h64 >> 32; }
    for (; i < sizeof k; ++i) { h64 = (h64 ^ kb[i]) * 0x100000001B3ull; }
    uint32_t hash = (uint32_t)(h64 ^ (h64 >> 29));
    for (vk_pipeline *e = p->pipelines[hash & 63]; e; e = e->next)
        if (e->hash == hash && !memcmp(e->key, &k, sizeof k)) {
            r10_note(&p->pipelines[hash & 63]);
            for (uint32_t at = 0; at < sizeof *e; at += 64) r10_note((const char *)e + at);
            p->last = e;
            return e->pipeline;
        }
    int record = pipe_audit || (debug_flags() & R10_DEBUG_RECORD_WARMUP);
    const warm_pipeline recorded = live_recipe(d, p, &k);
    warm_pipeline recipe = recorded;
    canon_recipe(&recipe);
    retained_pipeline *slot = retained_count ? retained_find(&recipe, p->vs->lib, p->ps ? p->ps->lib : NULL) : NULL;
    VkPipeline pipeline = slot ? __atomic_load_n(&slot->pipeline, __ATOMIC_ACQUIRE) : VK_NULL_HANDLE;
    audit_key *audit = NULL;
    if (!pipeline && async_workers && !record && p->vs->lib && (!p->ps || p->ps->lib) && async_may_skip(&k)) {
        if (!slot && r10_shaderlib_by_hash(recipe.vs, 1) == p->vs->lib &&
            (!p->ps || r10_shaderlib_by_hash(recipe.ps, 0) == p->ps->lib)) {
            slot = retained_add(&recipe, p->vs->lib, p->ps ? p->ps->lib : NULL);
            if (slot) learn_recipe(&recorded, &recipe);
        }
        int skip = 0;
        const int moving = slot && async_moving(d);
        if (slot) pipeline = async_request(d->frame, slot, moving, &skip);
        if (skip) {
            left_out.moving += moving;
            if (k.depth.depth_write_mask) { ++left_out.base; base_left_out = 1; }
            else if (k.blend.enable[0] && k.blend.dst == D3D10_BLEND_ONE) ++left_out.light;
            else ++left_out.other;
            return VK_NULL_HANDLE;
        }
    }
    if (!pipeline) {
        const char *seed = "absent";
        unsigned seed_diff = 0;
        int known = 0;
        if (record || (learned_file && learned_records < LEARNED_MAX)) {
            pthread_mutex_lock(&audit_lock);
            audit = audit_lookup(&recipe);
            known = audit && audit->seed;
            if (known) seed = audit->ready ? "ready" : "pending";
            else if (pipe_audit) seed_diff = audit_seed_diff(&recipe);
            pthread_mutex_unlock(&audit_lock);
        }
        pipe_timing timing = {.hit = -1};
        pipeline = compile_pipeline(p, &k, st->layout, cur.pass, cur.dsv && cur.dsv->fmt->stencil, 0, pipe_audit ? &timing : NULL);
        /* Object lifetimes can cause the same full recipe to compile many times. */
        if (pipeline && audit && ((record && !audit->seen) ||
                (!known && learned_file && learned_records < LEARNED_MAX))) {
            warm_pipeline logical = recorded;
            if (logical_recipe(&logical)) {
                if (record && !audit->seen) trace_warm_pipeline(d->frame, &logical);
                if (!known && learned_file && learned_records < LEARNED_MAX) {
                    learned_append(&logical);
                    recipe_remember(&recipe); /* the audit table uses the live physical key */
                }
            } else ++learned_format_skips;
        }
        if (audit) {
            if (audit_file) fprintf(audit_file, "[pipe-audit] frame=%llu vs=%016llx ps=%016llx objects=%llu/%llu/%llu seed=%s seed_diff=%x seen=%d retired=%d app_cache_hit=%s us=%llu driver_ns=%lld success=%d\n",
                (unsigned long long)d->frame, (unsigned long long)recipe.vs, (unsigned long long)recipe.ps,
                (unsigned long long)p->vs->obj.id, (unsigned long long)(p->ps ? p->ps->obj.id : 0), (unsigned long long)k.layout_id,
                seed, seed_diff, audit->seen, audit->retired, timing.hit < 0 ? "unknown" : timing.hit ? "1" : "0",
                (unsigned long long)(timing.ns / 1000), timing.hit < 0 ? -1ll : (long long)timing.driver_ns, !!pipeline);
            if (pipeline) ++audit->seen;
        }
        if (slot && pipeline) pipeline = retained_publish(slot, pipeline, NULL);
        ++d->stats.pipelines;
        /* A worker or the next draw can still publish it; after a second failure the empty handle is cached. */
        if (slot && !pipeline && async_failed_first(slot)) return VK_NULL_HANDLE;
    }
    vk_pipeline *e = (vk_pipeline *)calloc(1, sizeof *e);
    if (!e) vk_failed(VK_ERROR_OUT_OF_HOST_MEMORY, "allocating Vulkan pipeline metadata");
    memcpy(e->key, &k, sizeof k);
    e->audit = audit;
    e->shared = slot && pipeline;
    e->hash = hash;
    e->pipeline = pipeline;
    e->next = p->pipelines[hash & 63];
    p->pipelines[hash & 63] = e;
    p->last = e;
    return pipeline;
}

/* The pipeline of the draw before while nothing in its key changed: the same program and render pass (one handle per
 * set of target formats), no state object, layout or topology set since, the same strides. */
static struct { uint64_t program; VkRenderPass pass; VkPipeline pipeline; uint32_t strides[R10_VB_SLOTS]; } pipe_last;
static VkPipeline pipeline_current(r10_device *d, vk_program *p)
{
    r10_state *st = &d->st;
    uint32_t mask = st->layout ? st->layout->slot_mask : 0;
    int keep = pipe_last.program == p->id && pipe_last.pass == cur.pass && !hdr_wanted &&
               !(st->dirty & (R10_DIRTY_LAYOUT | R10_DIRTY_TOPOLOGY | R10_DIRTY_BLEND | R10_DIRTY_DEPTH | R10_DIRTY_RASTER));
    if (keep && (st->dirty & R10_DIRTY_VB))
        for (uint32_t m = mask; m; m &= m - 1) if (pipe_last.strides[__builtin_ctz(m)] != st->vb[__builtin_ctz(m)].stride) { keep = 0; break; }
    if (keep) {
        ++set_stats.pipelines;
        if (draw_cache != 2) return pipe_last.pipeline;
    }
    VkPipeline pipeline = pipeline_for(d, p);
    if (keep && pipeline != pipe_last.pipeline && set_stats.differ++ < 32)
        R10_LOG("Vulkan: DRAW CACHE draw %u: the kept pipeline differs", d->stats.draws);
    pipe_last.program = pipeline ? p->id : 0;
    pipe_last.pass = cur.pass;
    pipe_last.pipeline = pipeline;
    for (uint32_t m = mask; m; m &= m - 1) pipe_last.strides[__builtin_ctz(m)] = st->vb[__builtin_ctz(m)].stride;
    return pipeline;
}
_Static_assert(sizeof(pipe_key) <= 320, "pipeline key fits its slot");
_Static_assert(sizeof(warm_pipeline) == 1088, "warmup asset record layout");

/* Both v4 seeds and v2 local journals carry logical, requested formats. */
static int warm_recipe_prepare(warm_pipeline *recipe)
{
    const r10_lib_shader *vs_lib = r10_shaderlib_by_hash(recipe->vs, 1);
    const r10_lib_shader *ps_lib = r10_shaderlib_by_hash(recipe->ps, 0);
    pass_key *pass = &recipe->state.pass;
    const VkPhysicalDeviceLimits *limits = &gpu_props.limits;
    if (!vs_lib || (recipe->ps && !ps_lib) || recipe->state.layout_id || recipe->stencil > 1 || recipe->element_count > 32 ||
        recipe->element_count > limits->maxVertexInputAttributes ||
        pass->color_count > 8 || pass->color_count > limits->maxColorAttachments ||
        pass->depth_load > VK_ATTACHMENT_LOAD_OP_DONT_CARE || pass->stencil_load > VK_ATTACHMENT_LOAD_OP_DONT_CARE) return 0;
    uint32_t locations = 0;
    for (uint32_t i = 0; i < recipe->element_count; ++i) {
        const r10_element *e = &recipe->elements[i];
        const r10_format *fmt = r10_format_get(e->format);
        if (e->slot >= R10_VB_SLOTS || e->slot >= limits->maxVertexInputBindings ||
            e->location >= 32 || e->location >= limits->maxVertexInputAttributes || (locations & (1u << e->location)) ||
            e->offset > limits->maxVertexInputAttributeOffset ||
            recipe->state.strides[e->slot] > limits->maxVertexInputBindingStride || !fmt ||
            !fmt->vk || fmt->vk > VK_FORMAT_ASTC_12x12_SRGB_BLOCK) return 0;
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(gpu, (VkFormat)fmt->vk, &fp);
        if (!(fp.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT)) return 0;
        locations |= 1u << e->location;
    }
    for (uint32_t i = 0; i < pass->color_count; ++i) {
        if (pass->color_load[i] > VK_ATTACHMENT_LOAD_OP_DONT_CARE || pass->color[i] > VK_FORMAT_ASTC_12x12_SRGB_BLOCK) return 0;
        if (!pass->color[i]) continue;
        int known = 0;
        for (uint32_t j = 0; j < 256; ++j) {
            const r10_format *fmt = r10_format_get(j);
            if (fmt && fmt->kind == R10_FMT_COLOR && fmt->vk == pass->color[i]) { known = 1; break; }
        }
        if (!known) return 0;
        pass->color[i] = color_target_format((VkFormat)pass->color[i]);
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(gpu, (VkFormat)pass->color[i], &fp);
        if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) return 0;
    }
    if (pass->depth == VK_FORMAT_D24_UNORM_S8_UINT && !d24s8_ok) pass->depth = VK_FORMAT_D32_SFLOAT_S8_UINT;
    if (pass->depth) {
        switch (pass->depth) {
        case VK_FORMAT_D16_UNORM: case VK_FORMAT_X8_D24_UNORM_PACK32: case VK_FORMAT_D32_SFLOAT:
        case VK_FORMAT_S8_UINT: case VK_FORMAT_D16_UNORM_S8_UINT: case VK_FORMAT_D24_UNORM_S8_UINT:
        case VK_FORMAT_D32_SFLOAT_S8_UINT: break;
        default: return 0;
        }
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(gpu, (VkFormat)pass->depth, &fp);
        if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) return 0;
    }
    return 1;
}

/* Makes a prepared pipeline on the calling thread, publishing selected handles before releasing the temporary resources. */
static int warm_recipe_make(const warm_pipeline *recipe, pass_entry **own, int background)
{
    const r10_lib_shader *vs_lib = r10_shaderlib_by_hash(recipe->vs, 1);
    const r10_lib_shader *ps_lib = r10_shaderlib_by_hash(recipe->ps, 0);
    retained_pipeline *slot = __atomic_load_n(&retained_count, __ATOMIC_ACQUIRE) ? retained_find(recipe, vs_lib, ps_lib) : NULL;
    if (slot && __atomic_load_n(&slot->pipeline, __ATOMIC_ACQUIRE)) {
        if (pipe_audit) audit_seed(recipe, 1);
        return 1;
    }
    r10_layout layout = {0};
    layout.count = recipe->element_count;
    for (uint32_t i = 0; i < layout.count; ++i) {
        layout.slot_mask |= 1u << recipe->elements[i].slot;
        layout.el[i] = recipe->elements[i];
    }
    vk_shader vs_backend = {0}, ps_backend = {0};
    r10_shader vs = {.type = 1, .lib = vs_lib, .hash = recipe->vs, .be = &vs_backend};
    r10_shader ps = {.type = 0, .lib = ps_lib, .hash = recipe->ps, .be = &ps_backend};
    vk_program p = {.vs = &vs, .ps = ps_lib ? &ps : NULL};
    program_layout(&p);
    VkPipeline pipeline = compile_pipeline(&p, &recipe->state, layout.count ? &layout : NULL,
                                           render_pass_in(own, &recipe->state.pass), recipe->stencil, background, NULL);
    if (pipeline && pipe_audit) audit_seed(recipe, 1);
    if (slot && pipeline) retained_publish(slot, pipeline, &p);
    else if (pipeline) vkDestroyPipeline(device, pipeline, NULL);
    if (p.layout) vkDestroyPipelineLayout(device, p.layout, NULL);
    if (p.set_layout) vkDestroyDescriptorSetLayout(device, p.set_layout, NULL);
    if (vs_backend.module) { vkDestroyShaderModule(device, vs_backend.module, NULL); __atomic_sub_fetch(&shader_modules, 1, __ATOMIC_RELAXED); }
    if (ps_backend.module) { vkDestroyShaderModule(device, ps_backend.module, NULL); __atomic_sub_fetch(&shader_modules, 1, __ATOMIC_RELAXED); }
    return pipeline != VK_NULL_HANDLE;
}

/* Seed and local journal recipes populate the driver pipeline cache on low-priority
 * workers during menus and play. The render thread still creates pipeline handles and
 * compiles normally on misses. DEBUG bit 29 disables warmup; WARM_THREADS=0 uses the
 * legacy bounded startup pass, 1..6 selects worker count. The first WARM_WORKERS_PLAY always work, on the slowest
 * cores; the others only while no 3D scene is drawn (menus, loading), so the list is made in the main menu. */
#define WARM_WORKERS_MAX 6
#define WARM_WORKERS_PLAY 2
#define WARM_SCENE_GAP 500000000ull
static struct {
    warm_pipeline *recipes;
    uint32_t count, next, ready, refs, workers;   /* refs: one per running worker + the starting thread's */
    int stop;
    uint64_t start_ns;
    pthread_t threads[WARM_WORKERS_MAX];
} warm;

/* Separate from warm: shutdown resets that render-thread state with memset. */
static uint32_t warm_processed, warm_total, warm_menu;   /* warm_menu: made by the workers that rest during play */
static uint64_t warm_scene_ns;      /* the last picture with the 3D scene (hold_picture) */
static int warm_running;

static int vk_warm_progress(uint32_t *done, uint32_t *total)
{
    int running = __atomic_load_n(&warm_running, __ATOMIC_ACQUIRE);
    *total = __atomic_load_n(&warm_total, __ATOMIC_RELAXED);
    *done = __atomic_load_n(&warm_processed, __ATOMIC_RELAXED);
    return running && *done < *total;
}

/* Whoever drops the last reference logs and frees the list: a worker can finish before the starting thread has
 * created the next one (Grok's review of 2026-11-25: a count compared with a worker total not yet published
 * freed the list under a running worker). */
static void warm_release(void)
{
    if (__atomic_sub_fetch(&warm.refs, 1, __ATOMIC_ACQ_REL)) return;
    uint32_t taken = __atomic_load_n(&warm.next, __ATOMIC_ACQUIRE);
    uint32_t ready = __atomic_load_n(&warm.ready, __ATOMIC_RELAXED);
    R10_LOG("Vulkan: warmed %u/%u pipelines in the background in %.1f ms (%u workers; %u made by those that rest during play)%s",
            ready, warm.count, (r10_now_ns() - warm.start_ns) / 1e6, __atomic_load_n(&warm.workers, __ATOMIC_ACQUIRE),
            __atomic_load_n(&warm_menu, __ATOMIC_RELAXED), taken < warm.count ? ", stopped" : "");
    if (ready) { save_pipeline_cache_wait(); save_pipeline_cache_async(); }
    free(__atomic_exchange_n(&warm.recipes, NULL, __ATOMIC_ACQ_REL));
    __atomic_store_n(&warm_running, 0, __ATOMIC_RELEASE);
}

/* A worker that rests while the 3D scene is drawn. 0: nothing is left to do. */
static int warm_wait_menu(void)
{
    for (;;) {
        if (__atomic_load_n(&warm.stop, __ATOMIC_ACQUIRE) || __atomic_load_n(&warm.next, __ATOMIC_RELAXED) >= warm.count) return 0;
        const uint64_t seen = __atomic_load_n(&warm_scene_ns, __ATOMIC_RELAXED), now = r10_now_ns();
        if (!seen || now > seen + WARM_SCENE_GAP) return 1;
        usleep(100000);
    }
}

static void *warm_worker(void *arg)
{
    const int rests = (intptr_t)arg >= WARM_WORKERS_PLAY;
    if (rests) r10_menu_thread_setup(); else r10_background_thread_setup();
    pass_entry *own = NULL;
    for (;;) {
        if (__atomic_load_n(&warm.stop, __ATOMIC_ACQUIRE)) break;
        if (rests && !warm_wait_menu()) break;
        uint32_t i = __atomic_fetch_add(&warm.next, 1, __ATOMIC_RELAXED);
        if (i >= warm.count) break;
        if (rests) __atomic_add_fetch(&warm_menu, 1, __ATOMIC_RELAXED);
        if (warm_recipe_make(&warm.recipes[i], &own, 1)) __atomic_add_fetch(&warm.ready, 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&warm_processed, 1, __ATOMIC_RELAXED);
    }
    while (own) { pass_entry *e = own; own = e->next; vkDestroyRenderPass(device, e->pass, NULL); free(e); }
    warm_release();
    return NULL;
}

/* Pipelines first met during play. The render thread hands the self-contained recipe to a worker, waits for a
 * few milliseconds per frame at most, and otherwise leaves the draw out of this frame. Only scene geometry may
 * be left out (async_may_skip): it is drawn again next frame, while a missing full-screen pass, UI quad or
 * one-time render target would stay visible. BIOSHOCK_R10_PIPE_ASYNC=0 restores the synchronous compile. */
#define ASYNC_QUEUE 1024u
#define ASYNC_WORKERS 4         /* the first two always; the others while a picture is held (async_drain) */
static struct {
    pthread_mutex_t lock;
    pthread_cond_t work, more, done;          /* more: the extra workers */
    uint16_t ring[ASYNC_QUEUE];
    uint32_t head, count, busy;                /* busy: recipes taken from the ring and not finished */
    int stop, all;                            /* all: every worker takes recipes */
    uint64_t compile_ns, compiled;            /* for the log */
    pthread_t threads[ASYNC_WORKERS];
    uint64_t frame, left_ns;                  /* render thread: this frame's waiting budget */
    uint32_t requests, in_time, skipped;      /* render thread: totals for the log */
} async = { .lock = PTHREAD_MUTEX_INITIALIZER };

static void *async_worker(void *arg)
{
    const int extra = (int)(intptr_t)arg >= 2;
    r10_demand_thread_setup();
    pass_entry *own = NULL;
    pthread_mutex_lock(&async.lock);
    for (;;) {
        while ((!async.count || (extra && !async.all)) && !async.stop) pthread_cond_wait(extra ? &async.more : &async.work, &async.lock);
        if (async.stop) break;
        retained_pipeline *slot = &retained[async.ring[async.head]];
        async.head = (async.head + 1) % ASYNC_QUEUE;
        --async.count;
        ++async.busy;
        pthread_mutex_unlock(&async.lock);
        uint64_t start = r10_now_ns();
        int made = warm_recipe_make(&slot->recipe, &own, 1);
        start = r10_now_ns() - start;
        pthread_mutex_lock(&async.lock);
        --async.busy;
        async.compile_ns += start;
        ++async.compiled;
        slot->state = made ? 2 : 3;
        pthread_cond_broadcast(&async.done);
    }
    pthread_mutex_unlock(&async.lock);
    while (own) { pass_entry *e = own; own = e->next; vkDestroyRenderPass(device, e->pass, NULL); free(e); }
    return NULL;
}

static void async_start(void)
{
    if (!pipe_async || !retained) return;
    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&async.work, &attr);
    pthread_cond_init(&async.more, &attr);
    pthread_cond_init(&async.done, &attr);
    pthread_condattr_destroy(&attr);
    async.stop = 0;
    async.head = async.count = async.busy = async_workers = 0;
    async.all = 0;
    const int wanted = sysconf(_SC_NPROCESSORS_CONF) >= 6 ? ASYNC_WORKERS : 2;
    for (int i = 0; i < wanted; ++i)
        if (!pthread_create(&async.threads[async_workers], NULL, async_worker, (void *)(intptr_t)async_workers)) ++async_workers;
    R10_LOG("Vulkan: on-demand pipelines compile on %u workers, up to %d us of waiting per frame; a picture with draws left out is held for up to %u ms, "
            "the first of a scene %u ms; one pipeline for states that draw the same %d", async_workers, pipe_async_wait_us,
            (unsigned)(hold.play / 1000000u), (unsigned)(hold.scene / 1000000u), pipe_canon);
}

static void async_stop(void)
{
    if (!async_workers) return;
    pthread_mutex_lock(&async.lock);
    async.stop = 1;
    pthread_cond_broadcast(&async.work);
    pthread_cond_broadcast(&async.more);
    pthread_mutex_unlock(&async.lock);
    for (uint32_t i = 0; i < async_workers; ++i) pthread_join(async.threads[i], NULL);
    async_workers = 0;
}

/* Waits until every recipe asked for is finished, `ns` at most. */
static void async_drain(uint64_t ns)
{
    const uint64_t deadline = r10_now_ns() + ns;
    const struct timespec until = { (time_t)(deadline / 1000000000ull), (long)(deadline % 1000000000ull) };
    void_machine_lend_begin();
    pthread_mutex_lock(&async.lock);
    async.all = 1;
    pthread_cond_broadcast(&async.more);
    while ((async.count || async.busy) && !async.stop && !pthread_cond_timedwait(&async.done, &async.lock, &until)) { }
    async.all = 0;
    pthread_mutex_unlock(&async.lock);
    void_machine_lend_end();
}

/* 1: draws were left out of this picture, or of the one before; it is not shown. The next one finds the pipelines ready. */
static int hold_picture(const r10_device *d)
{
    static uint32_t skipped, pictures, requests;
    static uint64_t start;
    const int scene = scene_picture == d->frame + 1;
    if (scene) __atomic_store_n(&warm_scene_ns, r10_now_ns(), __ATOMIC_RELAXED);
    if (!async_workers) return 0;
    const uint32_t missing = async.skipped + left_out.partners - skipped;
    skipped += missing;
    const uint64_t now = r10_now_ns();
    const int held = hold.held, fresh = hold.fresh;
    if (!r10_hold_picture(&hold, now, scene, missing != 0)) {
        if (held) {
            static uint32_t lines;
            if (lines++ < 400)
                R10_LOG("Vulkan: held %u pictures, %.0f ms, %u pipelines%s%s", pictures, (now - start) / 1e6, async.requests - requests,
                        fresh ? ", first of a scene" : "", missing ? "; shown with draws left out" : "");
        } else if (missing) {
            static uint32_t lines;
            if (lines++ < 200) R10_LOG("Vulkan: a picture was shown with %u draws left out: no time is left to hold it", missing);
        }
        return 0;
    }
    if (!held) { start = now; pictures = 0; requests = async.requests; }
    ++pictures;
    if (missing) async_drain(hold.left);
    return 1;
}

/* The render thread's own compile failed: 1 the first time. */
static int async_failed_first(retained_pipeline *slot)
{
    pthread_mutex_lock(&async.lock);
    int first = slot->state != 3;
    slot->state = 3;
    pthread_mutex_unlock(&async.lock);
    return first;
}

/* VK_NULL_HANDLE with *skip set: not ready, leave the draw out. Without *skip: compile on this thread. */
static VkPipeline async_request(uint64_t frame, retained_pipeline *slot, int moving, int *skip)
{
    if (async.frame != frame) { async.frame = frame; async.left_ns = (uint64_t)pipe_async_wait_us * 1000u; }
    pthread_mutex_lock(&async.lock);
    if (slot->state == 0) {
        if (async.count == ASYNC_QUEUE) { pthread_mutex_unlock(&async.lock); return VK_NULL_HANDLE; }
        if (moving && moving_wait.limit) {      /* before the walls: a picture may wait for it */
            async.head = (async.head + ASYNC_QUEUE - 1) % ASYNC_QUEUE;
            async.ring[async.head] = (uint16_t)(slot - retained);
            ++async.count;
        } else
        async.ring[(async.head + async.count++) % ASYNC_QUEUE] = (uint16_t)(slot - retained);
        slot->state = 1;
        ++async.requests;
        pthread_cond_signal(&async.work);
    }
    uint64_t start = r10_now_ns(), budget = async.left_ns;
    if (slot->state == 1 && moving && !hold.play) { const uint64_t more = r10_wait_left(&moving_wait, frame + 1, start); if (more > budget) budget = more; }
    if (slot->state == 1 && budget) {
        uint64_t deadline = start + budget;
        struct timespec until = { (time_t)(deadline / 1000000000ull), (long)(deadline % 1000000000ull) };
        pthread_mutex_unlock(&async.lock);
        void_machine_lend_begin();
        pthread_mutex_lock(&async.lock);
        while (slot->state == 1 && !pthread_cond_timedwait(&async.done, &async.lock, &until)) { }
        pthread_mutex_unlock(&async.lock);
        void_machine_lend_end();
        uint64_t spent = r10_now_ns() - start;
        async.left_ns = spent < async.left_ns ? async.left_ns - spent : 0;
        if (moving) r10_wait_spent(&moving_wait, spent);
        pthread_mutex_lock(&async.lock);
        if (slot->state == 2) ++async.in_time;
    }
    int state = slot->state;
    pthread_mutex_unlock(&async.lock);
    VkPipeline pipeline = __atomic_load_n(&slot->pipeline, __ATOMIC_ACQUIRE);
    if (!pipeline && state == 1) { *skip = 1; ++async.skipped; }
    static uint32_t logged;
    if (async.requests >= logged + 64) {
        logged = async.requests;
        R10_LOG("Vulkan: on-demand pipelines %u, ready in time %u, draws left out %u (base pass %u, lights %u, other %u; of moving meshes %u), %u more without their base pass; %.1f ms each",
                async.requests, async.in_time, async.skipped, left_out.base, left_out.light, left_out.other, left_out.moving, left_out.partners,
                async.compiled ? async.compile_ns / 1e6 / async.compiled : 0.0);
    }
    return pipeline;
}

static void warm_pipelines(void)
{
    /* Learning is paused too: without loading and preparing existing recipes we
     * cannot deduplicate against them and would fill the journal with repeats. */
    if (!pipe_warmup) { R10_LOG("Vulkan: warmup and learning disabled"); return; }
    /* r10_format_get lazily initializes a shared lookup table. Initialize it on
     * this thread before any warm worker can compile a vertex layout. */
    (void)r10_format_get(0);
    r10_warmup seed = {0};
    int have_seed = r10_shaderlib_warmup(&seed) && seed.pipeline_stride == sizeof(warm_pipeline);
    uint32_t seed_count = have_seed ? seed.pipeline_count : 0, local_count = 0;
    warm_pipeline *local = learned_open(&local_count);
    uint32_t total = seed_count + local_count;
    uint64_t start = r10_now_ns();
    warm.recipes = total ? malloc((size_t)total * sizeof *warm.recipes) : NULL;
    uint32_t invalid = 0, duplicate = 0;
    for (uint32_t i = 0; warm.recipes && i < total; ++i) {
        warm_pipeline *r = &warm.recipes[warm.count];
        if (i < seed_count) memcpy(r, seed.pipelines + (size_t)i * sizeof *r, sizeof *r);
        else *r = local[i - seed_count];
        if (!warm_recipe_prepare(r)) { ++invalid; continue; }
        canon_recipe(r);
        if (!recipe_remember(r)) { ++duplicate; continue; }
        ++warm.count;
    }
    R10_LOG("Vulkan: warmup seed %u learned %u accepted %u unsupported/invalid %u duplicate %u%s",
            seed_count, local_count, warm.count, invalid, duplicate, total && !warm.recipes ? " (allocation failed)" : "");
    free(local);
    r10_shaderlib_warmup_release();
    /* Keep every warmed handle. Without slots the workers destroyed what they made, and each first use compiled
     * again on the render thread (1-20 ms each: the [hitch] "link" stalls). */
    if (pipe_reuse && pipe_warmup) {
        uint32_t want = warm.recipes ? warm.count : 0;
        if (want > RETAINED_LIMIT - RETAINED_LIVE) want = RETAINED_LIMIT - RETAINED_LIVE;
        retained = calloc(want + RETAINED_LIVE, sizeof *retained);
        retained_capacity = retained ? want + RETAINED_LIVE : 0;
        for (uint32_t i = 0; retained && i < want; ++i)
            retained_add(&warm.recipes[i], r10_shaderlib_by_hash(warm.recipes[i].vs, 1), r10_shaderlib_by_hash(warm.recipes[i].ps, 0));
        async_start();
    }
    if (!pipe_warmup || !warm.count) {
        R10_LOG("Vulkan: warmed 0/%u pipelines in the background in %.1f ms (0 workers)%s",
                warm.count, (r10_now_ns() - start) / 1e6, pipe_warmup ? "" : ", disabled");
        free(warm.recipes); warm.recipes = NULL; warm.count = 0; return;
    }
    const long cpus = sysconf(_SC_NPROCESSORS_CONF);
    uint32_t workers = cpus >= 8 ? WARM_WORKERS_MAX : cpus >= 6 ? 4 : WARM_WORKERS_PLAY;
    const char *env = getenv("BIOSHOCK_R10_WARM_THREADS");
    if (env && *env) workers = (uint32_t)atoi(env);
    if (workers > WARM_WORKERS_MAX) workers = WARM_WORKERS_MAX;
    if (!workers) {   /* QA: the render thread makes the list at startup, as before (4 s at most) */
        uint32_t ready = 0;
        for (uint32_t i = 0; i < warm.count && r10_now_ns() - start < 4000000000ull; ++i)
            ready += (uint32_t)warm_recipe_make(&warm.recipes[i], &passes, 0);
        R10_LOG("Vulkan: warmed %u/%u pipelines during startup in %.1f ms", ready, warm.count, (r10_now_ns() - start) / 1e6);
        free(warm.recipes);
        warm.recipes = NULL;
        return;
    }
    warm.start_ns = start;
    __atomic_store_n(&warm_processed, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&warm_menu, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&warm_total, warm.count, __ATOMIC_RELAXED);
    __atomic_store_n(&warm_running, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&warm.refs, 1, __ATOMIC_RELEASE);   /* this thread's, dropped after the last create */
    uint32_t started = 0;
    for (uint32_t i = 0; i < workers; ++i) {
        __atomic_add_fetch(&warm.refs, 1, __ATOMIC_ACQ_REL);
        if (!pthread_create(&warm.threads[started], NULL, warm_worker, (void *)(intptr_t)started)) ++started;
        else __atomic_sub_fetch(&warm.refs, 1, __ATOMIC_ACQ_REL);
    }
    __atomic_store_n(&warm.workers, started, __ATOMIC_RELEASE);
    R10_LOG("Vulkan: warming %u of %u recorded pipelines in the background (%u workers)", warm.count, total, started);
    warm_release();
}

/* Shutdown: the workers finish the pipeline they are making; the cache is saved after them. */
static void warm_stop(void)
{
    __atomic_store_n(&warm_running, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&warm.stop, 1, __ATOMIC_RELEASE);
    for (uint32_t i = 0; i < warm.workers; ++i) pthread_join(warm.threads[i], NULL);
    memset(&warm, 0, sizeof warm);
}


/* ------------------------------------------------------------------ draws */
static VkDescriptorSet allocate_set(VkDescriptorSetLayout layout)
{
    vk_frame *f = &frames[frame_index];
    for (;;) {
        if (f->dpool_next == f->dpool_count) {
            if (f->dpool_count == 64) { R10_LOG("Vulkan: descriptor pools exhausted"); return VK_NULL_HANDLE; }
            /* COMBINED_IMAGE_SAMPLER: the present pass's set comes from these pools as well. */
            VkDescriptorPoolSize sizes[6] = { { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 4096 }, { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2048 },
                                              { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 8192 }, { VK_DESCRIPTOR_TYPE_SAMPLER, 8192 },
                                              { VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 256 }, { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 64 } };
            VkDescriptorPoolCreateInfo ci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 2048, 6, sizes };
            if (vkCreateDescriptorPool(device, &ci, NULL, &f->dpools[f->dpool_count]) != VK_SUCCESS) return VK_NULL_HANDLE;
            ++f->dpool_count;
        }
        VkDescriptorSetAllocateInfo ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, f->dpools[f->dpool_next], 1, &layout };
        VkDescriptorSet set;
        VkResult r = vkAllocateDescriptorSets(device, &ai, &set);
        if (r == VK_SUCCESS) return set;
        ++f->dpool_next;
    }
}

static int srgb_wanted(void) { return !void_bioshock_srgb_textures || void_bioshock_srgb_textures(); }

/* Keep logical byte zero for Vulkan's vertex/index addressing (including SV_VertexID).
 * Reserve only through the consumed high byte, rounded for NO_OVERWRITE append headroom.
 * This deliberately avoids rebasing indices or changing the guest's base vertex. */
static uint32_t stream_capacity(r10_resource *r, uint32_t hi)
{
    uint64_t size = ((uint64_t)hi + 65535) & ~65535ull;
    if (size > r->desc.width) size = r->desc.width;
    return size ? (uint32_t)size : 4;
}

/* r10_shadow_claim: ring memory for bytes that a host worker writes. Never waits for room: without it the draws copy as usual. */
int r10_vk_claim(r10_resource *r, r10_claim *c, uint32_t bytes)
{
    const vk_buffer *b = buf(r);
    const vk_chunk *ring = frames[frame_index].ring;
    if (!b || b->data || b->buffer) return 0;
    vk_slice s;
    if (!ring || ring->used > ring->size / 2 || bytes > ring->size / 4 || !ring_alloc(bytes, 256, &s)) return 1;
    c->buffer = (uint64_t)s.buffer; c->offset = s.offset; c->map = s.map; c->epoch = upload_epoch;
    ring_claimed = 1;
    return 1;
}
/* [lo, hi) of a buffer bound from `base` on, when a worker writes all of it into the ring: bound without a copy, complete at the submit */
static int stream_claimed(const r10_resource *r, uint32_t base, uint32_t lo, uint32_t hi, vk_slice *out)
{
    static uint32_t last;
    for (uint32_t i = 0; i < R10_CLAIMS; ++i) {
        const uint32_t at = (last + i) % R10_CLAIMS;
        const r10_claim *c = &r10_claims[at];
        if (c->r != r || !c->map || c->epoch != upload_epoch || lo < c->lo || hi > c->hi || base < c->lo || lo >= hi) continue;
        last = at;
        *out = (vk_slice){ (VkBuffer)c->buffer, c->offset - c->lo, c->map - c->lo };
        return 1;
    }
    return 0;
}

static int stream_buffer(r10_resource *r, uint32_t base, uint32_t lo, uint32_t hi, vk_slice *out)
{
    vk_buffer *b = buf(r);
    upload_note_map(r, b);
    if (hi > r->desc.width) hi = r->desc.width;
    if (lo >= hi) lo = hi = 0;
    if (__builtin_expect(r->pending != 0, 0)) {
        if (stream_claimed(r, base, lo, hi, out)) return 1;
        const int has = b->slice_frame == upload_epoch && b->slice_hi > b->slice_lo;    /* the copy below also fills the gap to the slice */
        r10_shadow_finish(r, has && b->slice_lo < lo ? b->slice_lo : lo, has && b->slice_hi > hi ? b->slice_hi : hi, 0);
    }
    const uint8_t *src = r->shadow ? (const uint8_t *)GPTR(r->shadow) : r->host_copy;
    int valid = b->slice_frame == upload_epoch && b->slice.buffer;
    int changed = b->slice_write_serial != r->write_serial || b->slice_update_serial != b->update_serial;
    /* D3D's NO_OVERWRITE promise allows append without renaming or copying old contents.
     * Defend against engines rewriting an already consumed span: retain earlier draw snapshots. */
    int append = r->map_type == D3D10_MAP_WRITE_NO_OVERWRITE;
    uint32_t ol = lo > b->slice_lo ? lo : b->slice_lo;
    uint32_t oh = hi < b->slice_hi ? hi : b->slice_hi;
    int overlap_changed = valid && changed && src && oh > ol &&
                          memcmp(b->slice.map + ol, src + ol, oh - ol);
    if (!valid || hi > b->slice_capacity || overlap_changed || b->slice_discards != r->discards ||
        (b->slice_version != r->version && !append)) {
        b->slice_capacity = stream_capacity(r, hi);
        if (!ring_alloc(b->slice_capacity, 256, &b->slice)) return 0;
        b->slice_frame = upload_epoch;
        b->slice_lo = b->slice_hi = 0;
    }
    b->slice_version = r->version;
    b->slice_discards = r->discards;
    b->slice_write_serial = r->write_serial;
    b->slice_update_serial = b->update_serial;
    b->slice_submit = submit_serial;
    if (src && hi > lo) {
        uint32_t copied = 0;
        if (b->slice_hi <= b->slice_lo) {
            memcpy(b->slice.map + lo, src + lo, hi - lo);
            copied = hi - lo; b->slice_lo = lo; b->slice_hi = hi;
        } else {
            if (lo < b->slice_lo) {
                memcpy(b->slice.map + lo, src + lo, b->slice_lo - lo);
                copied += b->slice_lo - lo; b->slice_lo = lo;
            }
            if (hi > b->slice_hi) {
                memcpy(b->slice.map + b->slice_hi, src + b->slice_hi, hi - b->slice_hi);
                copied += hi - b->slice_hi; b->slice_hi = hi;
            }
        }
        upload_copied += copied;
        r10_dev->stats.uploads_kb += copied >> 10;
    }
    *out = b->slice;
    return 1;
}

/* BIOSHOCK_R10_CONSTANTS: 0 every version of a constant buffer is copied whole into the ring, 1 (default) only up to the last register the
 * shader of the draw reads; a later draw with the same version and a shader that reads further adds what is missing behind it. The
 * draws before do not read that part, and the ring is only submitted later. 2: as 1, and what was not copied is filled with NaN: a shader
 * that read it after all would show. */
static int part_constants = -1;
static uint64_t constants_whole, constants_copied;
static int cb_slice(r10_resource *cb, const r10_shader *reader, uint32_t slot, vk_slice *out)
{
    vk_buffer *b = buf(cb);
    upload_note_map(cb, b);
    const uint8_t *data = b->data ? b->data : r10_buffer_shadow(cb);
    if (!data) return 0;
    uint64_t version = b->data ? b->data_version : cb->version;
    if (b->cb_version != version || b->cb_frame != upload_epoch || !b->cb_slice.buffer) {
        if (!ring_alloc(cb->desc.width, (uint32_t)gpu_props.limits.minUniformBufferOffsetAlignment, &b->cb_slice)) return 0;
        b->cb_version = version;
        b->cb_frame = upload_epoch;
        b->cb_filled = 0;
        constants_whole += cb->desc.width;
    }
    if (b->cb_filled < cb->desc.width) {
        uint32_t need = cb->desc.width;
        if (__builtin_expect(part_constants < 0, 0)) {
            part_constants = dl_diag() ? 0 : r10_env_int("BIOSHOCK_R10_CONSTANTS", 1, 0, 2);
            R10_LOG("Vulkan: BIOSHOCK_R10_CONSTANTS=%d", part_constants);
        }
        if (part_constants && !slot) {
            vk_shader *vs = (vk_shader *)reader->be;
            uint32_t reads = vs->cb0_bytes;
            if (!reads) {
                const uint16_t *registers = cb0_registers_of(reader->lib);
                if (registers) vs->cb0_bytes = reads = 16u * __atomic_load_n(registers, __ATOMIC_RELAXED);
            }
            if (reads && reads < need) need = reads;
        }
        if (b->cb_filled < need) {
            memcpy(b->cb_slice.map + b->cb_filled, data + b->cb_filled, need - b->cb_filled);
            upload_copied += need - b->cb_filled;
            constants_copied += need - b->cb_filled;
            if (part_constants == 2 && !b->cb_filled) memset(b->cb_slice.map + need, 0xFF, cb->desc.width - need);
            b->cb_filled = need;
        }
    }
    *out = b->cb_slice;
    return 1;
}

static void prepare_srv(r10_view *v)
{
    if (!v) return;
    vk_image *im = img(v->res);
    if (!im || !im->image) return;
    keep_depth_copy(im->image);
    pending_flush_resource(v->res);
    if (im->layout != read_layout(im)) {
        if (image_in_pass(im)) {
            static unsigned logged;
            if (logged++ < 8) R10_LOG("Vulkan: a shader reads a target of the current pass (%s)", v->fmt->name);
            return;
        }
        end_pass();
        transition(cmd, im, read_layout(im));
    }
    im->gpu_use = submit_serial;
}

/* Mode 2, after a draw's textures were prepared: the same question as keep_depth_copy answers, asked of the engine's bindings. */
static void depth_copy_watch(const r10_stage_state *vs, const r10_stage_state *ps, const vk_binding *bindings, uint32_t count)
{
    for (uint32_t k = 0; k < depth_copy_count; ++k) {
        if (!depth_copy[k].watched) continue;
        for (uint32_t i = 0; i < 2 * R10_SRV_SLOTS; ++i) {
            uint32_t slot = i % R10_SRV_SLOTS, stage = i >= R10_SRV_SLOTS, used = 0;
            const r10_view *v = (stage ? vs : ps)->srv[slot];
            const vk_image *im = v ? img(v->res) : NULL;
            if (!im || im->image != depth_copy[k].watched) continue;
            for (uint32_t b = 0; b < count; ++b)
                used |= bindings[b].type == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE && bindings[b].slot == slot && !bindings[b].stage == !stage;
            if (used) ++depth_copy[k].reads; else ++depth_copy[k].bound;
        }
    }
}

/* The pipeline vk_draw last bound in command buffer bound_cmd (other passes reset it). */
static VkPipeline bound;
/* What the last vkCmdBindDescriptorSets of bound_cmd bound (draw_cache). */
static struct { VkDescriptorSet set; VkPipelineLayout layout; uint32_t count, offsets[96]; } bound_sets;
/* Vertex and index buffer bindings of bound_cmd: they outlive pipeline binds and render passes, so a draw
 * that uses the same buffer and offset as the one before skips the call (vkCmdBindVertexBuffers and
 * vkCmdBindIndexBuffer were 1.4 % of the game thread on the Adreno 618, most of them repeats). */
static VkBuffer bound_vb[R10_VB_SLOTS], bound_ib;
static VkDeviceSize bound_vb_at[R10_VB_SLOTS], bound_ib_at;
static int bound_ib_type = -1;

/* The shader resources of the draw before, for the next one (draw_cache). */
static struct { uint64_t program; uint32_t epoch; int srgb; vk_set_ref set; } draw_last;

/* The descriptor set of a draw from the cache, bound with its dynamic offsets.  keep: program and resources are those
 * of the draw before; they are looked at again only if an image changed since (image_epoch). */
static int bind_cached(r10_device *d, vk_program *p, int srgb, int keep)
{
    r10_state *st = &d->st;
    uint64_t key[1 + 2 * 96];
    uint32_t offsets[96], noffsets = 0, words = 1;
    VkDescriptorBufferInfo binfo[96];
    VkDescriptorImageInfo iinfo[96];
    key[0] = p->id;
    for (uint32_t i = 0; i < p->ubo_count; ++i) {
        const vk_binding *bd = &p->bindings[p->order[i]];
        r10_stage_state *stage = bd->stage ? &st->vs : &st->ps;
        r10_shader *shader = bd->stage ? p->vs : p->ps;
        vk_slice s = { dummy_ubo, 0, NULL };
        VkDeviceSize range = 65536;
        if (bd->slot == 14 && shader->lib->icb_size) { s.buffer = ((vk_shader *)shader->be)->icb; range = shader->lib->icb_size; }
        else if (bd->slot < R10_CB_SLOTS && stage->cb[bd->slot] && cb_slice(stage->cb[bd->slot], shader, bd->slot, &s)) range = stage->cb[bd->slot]->desc.width;
        if (range > gpu_props.limits.maxUniformBufferRange) range = gpu_props.limits.maxUniformBufferRange;
        int dynamic = bd->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        if (dynamic) offsets[noffsets++] = s.offset;
        binfo[i] = (VkDescriptorBufferInfo){ s.buffer, dynamic ? 0 : s.offset, range };
        key[words++] = (uint64_t)s.buffer;
        key[words++] = (uint64_t)range << 32 | (dynamic ? 0xFFFFFFFFu : s.offset);
    }
    const vk_set_entry *e = NULL, *kept = keep && draw_last.epoch == image_epoch ? set_ref(draw_last.set) : NULL;
    if (kept) for (uint32_t i = 1; i < words; ++i) if (kept->key[i] != key[i]) { kept = NULL; break; }
    if (kept) ++set_stats.same;
    if (kept && draw_cache != 2) e = kept;
    else {
        for (uint32_t i = p->ubo_count; i < p->order_count; ++i) {
            const vk_binding *bd = &p->bindings[p->order[i]];
            r10_stage_state *stage = bd->stage ? &st->vs : &st->ps;
            if (bd->type == VK_DESCRIPTOR_TYPE_SAMPLER) {
                r10_state_object *smp = bd->slot < R10_SAMPLER_SLOTS ? stage->sampler[bd->slot] : NULL;
                if (smp && !smp->be) smp = NULL;
                iinfo[i] = (VkDescriptorImageInfo){ smp ? ((vk_sampler *)smp->be)->sampler : dummy_sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED };
                key[words++] = smp ? smp->obj.id : 0;
                continue;
            }
            r10_view *v = bd->slot < R10_SRV_SLOTS ? stage->srv[bd->slot] : NULL;
            vk_view *bv = view_current(v);
            vk_image *im = v ? img(v->res) : NULL;
            int unorm = bv && !srgb && bv->view_unorm;
            VkImageView view = bv ? unorm ? bv->view_unorm : bv->view : VK_NULL_HANDLE;
            VkImageLayout layout = im ? read_layout(im) : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            if (view && bv->type != (VkImageViewType)bd->view_type) {
                static unsigned logged;
                if (logged++ < 8) R10_LOG("Vulkan: view type %d bound where the shader declares %u", bv->type, bd->view_type);
                view = VK_NULL_HANDLE;
            }
            if (view && im->layout != layout) {   /* a target of this pass */
                static unsigned logged;
                if (logged++ < 8) R10_LOG("Vulkan: %s texture %ux%u in layout %d is not readable here", v->fmt->name, v->res->desc.width,
                                          v->res->desc.height, im->layout);
                view = VK_NULL_HANDLE;
            }
            if (view) key[words++] = v->obj.id << 24 | (uint64_t)(bv->generation & 0x7FFFFF) << 1 | (uint64_t)unorm;
            else {   /* what stands in for it depends on the binding only */
                view = dummy_view[bd->view_type < 8 ? bd->view_type : 1] ? dummy_view[bd->view_type < 8 ? bd->view_type : 1] : dummy_view[1];
                layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                key[words++] = 0;
            }
            iinfo[i] = (VkDescriptorImageInfo){ VK_NULL_HANDLE, view, layout };
        }
        uint64_t check = 0;
        if (draw_cache == 2)
            for (uint32_t i = 0; i < p->order_count; ++i) {
                if (i < p->ubo_count) check = set_mix(set_mix(set_mix(check, (uint64_t)binfo[i].buffer), binfo[i].offset), binfo[i].range);
                else check = set_mix(set_mix(set_mix(check, (uint64_t)iinfo[i].sampler), (uint64_t)iinfo[i].imageView), (uint64_t)iinfo[i].imageLayout);
            }
        e = set_ref(p->set_ref);
        if (e && set_matches(e, key, words)) ++set_stats.last;
        else {
            uint64_t h = set_hash(key, words);
            e = set_find(key, words, h);
            if (e) { ++set_stats.found; r10_note(&set_table[h & (SET_BUCKETS - 1)]); }
        }
        if (draw_cache == 2) {
            const char *what = kept && kept != e ? "the kept set is another one" : e && e->check != check ? "the set holds other handles" : NULL;
            if (what) {
                if (set_stats.differ++ < 32) R10_LOG("Vulkan: DRAW CACHE draw %u: %s", d->stats.draws, what);
                if (e && e->check != check) e = NULL;
            }
        }
        if (!e) {
            vk_set_entry *made = set_make(p->set_layout, key, words, set_hash(key, words));
            if (!made) return 0;
            made->check = check;
            VkWriteDescriptorSet writes[96];
            for (uint32_t i = 0; i < p->order_count; ++i) {
                const vk_binding *bd = &p->bindings[p->order[i]];
                writes[i] = (VkWriteDescriptorSet){ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, made->set, bd->binding, 0, 1, (VkDescriptorType)bd->type,
                                                    i < p->ubo_count ? NULL : &iinfo[i], i < p->ubo_count ? &binfo[i] : NULL, NULL };
            }
            if (p->order_count) vkUpdateDescriptorSets(device, p->order_count, writes, 0, NULL);
            ++d->stats.sets; d->stats.set_writes += p->order_count;
            e = made;
        }
        r10_note(e); r10_note(&e->key[words < 6 ? words : 6]);
        if (words > 14) r10_note(&e->key[14]);
        p->set_ref = (vk_set_ref){ e, e->gen };
    }
    draw_last.program = p->id;
    draw_last.epoch = image_epoch;
    draw_last.srgb = srgb;
    draw_last.set = (vk_set_ref){ e, e->gen };
    if (bound_sets.set == e->set && bound_sets.layout == p->layout && bound_sets.count == noffsets &&
        !memcmp(bound_sets.offsets, offsets, noffsets * sizeof *offsets)) return 1;
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p->layout, 0, 1, &e->set, noffsets, offsets);
    ++set_stats.binds;
    bound_sets.set = e->set;
    bound_sets.layout = p->layout;
    bound_sets.count = noffsets;
    memcpy(bound_sets.offsets, offsets, noffsets * sizeof *offsets);
    return 1;
}

static const uint8_t *vk_stream_visible(r10_device *d, const r10_draw *dr, int slot)
{
    (void)dr;
    r10_resource *r = slot < 0 ? d->st.ib : d->st.vb[slot].buf;
    VkBuffer handle = slot < 0 ? bound_ib : bound_vb[slot];
    VkDeviceSize at = slot < 0 ? bound_ib_at : bound_vb_at[slot];
    uint32_t offset = slot < 0 ? d->st.ib_offset : d->st.vb[slot].offset;
    if (at < offset) return NULL;
    at -= offset;
    vk_buffer *b = buf(r);
    if (b->buffer && handle == b->buffer) return at == 0 ? b->mem.map : NULL;
    /* Two aliased slots may have bound different slices if one needed a refresh after a partial submit. */
    for (vk_chunk *c = frames[frame_index].ring; c; c = c->next)
        if (handle == c->buffer && at <= c->size && b->slice_capacity <= c->size - at) return c->mem.map + at;
    return NULL;
}

/* Optional pre-draw HDR snapshot: coherent staging, completed before the candidate draw is recorded. */
static VkBuffer dl_rt_buffer;
static vk_alloc dl_rt_mem;
static uint8_t *dl_rt_copy;
static uint32_t dl_rt_capacity, dl_rt_bytes, dl_rt_header[12];
static uint64_t dl_rt_attempt = UINT64_MAX;
static void dl_rt_dump(void)
{
    if (!dl_rt_copy || !dl_rt_bytes) return;
    char path[1200];
    snprintf(path, sizeof path, "%s/w29-vk-rt.bin", void_data_dir() ? void_data_dir() : ".");
    FILE *out = fopen(path, "wb");
    if (out) {
        fwrite(dl_rt_header, sizeof dl_rt_header, 1, out); fwrite(dl_rt_copy, 1, dl_rt_bytes, out); fclose(out);
        R10_LOG("VK_DL HDR snapshot frame=%u nan=%u inf=%u saved: %s", dl_rt_header[4], dl_rt_header[9], dl_rt_header[10], path);
    }
}
static int dl_rt_probe(r10_device *d, r10_shader *ps)
{
    static const char *hashes;
    static int initialized, mali_store_boundary;
    if (!initialized) {
        const char *driver = getenv("BIOSHOCK_VULKAN_DRIVER");
        /* Pixel 10a stock ICD: accumulated impact decals can hang a geometry job.
         * A transfer read and completed submission before the first decal material
         * each frame avoids the observed hang without dropping geometry. Restrict
         * this workaround to the tested ICD; its internal failure is not known. */
        mali_store_boundary = gpu_props.vendorID == 0x13b5 && gpu_props.deviceID == 0xb8a20000 &&
                              gpu_props.driverVersion == 0x0e001000 && (!driver || !strcmp(driver, "system"));
        if (mali_store_boundary) R10_LOG("Vulkan: Pixel Mali HDR store boundary enabled (stock driver 0E001000)");
        hashes = dl_diag() ? getenv("BIOSHOCK_VK_DL_RT_PROBE") : NULL;
        if (!hashes && mali_store_boundary) hashes = "77f9d801c692e279";
        initialized = 1;
    }
    if (!dl_diag() && !mali_store_boundary) return 0;
    if (dl_rt_attempt == d->frame || !dl_hash_list(hashes, ps && ps->lib ? ps->lib->hash : 0)) return 0;
    dl_rt_attempt = d->frame;
    r10_view *target = d->st.rtv_count ? d->st.rtv[0] : NULL;
    vk_view *view = target ? view_current(target) : NULL;
    vk_image *im = target ? img(target->res) : NULL;
    int mode = dl_diag() ? r10_env_int("BIOSHOCK_VK_DL_RT_TEXEL", mali_store_boundary ? 1 : 0, 0, 2) : 1;
    int tiny = mode == 1;
    if (!view || !im || !im->image || (!tiny && im->format != VK_FORMAT_B10G11R11_UFLOAT_PACK32) || im->layout == VK_IMAGE_LAYOUT_UNDEFINED) return 0;
    VkExtent2D extent = cur.active && cur.rtv_count && cur.rtv[0] == target ? (VkExtent2D){ cur.width, cur.height } : render_extent(view->width, view->height);
    if (tiny) extent = (VkExtent2D){ 1, 1 };
    /* Sixteen bytes cover one texel of every uncompressed renderer color format. */
    uint64_t size = tiny ? 16 : (uint64_t)extent.width * extent.height * 4;
    if (!size || size > (16u << 20)) return 0;
    uint32_t bytes = (uint32_t)size;
    if (dl_rt_capacity < bytes) {
        uint8_t *copy = realloc(dl_rt_copy, bytes);
        if (!copy) return 0;
        dl_rt_copy = copy;
        if (dl_rt_buffer) { vkDestroyBuffer(device, dl_rt_buffer, NULL); dl_rt_buffer = VK_NULL_HANDLE; mem_free(&dl_rt_mem); }
        dl_rt_capacity = 0;
        memset(&dl_rt_mem, 0, sizeof dl_rt_mem);
        VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
        if (vkCreateBuffer(device, &bi, NULL, &dl_rt_buffer) != VK_SUCCESS) { dl_rt_buffer = VK_NULL_HANDLE; return 0; }
        VkMemoryRequirements req; vkGetBufferMemoryRequirements(device, dl_rt_buffer, &req);
        if (!mem_alloc_in(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 1, MK_STAGING, 1, &dl_rt_mem) ||
            vkBindBufferMemory(device, dl_rt_buffer, dl_rt_mem.block->memory, dl_rt_mem.offset) != VK_SUCCESS) {
            vkDestroyBuffer(device, dl_rt_buffer, NULL); dl_rt_buffer = VK_NULL_HANDLE;
            if (dl_rt_mem.block) mem_free(&dl_rt_mem);
            memset(&dl_rt_mem, 0, sizeof dl_rt_mem); return 0;
        }
        dl_rt_capacity = bytes;
    }
    end_pass();
    pending_flush_resource(target->res);
    VkImageLayout before = im->layout;
    transition(cmd, im, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy region = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { extent.width, extent.height, 1 } };
    vkCmdCopyImageToBuffer(cmd, im->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dl_rt_buffer, 1, &region);
    transition(cmd, im, before);
    VkMemoryBarrier host = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0, NULL, 0, NULL);
    im->gpu_use = submit_serial;
    uint64_t serial = submit_serial;
    submit_partial(); wait_serial(serial);
    if (mode != 2) memcpy(dl_rt_copy, dl_rt_mem.map, bytes);
    uint32_t nan = 0, inf = 0;
    const uint32_t *pixels = (const uint32_t *)dl_rt_copy;
    for (uint32_t i = 0; mode == 0 && i < bytes / 4; ++i) {
        uint32_t p = pixels[i], r = p & 2047, g = (p >> 11) & 2047, b = p >> 22;
        if ((r >> 6) == 31) { if (r & 63) ++nan; else ++inf; }
        if ((g >> 6) == 31) { if (g & 63) ++nan; else ++inf; }
        if ((b >> 5) == 31) { if (b & 31) ++nan; else ++inf; }
    }
    dl_rt_bytes = mode == 2 ? 0 : bytes;
    uint32_t header[12] = { 0x39325452, extent.width, extent.height, im->format, (uint32_t)d->frame, (uint32_t)(d->frame >> 32),
        (uint32_t)serial, (uint32_t)(serial >> 32), d->stats.draws, nan, inf, bytes };
    memcpy(dl_rt_header, header, sizeof header);
    static uint64_t report;
    uint64_t now = r10_now_ns();
    if (dl_diag() && now - report > 5000000000ull) {
        R10_LOG("VK_DL HDR pre-draw frame=%llu draw=%u size=%ux%u nan=%u inf=%u scan=%d", (unsigned long long)d->frame, d->stats.draws, extent.width, extent.height, nan, inf, mode == 0);
        report = now;
    }
    return 1;
}

/* Optional bounded input snapshots for the selected VS/PS hashes; no device readbacks. */
#define DL_INPUT_COUNT 128u
#define DL_INPUT_BYTES (256u << 10)
typedef struct dl_input { uint8_t *data; uint32_t used; } dl_input;
static dl_input dl_inputs[DL_INPUT_COUNT];
static uint32_t dl_input_next;
static void dl_input_block(dl_input *rec, uint32_t kind, uint32_t stage, uint32_t slot, uint32_t offset, const void *data, uint32_t bytes)
{
    uint32_t header[5] = { kind, stage, slot, offset, bytes };
    if (!data || bytes > DL_INPUT_BYTES - rec->used || sizeof header > DL_INPUT_BYTES - rec->used - bytes) return;
    memcpy(rec->data + rec->used, header, sizeof header); rec->used += sizeof header;
    memcpy(rec->data + rec->used, data, bytes); rec->used += bytes;
}
static void dl_capture(r10_device *d, const r10_draw *dr, const vk_program *p)
{
    static const char *hashes;
    static int initialized;
    if (!dl_diag()) return;
    if (!initialized) { hashes = getenv("BIOSHOCK_VK_DL_CAPTURE"); initialized = 1; }
    if (!hashes || !*hashes) return;
    r10_state *st = &d->st;
    if (!dl_hash_list(hashes, st->vs.shader && st->vs.shader->lib ? st->vs.shader->lib->hash : 0) &&
        !dl_hash_list(hashes, st->ps.shader && st->ps.shader->lib ? st->ps.shader->lib->hash : 0)) return;
    dl_input *rec = &dl_inputs[dl_input_next++ % DL_INPUT_COUNT];
    if (!rec->data) rec->data = malloc(DL_INPUT_BYTES);
    if (!rec->data) { rec->used = 0; return; }
    uint32_t header[8] = { 0x32394c44, 0, (uint32_t)submit_serial, (uint32_t)(submit_serial >> 32),
        (uint32_t)d->frame, (uint32_t)(d->frame >> 32), d->stats.draws, 0 };
    memcpy(rec->data, header, sizeof header); rec->used = sizeof header;
    dl_input_block(rec, 1, 0, 0, 0, dr, sizeof *dr);
    dl_input_block(rec, 2, 0, 0, 0, &st->viewport[0], sizeof st->viewport[0]);
    dl_input_block(rec, 3, 0, 0, 0, &st->scissor[0], sizeof st->scissor[0]);
    dl_input_block(rec, 4, 0, 0, 0, st->blend ? &st->blend->d.blend : &default_blend, sizeof default_blend);
    dl_input_block(rec, 5, 0, 0, 0, st->depth ? &st->depth->d.depth : &default_depth, sizeof default_depth);
    dl_input_block(rec, 17, 0, 0, 0, st->raster ? &st->raster->d.raster : &default_raster, sizeof default_raster);
    if (st->layout) dl_input_block(rec, 6, 0, 0, 0, st->layout->el, st->layout->count * sizeof st->layout->el[0]);
    for (uint32_t i = 0; i < p->binding_count; ++i) {
        const vk_binding *bd = &p->bindings[i];
        r10_stage_state *stage = bd->stage ? &st->vs : &st->ps;
        if ((bd->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC || bd->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) && bd->slot < R10_CB_SLOTS) {
            r10_resource *cb = stage->cb[bd->slot];
            if (!cb) continue;
            vk_buffer *b = buf(cb);
            const uint8_t *data = b->data ? b->data : r10_buffer_shadow(cb);
            uint32_t bytes = cb->desc.width < 65536 ? cb->desc.width : 65536;
            dl_input_block(rec, 10, bd->stage, bd->slot, 0, data, bytes);
            if (b->cb_frame == upload_epoch) dl_input_block(rec, 11, bd->stage, bd->slot, 0, b->cb_slice.map, bytes);
        } else if (bd->type == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE && bd->slot < R10_SRV_SLOTS) {
            r10_view *v = stage->srv[bd->slot];
            if (!v) continue;
            vk_image *im = img(v->res);
            uint32_t info[] = { v->res->desc.width, v->res->desc.height, v->res->desc.depth, v->res->desc.mips,
                v->res->desc.layers, v->res->desc.format, im ? (uint32_t)im->format : 0, im ? (uint32_t)im->layout : 0, 1 };
            dl_input_block(rec, 14, bd->stage, bd->slot, 0, info, sizeof info);
        } else if (bd->type == VK_DESCRIPTOR_TYPE_SAMPLER && bd->slot < R10_SAMPLER_SLOTS && stage->sampler[bd->slot]) {
            dl_input_block(rec, 15, bd->stage, bd->slot, 0, &stage->sampler[bd->slot]->d.sampler, sizeof(r10_sampler_desc));
        }
    }
    for (uint32_t slot = 0; st->layout && slot < R10_VB_SLOTS; ++slot) {
        r10_resource *r = st->vb[slot].buf;
        if (!r || !(st->layout->slot_mask & (1u << slot))) continue;
        uint32_t lo, hi;
        r10_stream_vertex_range(d, dr, slot, 0, &lo, &hi);
        if (hi > r->desc.width) hi = r->desc.width;
        if (hi > lo + 65536ull) hi = lo + 65536;
        uint32_t info[] = { r->desc.width, st->vb[slot].stride, st->vb[slot].offset, lo, hi };
        dl_input_block(rec, 16, 0, slot, 0, info, sizeof info);
        const uint8_t *data = vk_stream_visible(d, dr, slot);
        if (data && hi > lo) dl_input_block(rec, 12, 0, slot, lo, data + lo, hi - lo);
    }
    if (dr->indexed && st->ib) {
        uint64_t lo = st->ib_offset + (uint64_t)dr->first * (st->ib_format == 42 ? 4 : 2);
        uint64_t hi = lo + (uint64_t)dr->count * (st->ib_format == 42 ? 4 : 2);
        if (hi > st->ib->desc.width) hi = st->ib->desc.width;
        if (hi > lo + 65536) hi = lo + 65536;
        const uint8_t *data = vk_stream_visible(d, dr, -1);
        if (data && hi > lo) dl_input_block(rec, 13, st->ib_format, 0, lo, data + lo, hi - lo);
    }
    memcpy(rec->data + 4, &rec->used, 4);
}
static void dl_inputs_dump(void)
{
    if (!dl_input_next) return;
    char path[1200];
    snprintf(path, sizeof path, "%s/w29-vk-inputs.bin", void_data_dir() ? void_data_dir() : ".");
    FILE *out = fopen(path, "wb");
    if (!out) return;
    uint32_t n = dl_input_next < DL_INPUT_COUNT ? dl_input_next : DL_INPUT_COUNT;
    for (uint32_t i = 0; i < n; ++i) {
        dl_input *rec = &dl_inputs[(dl_input_next - n + i) % DL_INPUT_COUNT];
        if (rec->used) fwrite(rec->data, 1, rec->used, out);
    }
    fclose(out);
    R10_LOG("VK_DL input snapshots=%u saved: %s", n, path);
}

static void probe_draw(r10_device *d);
static void probe_report(void);
static VkBuffer probe_vb, probe_ib;
static VkDeviceSize probe_vb_at, probe_ib_at;
static uint32_t probe_vb_stride, probe_ib_size;

/* QA (<data>/r10-trace-now holding "dump"): the traced frame's draws into <data>/r10-dump.bin - both $Globals, every
 * bound PS texture (its mips up to 128 texels once) and the first target after the draw, every fourth texel. */
int r10_trace_dump;
static FILE *dump_file;
static uint64_t dump_seen[1024];
static uint32_t dump_seen_count;
static uint8_t *dump_read(r10_resource *r, uint32_t sub, uint32_t *w, uint32_t *h, uint32_t *texel)
{
    vk_image *im = img(r);
    if (!im || !im->image || im->lazy || im->depth_kind || im->decoded || r->desc.samples > 1 || sub >= r->subresources) return NULL;
    uint32_t ld;
    r10_subresource_size(r, sub, w, h, &ld);
    uint32_t block = r->fmt->block ? r->fmt->block : 1;
    *texel = im->format == VK_FORMAT_R16G16B16A16_SFLOAT ? 8 : r->fmt->bytes;
    VkDeviceSize bytes = (VkDeviceSize)((*w + block - 1) / block) * ((*h + block - 1) / block) * *texel;
    VkBuffer buffer = VK_NULL_HANDLE;
    vk_alloc mem = { 0 };
    VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                              VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
    if (vkCreateBuffer(device, &bi, NULL, &buffer) != VK_SUCCESS) return NULL;
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(device, buffer, &req);
    if (!mem_alloc(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 1, MK_STAGING, &mem)) {
        vkDestroyBuffer(device, buffer, NULL);
        return NULL;
    }
    vkBindBufferMemory(device, buffer, mem.block->memory, mem.offset);
    work_recorded = 1;
    pending_flush_resource(r);
    end_pass();
    VkImageLayout old = im->layout;
    transition(cmd, im, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy region = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, sub % r->desc.mips, sub / r->desc.mips, 1 }, { 0, 0, 0 }, { *w, *h, 1 } };
    vkCmdCopyImageToBuffer(cmd, im->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &region);
    VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    transition(cmd, im, old == VK_IMAGE_LAYOUT_UNDEFINED ? read_layout(im) : old);
    uint64_t serial = submit_serial;
    im->gpu_use = serial;
    submit_partial();
    wait_serial(serial);
    uint8_t *out = (uint8_t *)malloc((size_t)bytes);
    if (out) memcpy(out, mem.map, (size_t)bytes);
    dead_push(DEAD_BUFFER, (uint64_t)buffer, &mem);
    return out;
}
static void dump_record(uint32_t kind, uint32_t a, uint32_t b, uint32_t c, uint32_t e, const void *data, uint32_t bytes)
{
    uint32_t head[7] = { 0x504D4452u, kind, a, b, c, e, bytes };
    fwrite(head, 1, sizeof head, dump_file);
    if (bytes) fwrite(data, 1, bytes, dump_file);
}
static void dump_draw(r10_device *d, const r10_draw *dr)
{
    r10_state *st = &d->st;
    if (!dump_file) {
        char path[1200];
        snprintf(path, sizeof path, "%s/r10-dump.bin", void_data_dir() ? void_data_dir() : ".");
        dump_file = fopen(path, "wb");
        dump_seen_count = 0;
        if (!dump_file) { r10_trace_dump = 0; return; }
    }
    uint32_t draw = d->stats.draws;
    uint64_t hash[2] = { st->vs.shader ? st->vs.shader->hash : 0, st->ps.shader ? st->ps.shader->hash : 0 };
    dump_record(1, draw, 0, 0, 0, hash, sizeof hash);
    for (int stage = 0; stage < 2; ++stage) {
        r10_resource *cb = stage ? st->vs.cb[0] : st->ps.cb[0];
        if (!cb) continue;
        const uint8_t *data = buf(cb)->data ? buf(cb)->data : r10_buffer_shadow(cb);
        if (data) dump_record(2, draw, (uint32_t)stage, 0, 0, data, cb->desc.width);
    }
    /* Small draws (particles): the raw vertices of each stream, kind 6 = draw, slot, stride, first vertex; kind 7 = indices. */
    for (uint32_t i = 0; i < R10_VB_SLOTS && dr->vertex_hi - dr->vertex_lo < 1024; ++i) {
        r10_resource *vb = st->vb[i].buf;
        const uint8_t *data = vb ? (buf(vb)->data ? buf(vb)->data : r10_buffer_shadow(vb)) : NULL;
        uint64_t lo = (uint64_t)st->vb[i].offset + (uint64_t)dr->vertex_lo * st->vb[i].stride;
        uint64_t hi = (uint64_t)st->vb[i].offset + ((uint64_t)dr->vertex_hi + 1) * st->vb[i].stride;
        if (data && st->vb[i].stride && hi <= vb->desc.width) dump_record(6, draw, i, st->vb[i].stride, dr->vertex_lo, data + lo, (uint32_t)(hi - lo));
    }
    if (dr->indexed && st->ib && dr->count < 8192) {
        const uint8_t *data = buf(st->ib)->data ? buf(st->ib)->data : r10_buffer_shadow(st->ib);
        uint32_t size = st->ib_format == 42 ? 4 : 2;   /* DXGI_FORMAT_R32_UINT */
        uint64_t lo = (uint64_t)st->ib_offset + (uint64_t)dr->first * size;
        if (data && lo + (uint64_t)dr->count * size <= st->ib->desc.width) dump_record(7, draw, size, (uint32_t)dr->base_vertex, dr->count, data + lo, dr->count * size);
    }
    for (uint32_t i = 0; i < R10_SRV_SLOTS; ++i) {
        r10_view *v = st->ps.srv[i];
        if (!v || v->res->desc.dim != R10_DIM_TEXTURE2D) continue;
        r10_resource *r = v->res;
        vk_image *im = img(r);
        uint32_t info[8] = { (uint32_t)r->obj.id, r->desc.format, im ? (uint32_t)im->format : 0, r->desc.width, r->desc.height, r->desc.mips,
                             r->desc.layers, im ? (uint32_t)(im->depth_kind | im->decoded << 4 | im->converted << 8 | im->substituted << 12) : 0 };
        dump_record(3, draw, i, v->fmt ? v->fmt->dxgi : 0, 0, info, sizeof info);
        uint32_t k = 0;
        while (k < dump_seen_count && dump_seen[k] != r->obj.id) ++k;
        if (k < dump_seen_count || dump_seen_count == 1024) continue;
        dump_seen[dump_seen_count++] = r->obj.id;
        for (uint32_t m = 0; m < r->desc.mips; ++m) {
            uint32_t w, h, texel, ld;
            r10_subresource_size(r, m, &w, &h, &ld);
            if (w > 128 || h > 128) continue;
            uint8_t *data = dump_read(r, m, &w, &h, &texel);
            uint32_t block = r->fmt->block ? r->fmt->block : 1;
            if (data) dump_record(4, (uint32_t)r->obj.id, m, w << 16 | h, im ? (uint32_t)im->format : 0, data, ((w + block - 1) / block) * ((h + block - 1) / block) * texel);
            free(data);
        }
    }
    if (st->rtv_count && st->rtv[0] && st->rtv[0]->res->fmt->block <= 1) {
        uint32_t w, h, texel;
        r10_resource *r = st->rtv[0]->res;
        uint8_t *data = dump_read(r, 0, &w, &h, &texel);
        if (data) {
            uint32_t sw = w / 4, sh = h / 4;
            for (uint32_t y = 0; y < sh; ++y)
                for (uint32_t x = 0; x < sw; ++x) memmove(data + (size_t)(y * sw + x) * texel, data + ((size_t)(y * 4 + 2) * w + x * 4 + 2) * texel, texel);
            dump_record(5, draw, (uint32_t)r->obj.id, sw << 16 | sh, (uint32_t)img(r)->format, data, sw * sh * texel);
            free(data);
        }
    }
}

/* A draw that cannot be recorded: counted, and named in traced frames. */
#define DRAW_SKIP(why) do { static unsigned skips; if (d->tracing || skips++ < 8) R10_LOG("Vulkan: draw %u skipped: %s", d->stats.draws, why); } while (0)

/* The one colour target of the draw, if the draw cannot change it. */
static vk_image *no_effect_target(const r10_state *st)
{
    if (st->rtv_count != 1 || !st->rtv[0] || !st->rtv[0]->be) return NULL;
    vk_image *im = img(st->rtv[0]->res);
    return im && im->image && !im->lazy && im->layout != VK_IMAGE_LAYOUT_UNDEFINED &&
           colour_unchanged(st->blend ? &st->blend->d.blend : &default_blend, 0, im->format, st->ps.shader ? st->ps.shader->hash : 0) ? im : NULL;
}

/* Whether the draw is left out: no depth buffer, a target it cannot change, nobody counts its pixels. The clear that its pass
 * would have carried out waits for the next use of the target (left_clear_settle). */
static int no_effect_drop(r10_device *d)
{
    static uint64_t dropped, first, next;
    r10_state *st = &d->st;
    if (st->dsv || active_occlusion || hdr_wanted || panvk_opt(PANVK_ATTACHMENT_LOADS) || !no_effect_target(st)) return 0;
    if (!st->vs.shader || !st->ps.shader || !st->ps.shader->lib || !st->vs.shader->lib || st->vs.shader->used_srv || st->ps.shader->used_srv) return 0;   /* reading a texture has effects of its own (prepare_srv) */
    if (r10_area.w || (area_seen && d->frame < area_seen + 60)) return 0;   /* the render scale: a clear covers what its pass covers */
    r10_view *v = st->rtv[0];
    if (((vk_view *)v->be)->pending_clear) {
        if (left_clear && left_clear != v && ((vk_view *)left_clear->be)->pending_clear) return 0;
        left_clear = v;
    }
    if (!cur.active || cur.dsv || cur.rtv_count != 1 || cur.rtv[0] != v) { end_pass(); left_pass = v; }   /* as the draw would have */
    if (d->tracing) R10_LOG("TRACE   draw %u left out: no effect", d->stats.draws);
    if (!dropped++) first = d->frame;
    if (d->frame >= next) {
        R10_LOG("NO EFFECT: %llu draws left out in %llu pictures", (unsigned long long)dropped, (unsigned long long)(d->frame - first + 1));
        next = d->frame + 1800;
    }
    return 1;
}

static void vk_draw_inner(r10_device *d, const r10_draw *dr);
/* Modes 2 and 3: about every 40th picture the target before and after one such draw, a later one each time. */
static int no_effect_check(r10_device *d, const r10_draw *dr)
{
    static uint64_t next;
    static uint32_t pick, skip, checked, wrong;
    r10_state *st = &d->st;
    if (d->frame < next || st->rtv_count != 1 || !st->rtv[0] || !img(st->rtv[0]->res)) return 0;
    if ((no_effect_target(st) != NULL) == (no_effect() == 3) || img(st->rtv[0]->res)->layout == VK_IMAGE_LAYOUT_UNDEFINED) return 0;
    if (skip) { --skip; return 0; }
    r10_view *v = st->rtv[0];
    r10_resource *r = v->res;
    uint32_t sub = v->first_mip + v->first_layer * r->desc.mips, w = 0, h = 0, texel = 0, count = 0;
    uint8_t *before = dump_read(r, sub, &w, &h, &texel);
    vk_draw_inner(d, dr);
    if (!before) return 1;
    uint8_t *after = dump_read(r, sub, &w, &h, &texel);
    if (after) {
        for (size_t i = 0; i < (size_t)w * h; ++i) count += memcmp(before + i * texel, after + i * texel, texel) != 0;
        ++checked;
        wrong += count != 0;
        R10_LOG("NO EFFECT%s: draw %u ps %016llx %s %ux%u: %s, %u pixels; DIFFERENT %u of %u", no_effect() == 3 ? " control" : "", d->stats.draws,
                (unsigned long long)(st->ps.shader ? st->ps.shader->hash : 0), v->fmt->name, w, h, count ? "changed" : "equal", count, wrong, checked);
    }
    free(before);
    free(after);
    pick = (pick + 1) % 24;
    skip = pick;
    next = d->frame + 40;
    return 1;
}

/* The CPU time of draws and descriptor sets is measured only with BIOSHOCK_R10_DEBUG 4194304: two clock reads per
 * draw were 3 % of the game thread's samples on the Dimensity 8300 (the statistics line shows 0 ms otherwise). */
static void vk_draw(r10_device *d, const r10_draw *dr)
{
    if (no_effect() > 1 && no_effect_check(d, dr)) return;
    if (!(debug_flags() & 4194304)) { vk_draw_inner(d, dr); return; }
    uint64_t start = r10_now_ns();
    vk_draw_inner(d, dr);
    d->stats.draw_ns += (uint32_t)(r10_now_ns() - start);
}
static void vk_draw_inner(r10_device *d, const r10_draw *dr)
{
    work_recorded = 1;
    r10_state *st = &d->st;
    r10_shader *vs = st->vs.shader, *ps = st->ps.shader;
    if (dl_diag()) {
        uint32_t supplied = 0;
        for (uint32_t i = 0; st->layout && i < st->layout->count; ++i)
            if (st->layout->el[i].location < 32) supplied |= 1u << st->layout->el[i].location;
        uint32_t missing = vs && vs->lib ? vs->lib->input_mask & ~supplied : 0;
        if (missing && dl_missing_inputs++ < 16)
            R10_LOG("VK_DL missing vertex inputs frame=%llu draw=%u required=%08x supplied=%08x vs=%016llx",
                    (unsigned long long)d->frame, d->stats.draws, vs->lib->input_mask, supplied, (unsigned long long)vs->lib->hash);
        uint64_t ib_end = st->ib_offset + ((uint64_t)dr->first + dr->count) * (st->ib_format == 42 ? 4 : 2);
        if (dr->indexed && (!st->ib || ib_end > st->ib->desc.width)) {
            int ring = st->ib && !(buf(st->ib)->buffer && !st->ib->discards);
            uint64_t seen = ring ? dl_ring_oob++ : dl_home_oob++;
            ++dl_oob;
            if (seen < 32) R10_LOG("VK_DL OOB index frame=%llu draw=%u end=%llu width=%u ring=%d",
                (unsigned long long)d->frame, d->stats.draws, (unsigned long long)ib_end, st->ib ? st->ib->desc.width : 0, ring);
        }
        for (uint32_t i = 0; st->layout && i < st->layout->count; ++i) {
            const r10_element *e = &st->layout->el[i];
            if (vs && vs->lib && e->location < 32 && !(vs->lib->input_mask & (1u << e->location))) continue;
            r10_resource *r = st->vb[e->slot].buf;
            if (!r) continue;
            const r10_format *fmt = r10_format_get(e->format);
            uint64_t last = e->instanced ? (uint64_t)dr->first_instance + dr->instances - 1 : (uint64_t)dr->vertex_hi - 1;
            uint64_t end = st->vb[e->slot].offset + last * st->vb[e->slot].stride + e->offset + (fmt ? fmt->bytes : 16);
            if (end > r->desc.width && (!dr->indexed || dr->index_hi != UINT32_MAX)) {
                int ring = !(buf(r)->buffer && !r->discards);
                uint64_t seen = ring ? dl_ring_oob++ : dl_home_oob++;
                ++dl_oob;
                if (seen < 32) R10_LOG("VK_DL OOB vertex frame=%llu draw=%u slot=%u end=%llu width=%u base=%d index_hi=%u ring=%d buf=%llu stride=%u attr=%u",
                    (unsigned long long)d->frame, d->stats.draws, e->slot, (unsigned long long)end, r->desc.width, dr->base_vertex, dr->index_hi,
                    ring, (unsigned long long)r->obj.id, st->vb[e->slot].stride, e->location);
            }
        }
    }
    if (dl_skip(st, dr)) return;
    if (no_effect() == 1 && no_effect_drop(d)) return;
    if (dl_draw_boundary(ps)) end_pass();
    if (!vs->be || (ps && !ps->be)) { DRAW_SKIP("no shader module"); return; }
    vk_program *p = program_for(vs, ps);
    static const vk_program *noted;
    if (p != noted) {                       /* hints for the next frame: the parts of the program that a draw reads */
        noted = p;
        r10_note(&programs[program_bucket(vs, ps)]);
        for (uint32_t i = 0; i < p->binding_count; i += 3) r10_note(&p->bindings[i]);
        r10_note(p); r10_note(&p->binding_count); r10_note(&p->last); r10_note(&p->id); r10_note(&p->order[32]); r10_note(&p->set_ref);
    }
    /* Worst-case space for this draw, including alignment, before any descriptor/buffer bind.
     * Aliased bindings may request distinct snapshots; over-reserving is safe and bounded. */
    uint64_t reserve = 0;
    if (draw_cache) {   /* nearly always the arena has room for the whole buffers: their exact ranges do not matter then */
        for (uint32_t m = st->layout ? st->layout->slot_mask : 0; m; m &= m - 1) {
            r10_resource *r = st->vb[__builtin_ctz(m)].buf;
            if (r && !(buf(r)->buffer && !r->discards)) reserve += (uint64_t)r->desc.width + 4 + 255;
        }
        if (dr->indexed && st->ib && !(buf(st->ib)->buffer && !st->ib->discards)) reserve += (uint64_t)st->ib->desc.width + 4 + 255;
        for (uint32_t i = 0; i < p->ubo_count; ++i) {
            const vk_binding *bd = &p->bindings[p->order[i]];
            r10_resource *cb = bd->slot < R10_CB_SLOTS ? (bd->stage ? &st->vs : &st->ps)->cb[bd->slot] : NULL;
            if (cb) reserve += (uint64_t)cb->desc.width + gpu_props.limits.minUniformBufferOffsetAlignment - 1;
        }
    }
    if (!draw_cache || !frames[frame_index].ring || reserve > frames[frame_index].ring->size - frames[frame_index].ring->used) {
        reserve = 0;
        if (st->layout) for (uint32_t slot = 0; slot < R10_VB_SLOTS; ++slot) {
            r10_resource *r = st->vb[slot].buf;
            if (!(st->layout->slot_mask & (1u << slot)) || !r || (buf(r)->buffer && !r->discards)) continue;
            uint32_t lo, hi;
            r10_stream_vertex_range(d, dr, slot, 0, &lo, &hi);
            if (!d->stream_fix) hi = r->desc.width; /* legacy draw ranges deliberately overestimate */
            reserve += (uint64_t)stream_capacity(r, hi) + 255;
        }
        if (dr->indexed && st->ib && !(buf(st->ib)->buffer && !st->ib->discards)) {
            uint64_t hi = st->ib_offset + ((uint64_t)dr->first + dr->count) * (st->ib_format == 42 ? 4 : 2);
            if (hi > st->ib->desc.width) hi = st->ib->desc.width;
            reserve += (uint64_t)stream_capacity(st->ib, (uint32_t)hi) + 255;
        }
        for (uint32_t i = 0; i < p->binding_count; ++i) {
            if (p->bindings[i].type != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC) continue;
            r10_stage_state *stage = p->bindings[i].stage ? &st->vs : &st->ps;
            uint32_t slot = p->bindings[i].slot;
            r10_resource *cb = slot < R10_CB_SLOTS ? stage->cb[slot] : NULL;
            if (cb) reserve += (uint64_t)cb->desc.width + gpu_props.limits.minUniformBufferOffsetAlignment - 1;
        }
    }
    ring_prepare(reserve);
    work_recorded = 1; /* ring_prepare may have started a fresh command buffer */
    /* A pass of other targets ends first; shader resources must be readable before the pass starts. */
    int same = cur.active && cur.dsv == st->dsv && cur.rtv_count == st->rtv_count && !memcmp(cur.rtv, st->rtv, st->rtv_count * sizeof *st->rtv);
    if (!same) end_pass();
    /* The resources of the draw before, prepared by it, and no image has changed since. */
    int srgb = d->soft_sprite || srgb_wanted();
    int keep = draw_cache && draw_last.program == p->id && draw_last.epoch == image_epoch && draw_last.srgb == srgb &&
               !(st->dirty & (R10_DIRTY_VS_RESOURCES | R10_DIRTY_PS_RESOURCES));
    if (!keep || draw_cache == 2) for (uint32_t i = 0; i < p->binding_count; ++i) {
        if (p->bindings[i].type != VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) continue;
        r10_stage_state *stage = p->bindings[i].stage ? &st->vs : &st->ps;
        if (p->bindings[i].slot < R10_SRV_SLOTS) prepare_srv(stage->srv[p->bindings[i].slot]);
    }
    if (depth_copy_count && depth_unread() == 2) depth_copy_watch(&st->vs, &st->ps, p->bindings, p->binding_count);
    if (keep && draw_last.epoch != image_epoch && set_stats.differ++ < 32)
        R10_LOG("Vulkan: DRAW CACHE draw %u: the kept resources were not ready", d->stats.draws);
    int rt_probe = dl_rt_probe(d, ps);
    if (!cur.active) {
        if (!begin_pass(st->rtv, st->rtv_count, st->dsv)) { DRAW_SKIP("render pass"); return; }
        st->dirty |= R10_DIRTY_VIEWPORT | R10_DIRTY_SCISSOR | R10_DIRTY_BLEND_FACTOR | R10_DIRTY_STENCIL_REF | R10_DIRTY_SHADERS;
    }
    if (cur.limited) {
        /* the draw's reach: its viewport, cut by an enabled scissor */
        const r10_raster_desc *r = st->raster ? &st->raster->d.raster : &default_raster;
        int64_t x1 = st->viewports ? (int64_t)st->viewport[0].x + st->viewport[0].w : (int64_t)r10_area.full_w;
        int64_t y1 = st->viewports ? (int64_t)st->viewport[0].y + st->viewport[0].h : (int64_t)r10_area.full_h;
        if (r->scissor && st->scissors) {
            if (st->scissor[0].r < x1) x1 = st->scissor[0].r;
            if (st->scissor[0].b < y1) y1 = st->scissor[0].b;
        }
        if (x1 > (int64_t)cur.width || y1 > (int64_t)cur.height) {
            if (area_restarts++ < 8 || d->tracing)
                R10_LOG("Vulkan: draw %u reaches %lldx%lld outside the scene area %ux%u: the pass restarts on the whole target",
                        d->stats.draws, (long long)x1, (long long)y1, cur.width, cur.height);
            area_full_next = 1;
            if (!begin_pass(st->rtv, st->rtv_count, st->dsv)) { DRAW_SKIP("render pass"); return; }
            st->dirty |= R10_DIRTY_VIEWPORT | R10_DIRTY_SCISSOR | R10_DIRTY_BLEND_FACTOR | R10_DIRTY_STENCIL_REF | R10_DIRTY_SHADERS;
        }
    }
    VkPipeline pipeline = draw_cache ? pipeline_current(d, p) : pipeline_for(d, p);
    if (!pipeline) {
        if (base_left_out && partners_on) r10_partners_add(&partners, d->frame + 1, partner_key(st, dr));
        base_left_out = 0;
        DRAW_SKIP("pipeline");
        return;
    }
    if (__builtin_expect(partners.picture == d->frame + 1, 0) && partner_left_out(d, dr)) return;
    if (__builtin_expect(scene_picture != d->frame + 1, 0)) scene_draw(d);
    if (bound_cmd != cmd) {
        bound = VK_NULL_HANDLE; bound_cmd = cmd; st->dirty |= R10_DIRTY_VIEWPORT | R10_DIRTY_SCISSOR | R10_DIRTY_BLEND_FACTOR | R10_DIRTY_STENCIL_REF;
        memset(bound_vb, 0, sizeof bound_vb);
        bound_sets.set = VK_NULL_HANDLE;
        bound_ib = VK_NULL_HANDLE;
        bound_ib_type = -1;
    }
    if (pipeline != bound) { vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline); bound = pipeline; }
    if (st->dirty & R10_DIRTY_VIEWPORT) {
        const r10_viewport *v = &st->viewport[0];
        VkViewport vp = { (float)v->x, (float)v->y + (float)v->h, (float)v->w, -(float)v->h, v->minz, v->maxz };
        if (!st->viewports) { vp.x = 0; vp.y = (float)cur.height; vp.width = (float)cur.width; vp.height = -(float)cur.height; vp.minDepth = 0; vp.maxDepth = 1; }
        vkCmdSetViewport(cmd, 0, 1, &vp);
    }
    if (st->dirty & (R10_DIRTY_SCISSOR | R10_DIRTY_RASTER | R10_DIRTY_VIEWPORT)) {
        const r10_raster_desc *r = st->raster ? &st->raster->d.raster : &default_raster;
        VkRect2D sc = { { 0, 0 }, { cur.width, cur.height } };
        if (r->scissor && st->scissors) {
            const r10_rect *s = &st->scissor[0];
            int32_t l = s->l < 0 ? 0 : s->l, t = s->t < 0 ? 0 : s->t, rr = s->r, b = s->b;
            if (rr > (int32_t)cur.width) rr = (int32_t)cur.width;
            if (b > (int32_t)cur.height) b = (int32_t)cur.height;
            sc.offset.x = l; sc.offset.y = t;
            sc.extent.width = rr > l ? (uint32_t)(rr - l) : 0; sc.extent.height = b > t ? (uint32_t)(b - t) : 0;
        }
        vkCmdSetScissor(cmd, 0, 1, &sc);
    }
    if (st->dirty & R10_DIRTY_BLEND_FACTOR) vkCmdSetBlendConstants(cmd, st->blend_factor);
    if (st->dirty & R10_DIRTY_STENCIL_REF) vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, st->stencil_ref);
    /* Descriptors */
    if (draw_cache) {
        if (p->binding_count) { if (!bind_cached(d, p, srgb, keep)) { DRAW_SKIP("descriptor set"); return; } }
        /* This draw prepares nothing and still ends with st->dirty = 0: the next one must not trust the one before. */
        else { draw_last.program = 0; bound_sets.set = VK_NULL_HANDLE; }
    }
    else if (p->binding_count) {
        VkWriteDescriptorSet writes[96];
        VkDescriptorBufferInfo binfo[96];
        VkDescriptorImageInfo iinfo[96];
        uint32_t offsets[96], noffsets = 0, nw = 0;
        uint64_t h = 1469598103934665603ull;
        for (uint32_t i = 0; i < p->binding_count; ++i) {
            const vk_binding *bd = &p->bindings[i];
            r10_stage_state *stage = bd->stage ? &st->vs : &st->ps;
            r10_shader *shader = bd->stage ? vs : ps;
            VkWriteDescriptorSet w = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, VK_NULL_HANDLE, bd->binding, 0, 1, (VkDescriptorType)bd->type, NULL, NULL, NULL };
            if (bd->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC || bd->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) {
                vk_slice s = { dummy_ubo, 0, NULL };
                VkDeviceSize range = 65536;
                if (bd->slot == 14 && shader->lib->icb_size) { s.buffer = ((vk_shader *)shader->be)->icb; range = shader->lib->icb_size; }
                else if (bd->slot < R10_CB_SLOTS && stage->cb[bd->slot] && cb_slice(stage->cb[bd->slot], shader, bd->slot, &s)) range = stage->cb[bd->slot]->desc.width;
                if (range > gpu_props.limits.maxUniformBufferRange) range = gpu_props.limits.maxUniformBufferRange;
                if (bd->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC) { binfo[i] = (VkDescriptorBufferInfo){ s.buffer, 0, range }; offsets[noffsets++] = s.offset; }
                else binfo[i] = (VkDescriptorBufferInfo){ s.buffer, s.offset, range };
                w.pBufferInfo = &binfo[i];
                h ^= (uint64_t)s.buffer; h *= 1099511628211ull;
                h ^= (bd->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ? s.offset : 0) | (uint64_t)range << 32; h *= 1099511628211ull;   /* a sum of the three collided */
            } else if (bd->type == VK_DESCRIPTOR_TYPE_SAMPLER) {
                r10_state_object *smp = bd->slot < R10_SAMPLER_SLOTS ? stage->sampler[bd->slot] : NULL;
                iinfo[i] = (VkDescriptorImageInfo){ smp && smp->be ? ((vk_sampler *)smp->be)->sampler : dummy_sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED };
                w.pImageInfo = &iinfo[i];
                h ^= (uint64_t)iinfo[i].sampler; h *= 1099511628211ull;
            } else if (bd->type == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) {
                r10_view *v = bd->slot < R10_SRV_SLOTS ? stage->srv[bd->slot] : NULL;
                vk_view *bv = view_current(v);
                VkImageView view = bv && bv->view ? (!srgb && bv->view_unorm ? bv->view_unorm : bv->view) : VK_NULL_HANDLE;
                VkImageLayout layout = v && img(v->res) ? read_layout(img(v->res)) : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                if (view && bv->type != (VkImageViewType)bd->view_type) {
                    static unsigned logged;
                    if (logged++ < 8) R10_LOG("Vulkan: view type %d bound where the shader declares %u", bv->type, bd->view_type);
                    view = VK_NULL_HANDLE;
                }
                if (view && img(v->res)->layout != layout) {   /* a target of this pass */
                    static unsigned logged;
                    if (logged++ < 8) R10_LOG("Vulkan: %s texture %ux%u in layout %d is not readable here", v->fmt->name, v->res->desc.width,
                                              v->res->desc.height, img(v->res)->layout);
                    view = VK_NULL_HANDLE;
                }
                if (!view) { view = dummy_view[bd->view_type < 8 ? bd->view_type : 1] ? dummy_view[bd->view_type < 8 ? bd->view_type : 1] : dummy_view[1]; layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL; }
                iinfo[i] = (VkDescriptorImageInfo){ VK_NULL_HANDLE, view, layout };
                w.pImageInfo = &iinfo[i];
                h ^= (uint64_t)view; h *= 1099511628211ull;
            } else {
                continue;   /* texel buffers are not used by the game */
            }
            writes[nw++] = w;
        }
        if (p->set_frame != upload_epoch || p->set_hash != h || !p->set) {
            uint64_t set_start = (debug_flags() & 4194304) ? r10_now_ns() : 0;
            VkDescriptorSet set = allocate_set(p->set_layout);
            if (!set) { DRAW_SKIP("descriptor set"); return; }
            for (uint32_t i = 0; i < nw; ++i) writes[i].dstSet = set;
            vkUpdateDescriptorSets(device, nw, writes, 0, NULL);
            if (set_start) d->stats.set_ns += (uint32_t)(r10_now_ns() - set_start);
            ++d->stats.sets; d->stats.set_writes += nw;
            p->set = set;
            p->set_hash = h;
            p->set_frame = upload_epoch;
        }
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p->layout, 0, 1, &p->set, noffsets, offsets);
    }
    /* Vertex buffers */
    r10_layout *l = st->layout;
    if (l) {
        for (uint32_t slot = 0; slot < R10_VB_SLOTS; ++slot) {
            if (!(l->slot_mask & (1u << slot))) continue;
            r10_resource *vb = st->vb[slot].buf;
            uint32_t stride = st->vb[slot].stride, offset = st->vb[slot].offset;
            VkBuffer handle = dummy_ubo;
            VkDeviceSize at = 0;
            if (vb) {
                vk_buffer *b = buf(vb);
                if (b->buffer && !vb->discards) { handle = b->buffer; at = offset; b->gpu_use = submit_serial; }
                else {
                    uint32_t lo, hi;
                    if (d->stream_fix) r10_stream_vertex_range(d, dr, slot, 0, &lo, &hi);
                    else {
                        int instanced = 0;
                        for (uint32_t i = 0; i < l->count; ++i) if (l->el[i].slot == slot && l->el[i].instanced) instanced = 1;
                        if (instanced) { lo = offset; hi = offset + (dr->first_instance + dr->instances) * stride; }
                        else if (dr->vertex_hi == 0xFFFFFFFFu) { lo = offset; hi = vb->desc.width; }
                        else { lo = offset + dr->vertex_lo * stride; hi = offset + dr->vertex_hi * stride; }
                    }
                    vk_slice s;
                    if (!stream_buffer(vb, offset, lo, hi, &s)) { DRAW_SKIP("vertex stream"); return; }
                    handle = s.buffer;
                    at = s.offset + offset;
                }
            }
            if (bound_vb[slot] != handle || bound_vb_at[slot] != at) {
                vkCmdBindVertexBuffers(cmd, slot, 1, &handle, &at);
                bound_vb[slot] = handle;
                bound_vb_at[slot] = at;
            }
            if (slot == 0) { probe_vb = handle; probe_vb_at = at; probe_vb_stride = stride; }
        }
    }
    if (dr->indexed) {
        r10_resource *ib = st->ib;
        if (!ib) { DRAW_SKIP("no index buffer"); return; }
        vk_buffer *b = buf(ib);
        int wide = st->ib_format == 42;
        uint32_t isize = wide ? 4 : 2;
        VkBuffer handle;
        VkDeviceSize at;
        if (b->buffer && !ib->discards) { handle = b->buffer; at = st->ib_offset; b->gpu_use = submit_serial; }
        else {
            uint64_t lo = st->ib_offset + (uint64_t)dr->first * isize, hi = lo + (uint64_t)dr->count * isize;
            if (d->stream_fix) {
                if (lo > ib->desc.width) lo = ib->desc.width;
                if (hi > ib->desc.width) hi = ib->desc.width;
            }
            vk_slice s;
            if (!stream_buffer(ib, 0, (uint32_t)lo, (uint32_t)hi, &s)) { DRAW_SKIP("index stream"); return; }
            handle = s.buffer;
            at = s.offset + st->ib_offset;
        }
        if (bound_ib != handle || bound_ib_at != at || bound_ib_type != wide) {
            vkCmdBindIndexBuffer(cmd, handle, at, wide ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
            bound_ib = handle;
            bound_ib_at = at;
            bound_ib_type = wide;
        }
        probe_ib = handle; probe_ib_at = at; probe_ib_size = isize;
    }
    if (dl_diag()) {
        vk_frame *f = &frames[frame_index];
        dl_draw *v = &dl_history[dl_next++ % DL_HISTORY];
        *v = (dl_draw){ submit_serial, d->frame,
            vs && vs->lib ? vs->lib->hash : 0, ps && ps->lib ? ps->lib->hash : 0,
            d->stats.draws, dr->count, dr->first, dr->instances, dr->indexed ? dr->index_hi : 0, dr->vertex_hi,
            f->ring ? f->ring->used : 0, occlusion_used[frame_index], dr->base_vertex };
        for (uint32_t i = 0; i < cur.rtv_count; ++i) v->color[i] = cur.rtv[i] ? img(cur.rtv[i]->res)->format : 0;
        v->depth = cur.dsv ? img(cur.dsv->res)->format : 0; v->width = cur.width; v->height = cur.height;
        v->blend = st->blend ? st->blend->d.blend.enable[0] : 0;
        v->depth_test = st->depth ? st->depth->d.depth.depth_enable : 1;
        v->depth_write = st->depth ? st->depth->d.depth.depth_write_mask : 1;
        v->topology = st->topology;
        if (!dl_segment_draws++) dl_segment_first = d->stats.draws;
        dl_segment_last = d->stats.draws;
        ++dl_draws;
        if (v->ps == 0x77f9d801c692e279ull && dr->count > dl_max_decal_indices) dl_max_decal_indices = dr->count;
    }
    /* A diagnostic boundary may have advanced the serial while preparing another SRV or restarting the area. */
    if (dl_split() || rt_probe) for (uint32_t i = 0; i < p->binding_count; ++i) {
        const vk_binding *bd = &p->bindings[i];
        if (bd->type != VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE || bd->slot >= R10_SRV_SLOTS) continue;
        r10_view *v = (bd->stage ? &st->vs : &st->ps)->srv[bd->slot];
        if (v && img(v->res)) img(v->res)->gpu_use = submit_serial;
    }
    dl_capture(d, dr, p);
    if (d->verify_stream) r10_verify_stream(d, dr, vk_stream_visible, 0);
    work_recorded = 1;   /* diagnostics can submit while preparing this draw; EVENT queries must include it */
    uint32_t chunk = dl_diag() ? (uint32_t)r10_env_int("BIOSHOCK_VK_DL_CHUNK", 0, 0, 65535) : 0;
    chunk -= chunk % 3;
    const char *chunk_ps = chunk ? getenv("BIOSHOCK_VK_DL_CHUNK_PS") : NULL;
    if (dr->indexed && dr->instances == 1 && st->topology == D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST &&
        chunk && dr->count > chunk && (!chunk_ps || dl_hash_list(chunk_ps, ps && ps->lib ? ps->lib->hash : 0))) {
        int restart = r10_env_int("BIOSHOCK_VK_DL_CHUNK_PASS", 0, 0, 1);
        VkExtent2D extent = { cur.width, cur.height };
        static unsigned logged;
        if (logged++ < 8) R10_LOG("VK_DL chunked draw=%u count=%u max_indices=%u restart=%d ps=%016llx", d->stats.draws,
                dr->count, chunk, restart, (unsigned long long)(ps && ps->lib ? ps->lib->hash : 0));
        for (uint32_t first = 0; first < dr->count;) {
            uint32_t count = dr->count - first < chunk ? dr->count - first : chunk;
            vkCmdDrawIndexed(cmd, count, 1, dr->first + first, dr->base_vertex, dr->first_instance);
            first += count;
            if (first < dr->count && restart) {
                /* Pipeline, descriptors and dynamic state survive compatible passes in the same command buffer. */
                int guard = dl_in_submit;
                dl_in_submit = 1; end_pass(); dl_in_submit = guard;
                if (!begin_pass_area(st->rtv, st->rtv_count, st->dsv, &extent)) { DRAW_SKIP("chunk render pass"); return; }
            }
        }
    } else if (dr->indexed) {
        vkCmdDrawIndexed(cmd, dr->count, dr->instances, dr->first, dr->base_vertex, dr->first_instance);
    } else {
        vkCmdDraw(cmd, dr->count, dr->instances, dr->first, dr->first_instance);
    }
    st->dirty = 0;
    if (d->tracing && (debug_flags() & 512)) probe_draw(d);   /* probes split passes: opt-in */
    if (d->tracing && r10_trace_dump) dump_draw(d, dr);
    else if (dump_file) { fclose(dump_file); dump_file = NULL; r10_trace_dump = 0; R10_LOG("TRACE dump written"); }
}

/* ------------------------------------------------------------------ trace probes */
/* In a traced frame every draw is followed by copies of five texels (centre and quarter points) of
 * render target 0 and of the depth buffer into a host buffer; after the frame completes they are logged
 * as "PROBE draw <n> <rt|ds> <format> <hex texels>" (tools decode the formats). */
#define PROBE_POINTS 32   /* an 8x4 grid of texel centres */
typedef struct probe_rec { uint32_t draw, format, bytes, offset; char what; uint8_t expect[16]; } probe_rec;
static VkBuffer probe_buffer;
static vk_alloc probe_mem;
static probe_rec probe_recs[1024];
static uint32_t probe_count, probe_used;

static int probe_buffer_ok(void);
static uint32_t texel_bytes(VkFormat f)
{
    switch (f) {
    case VK_FORMAT_R8_UNORM: return 1;
    case VK_FORMAT_R16G16B16A16_SFLOAT: case VK_FORMAT_R32G32_SFLOAT: case VK_FORMAT_R16G16B16A16_UNORM: return 8;
    case VK_FORMAT_R32G32B32A32_SFLOAT: return 16;
    case VK_FORMAT_R16_SFLOAT: case VK_FORMAT_R16_UNORM: case VK_FORMAT_R8G8_UNORM: return 2;
    default: return 4;
    }
}

static int probe_buffer_ok(void)
{
    if (!probe_buffer) {
        VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, 1 << 20, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                  VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
        if (vkCreateBuffer(device, &bi, NULL, &probe_buffer) != VK_SUCCESS) return 0;
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(device, probe_buffer, &req);
        if (!mem_alloc(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 1, MK_OTHER, &probe_mem)) return 0;
        vkBindBufferMemory(device, probe_buffer, probe_mem.block->memory, probe_mem.offset);
    }
    return probe_count < 1024 && probe_used + PROBE_POINTS * 16 <= (1u << 20);
}

static void probe_image(vk_image *im, uint32_t draw, char what, uint32_t mip, uint32_t layer)
{
    if (!probe_buffer) {
        VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, 1 << 20, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                  VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
        if (vkCreateBuffer(device, &bi, NULL, &probe_buffer) != VK_SUCCESS) return;
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(device, probe_buffer, &req);
        if (!mem_alloc(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 1, MK_OTHER, &probe_mem)) return;
        vkBindBufferMemory(device, probe_buffer, probe_mem.block->memory, probe_mem.offset);
    }
    if (probe_count >= 1024 || probe_used + PROBE_POINTS * 16 > (1u << 20)) return;
    uint32_t w = im->width >> mip ? im->width >> mip : 1, h = im->height >> mip ? im->height >> mip : 1;
    uint32_t bytes = im->depth_kind ? 4 : texel_bytes(im->format);
    uint32_t px[PROBE_POINTS][2];
    for (int i = 0; i < PROBE_POINTS; ++i) { px[i][0] = (2 * (i % 8) + 1) * w / 16; px[i][1] = (2 * (i / 8) + 1) * h / 8; }
    end_pass();
    VkImageLayout old = im->layout;
    transition(cmd, im, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    probe_rec *p = &probe_recs[probe_count++];
    p->draw = draw; p->format = (uint32_t)im->format; p->bytes = bytes; p->offset = probe_used; p->what = what;
    for (int i = 0; i < PROBE_POINTS; ++i) {
        VkBufferImageCopy c = { probe_used, 0, 0, { im->depth_kind ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, mip, layer, 1 },
                                { (int32_t)px[i][0], (int32_t)px[i][1], 0 }, { 1, 1, 1 } };
        vkCmdCopyImageToBuffer(cmd, im->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, probe_buffer, 1, &c);
        probe_used += 16;
    }
    transition(cmd, im, old == VK_IMAGE_LAYOUT_UNDEFINED ? read_layout(im) : old);
}

static void probe_bytes(VkBuffer from, VkDeviceSize at, uint32_t draw, char what, const uint8_t *expect)
{
    if (!probe_buffer_ok() || !from) return;
    end_pass();
    probe_rec *p = &probe_recs[probe_count++];
    p->draw = draw; p->format = 0; p->bytes = 16; p->offset = probe_used; p->what = what;
    memcpy(p->expect, expect, 16);
    VkBufferCopy c = { at, probe_used, 16 };
    vkCmdCopyBuffer(cmd, from, probe_buffer, 1, &c);
    probe_used += PROBE_POINTS * 16;
}

static void probe_draw(r10_device *d)
{
    r10_state *st = &d->st;
    if (probe_ib && st->ib && r10_buffer_shadow(st->ib)) {
        const uint8_t *ishadow = r10_buffer_shadow(st->ib);
        uint32_t first_byte = (uint32_t)st->ib_offset + d->probe_first * probe_ib_size;
        uint8_t expect[16] = { 0 };
        if (first_byte + 16 <= st->ib->desc.width) memcpy(expect, ishadow + first_byte, 16);
        probe_bytes(probe_ib, probe_ib_at + d->probe_first * probe_ib_size, d->stats.draws, 'i', expect);
        uint32_t index = probe_ib_size == 4 ? *(const uint32_t *)expect : *(const uint16_t *)expect;
        r10_resource *vb = st->vb[0].buf;
        if (probe_vb && vb && r10_buffer_shadow(vb)) {
            uint64_t vbyte = (uint64_t)st->vb[0].offset + (uint64_t)((int64_t)index + d->probe_base) * probe_vb_stride;
            uint8_t vexp[16] = { 0 };
            if (vbyte + 16 <= vb->desc.width) memcpy(vexp, r10_buffer_shadow(vb) + vbyte, 16);
            probe_bytes(probe_vb, probe_vb_at + (VkDeviceSize)((int64_t)index + d->probe_base) * probe_vb_stride, d->stats.draws, 'v', vexp);
        }
    }
    probe_ib = probe_vb = VK_NULL_HANDLE;
    /* Shader resources: once per image and frame, those copyable texel by texel. */
    static VkImage seen[256];
    static uint32_t seen_count;
    static uint64_t seen_frame = ~0ull;
    if (seen_frame != d->frame) { seen_frame = d->frame; seen_count = 0; }
    for (uint32_t i = 0; i < 4; ++i) {
        r10_view *v = st->ps.srv[i];
        vk_image *im = v ? img(v->res) : NULL;
        if (!im || !im->image || (v->res->fmt->kind == R10_FMT_BC && !im->decoded) || im->depth_kind) continue;
        int dup = 0;
        for (uint32_t k = 0; k < seen_count; ++k) if (seen[k] == im->image) dup = 1;
        if (dup || seen_count >= 256) continue;
        seen[seen_count++] = im->image;
        probe_image(im, d->stats.draws, (char)('0' + i), v->first_mip, v->first_layer);
    }
    if (st->rtv_count && st->rtv[0] && img(st->rtv[0]->res) && img(st->rtv[0]->res)->image)
        probe_image(img(st->rtv[0]->res), d->stats.draws, 'c', st->rtv[0]->first_mip, st->rtv[0]->first_layer);
    if (st->dsv && img(st->dsv->res) && img(st->dsv->res)->image)
        probe_image(img(st->dsv->res), d->stats.draws, 'd', st->dsv->first_mip, st->dsv->first_layer);
}

static void probe_report(void)
{
    if (pass_timer_count) {
        present_drain();
        vkQueueWaitIdle(queue);
        uint64_t t[2 * PASS_TIMERS];
        if (vkGetQueryPoolResults(device, pass_timer_pool, 0, 2 * pass_timer_count, sizeof t, t, sizeof t[0], VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            double busy = 0;
            for (uint32_t i = 0; i < pass_timer_count; ++i) busy += (double)(t[2 * i + 1] - t[2 * i]) * gpu_timer_ns_per_tick / 1e6;
            R10_LOG("PASS total: %u timed parts %.3f ms, from the first to the last %.3f ms", pass_timer_count, busy,
                    (double)(t[2 * pass_timer_count - 1] - t[0]) * gpu_timer_ns_per_tick / 1e6);
            for (uint32_t i = 0; i < pass_timer_count; ++i) {
                if (pass_info[i].op) {
                    R10_LOG("PASS %u: %s %ux%u: %.3f ms", i, pass_info[i].op, pass_info[i].w, pass_info[i].h,
                            (double)(t[2 * i + 1] - t[2 * i]) * gpu_timer_ns_per_tick / 1e6);
                } else {
                    R10_LOG("PASS %u: color %u depth %u %ux%u load %u/%u draws %u-%u: %.3f ms", i, pass_info[i].color, pass_info[i].depth,
                            pass_info[i].w, pass_info[i].h, pass_info[i].load_color, pass_info[i].load_depth, pass_info[i].first_draw,
                            pass_info[i].last_draw, (double)(t[2 * i + 1] - t[2 * i]) * gpu_timer_ns_per_tick / 1e6);
                }
            }
        }
        pass_timer_count = 0;
    }
    if (!probe_count) return;
    present_drain();
    vkQueueWaitIdle(queue);
    const uint8_t *m = (const uint8_t *)probe_mem.map;
    for (uint32_t i = 0; i < probe_count; ++i) {
        const probe_rec *p = &probe_recs[i];
        char line[1600];
        if (p->what == 'i' || p->what == 'v') {
            char got[40], want[40];
            for (int b = 0; b < 16; ++b) { snprintf(got + 2 * b, 3, "%02x", m[p->offset + b]); snprintf(want + 2 * b, 3, "%02x", p->expect[b]); }
            R10_LOG("PROBE draw %u %s gpu %s cpu %s%s", p->draw, p->what == 'i' ? "ib" : "vb", got, want, strcmp(got, want) ? "  MISMATCH" : "");
            continue;
        }
        char what[4] = { 't', p->what, 0, 0 };
        size_t n = (size_t)snprintf(line, sizeof line, "PROBE draw %u %s fmt %u:", p->draw, p->what == 'c' ? "rt" : p->what == 'd' ? "ds" : what,
                                    p->format);
        for (int k = 0; k < PROBE_POINTS && n < sizeof line - 40; ++k) {
            n += (size_t)snprintf(line + n, sizeof line - n, " ");
            for (uint32_t b = 0; b < p->bytes && b < 16; ++b) n += (size_t)snprintf(line + n, sizeof line - n, "%02x", m[p->offset + 16 * k + b]);
        }
        R10_LOG("%s", line);
    }
    probe_count = 0;
    probe_used = 0;
}

/* ------------------------------------------------------------------ clears */
static void vk_clear_rtv(r10_device *d, r10_view *v, const float color[4])
{
    work_recorded = 1;
    (void)d;
    vk_view *bv = (vk_view *)v->be;
    if (!bv || (!bv->view && !bv->lazy_view)) return;
    VkClearValue value;
    memcpy(value.color.float32, color, 16);
    {
        static int debug = -1;
        if (debug < 0) { const char *e = getenv("BIOSHOCK_R10_DEBUG"); debug = e ? atoi(e) : 0; }
        if ((debug & 8) && !v->res->is_backbuffer) { value.color.float32[0] = 0.5f; value.color.float32[1] = 0.25f; value.color.float32[2] = 0.1f; }
    }
    if (v->fmt->is_int) for (int i = 0; i < 4; ++i) value.color.uint32[i] = (uint32_t)color[i];
    if (left_pass == v) {   /* a clear inside the pass that no_effect_drop() did not open: now it is needed */
        VkExtent2D full = { bv->width, bv->height };
        begin_pass_area(&v, 1, NULL, &full);
        d->st.dirty |= R10_DIRTY_VIEWPORT | R10_DIRTY_SCISSOR | R10_DIRTY_BLEND_FACTOR | R10_DIRTY_STENCIL_REF | R10_DIRTY_SHADERS;
    }
    prepare_clear(v);
    if (is_attachment(v)) {
        uint32_t index = 0;
        for (uint32_t i = 0; i < cur.rtv_count; ++i) { if (cur.rtv[i] == v) break; if (cur.rtv[i]) ++index; }
        VkClearAttachment a = { VK_IMAGE_ASPECT_COLOR_BIT, index, value };
        VkClearRect rect = { { { 0, 0 }, { bv->width < cur.width ? bv->width : cur.width, bv->height < cur.height ? bv->height : cur.height } }, 0, 1 };
        vkCmdClearAttachments(cmd, 1, &a, 1, &rect);
        return;
    }
    bv->pending_clear = 1;
    bv->clear = value;
    bv->clear_aspects = VK_IMAGE_ASPECT_COLOR_BIT;
    pending_add(v);
}

static void vk_clear_dsv(r10_device *d, r10_view *v, uint32_t flags, float depth, uint8_t stencil)
{
    work_recorded = 1;
    (void)d;
    vk_view *bv = (vk_view *)v->be;
    if (!bv || (!bv->view && !bv->lazy_view)) return;
    VkImageAspectFlags aspects = ((flags & D3D10_CLEAR_DEPTH) ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) |
                                 ((flags & D3D10_CLEAR_STENCIL) && v->fmt->stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
    if (!aspects) return;
    prepare_clear(v);
    VkClearValue value;
    value.depthStencil.depth = depth;
    value.depthStencil.stencil = stencil;
    if (is_attachment(v)) {
        VkClearAttachment a = { aspects, 0, value };
        VkClearRect rect = { { { 0, 0 }, { bv->width < cur.width ? bv->width : cur.width, bv->height < cur.height ? bv->height : cur.height } }, 0, 1 };
        vkCmdClearAttachments(cmd, 1, &a, 1, &rect);
        return;
    }
    if (bv->pending_clear && bv->clear_aspects != aspects) {
        /* Merge with an earlier clear of the other aspect. */
        if (!(aspects & VK_IMAGE_ASPECT_DEPTH_BIT)) value.depthStencil.depth = bv->clear.depthStencil.depth;
        if (!(aspects & VK_IMAGE_ASPECT_STENCIL_BIT)) value.depthStencil.stencil = bv->clear.depthStencil.stencil;
        aspects |= bv->clear_aspects;
    }
    bv->pending_clear = 1;
    bv->clear = value;
    bv->clear_aspects = aspects;
    pending_add(v);
}

/* ------------------------------------------------------------------ queries */
/* Occlusion queries: one pool per frame slot, reset when the slot is reused; a Direct3D Begin/End may
 * span render passes, so a query is one Vulkan query per pass of its interval, summed. */
typedef struct vk_query {
    uint32_t slots[16]; uint32_t slot_count, frame;
    struct { uint16_t first, count; } ranges[FRAMES];
    uint64_t retired_samples;
    uint32_t running_slot;
    uint64_t serial, pending_since;
    int running, ready;          /* ready: 1 result known, 2 no samples were recorded (zero once submitted) */
    struct vk_query *next_pending;
    r10_query *owner;
} vk_query;
static vk_query *pending_queries[FRAMES];
/* A single D3D occlusion query is active at a time. Its pass segments occupy consecutive
 * slots until another Begin replaces it. Keep an owner at each range start so even an
 * unfinished D3D query can be harvested before its physical frame pool is recycled. */
static vk_query *range_owners[FRAMES][QUERY_POOL_SIZE];
static struct { uint32_t unsubmitted, unavailable, available, zero; } query_profile;

static int read_query_range(vk_query *vq, uint32_t frame, VkQueryResultFlags flags, uint64_t *total)
{
    uint32_t slot = vq->ranges[frame].first, count = vq->ranges[frame].count;
    while (count) {
        uint64_t samples[16];
        uint32_t n = count < 16 ? count : 16;
        VkResult r = vkGetQueryPoolResults(device, occlusion_pools[frame], slot, n,
                                           n * sizeof(uint64_t), samples, sizeof(uint64_t),
                                           VK_QUERY_RESULT_64_BIT | flags);
        if (r == VK_NOT_READY && !(flags & VK_QUERY_RESULT_WAIT_BIT)) return 0;
        if (r != VK_SUCCESS) vk_failed(r, "vkGetQueryPoolResults for occlusion");
        for (uint32_t i = 0; i < n; ++i) *total += samples[i];
        count -= n;
        slot += n;
    }
    return 1;
}

static void forget_query_ranges(vk_query *vq)
{
    for (int f = 0; f < FRAMES; ++f) {
        if (!vq->ranges[f].count) continue;
        range_owners[f][vq->ranges[f].first] = NULL;
        vq->ranges[f].count = 0;
    }
}

static int finish_host_query(vk_query *vq, VkQueryResultFlags flags)
{
    uint64_t total = vq->retired_samples;
    for (int f = 0; f < FRAMES; ++f)
        if (!read_query_range(vq, f, flags, &total)) return 0;
    forget_query_ranges(vq);
    vq->owner->samples = total;
    vq->ready = 1;
    return 1;
}

static void harvest(uint32_t frame)
{
    if (host_reset_queries) {
        for (uint32_t s = 0; s < occlusion_used[frame]; ++s) {
            vk_query *vq = range_owners[frame][s];
            if (!vq) continue;
            read_query_range(vq, frame, VK_QUERY_RESULT_WAIT_BIT, &vq->retired_samples);
            vq->ranges[frame].count = 0;
            range_owners[frame][s] = NULL;
        }
    }
    while (pending_queries[frame]) {
        vk_query *vq = pending_queries[frame];
        pending_queries[frame] = vq->next_pending;
        vq->next_pending = NULL;
        if (host_reset_queries) {
            /* End was submitted no later than this fenced frame. */
            finish_host_query(vq, VK_QUERY_RESULT_WAIT_BIT);
            continue;
        }
        uint64_t total = 0;
        for (uint32_t i = 0; i < vq->slot_count; ++i) {
            uint64_t v = 0;
            if (vkGetQueryPoolResults(device, occlusion_pools[frame], vq->slots[i], 1, sizeof v, &v, sizeof v, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) total += v;
        }
        vq->owner->samples = total;
        vq->ready = 1;
        vq->slot_count = 0;
    }
}

static void unlink_pending(vk_query *vq)
{
    for (int f = 0; f < FRAMES; ++f)
        for (vk_query **p = &pending_queries[f]; *p; p = &(*p)->next_pending)
            if (*p == vq) { *p = vq->next_pending; vq->next_pending = NULL; return; }
}

static int vk_query_create(r10_device *d, r10_query *q)
{
    (void)d;
    vk_query *vq = (vk_query *)calloc(1, sizeof(vk_query));
    if (!vq) return 0;
    vq->owner = q;
    q->be = vq;
    if ((q->type == D3D10_QUERY_OCCLUSION || q->type == D3D10_QUERY_OCCLUSION_PREDICATE) && !occlusion_pools[0]) {
        for (int f = 0; f < FRAMES; ++f) {
            VkQueryPoolCreateInfo ci = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_OCCLUSION, QUERY_POOL_SIZE, 0 };
            VkResult r = vkCreateQueryPool(device, &ci, NULL, &occlusion_pools[f]);
            if (r != VK_SUCCESS) vk_failed(r, "vkCreateQueryPool for occlusion");
            if (host_reset_queries) {
                host_reset_queries(device, occlusion_pools[f], 0, QUERY_POOL_SIZE);
                occlusion_used[f] = 0;
            } else {
                occlusion_used[f] = QUERY_POOL_SIZE;  /* reset when this frame comes */
            }
        }
        /* The current slot's pool is reset by the upload commands, which run before the frame's. */
        if (!host_reset_queries) vkCmdResetQueryPool(uploads(), occlusion_pools[frame_index], 0, QUERY_POOL_SIZE);
        occlusion_used[frame_index] = 0;
    }
    return 1;
}

static void vk_query_destroy(r10_device *d, r10_query *q)
{
    (void)d;
    vk_query *vq = (vk_query *)q->be;
    if (active_occlusion == q) { if (cur.active) occlusion_pass_end(); active_occlusion = NULL; }
    if (vq) {
        unlink_pending(vq);
        if (host_reset_queries) forget_query_ranges(vq);
    }
    free(vq);
}

static void occlusion_pass_begin(void)
{
    if (!active_occlusion || !occlusion_pools[0]) return;
    vk_query *vq = (vk_query *)active_occlusion->be;
    if ((!host_reset_queries && vq->slot_count == 16) || occlusion_used[frame_index] >= QUERY_POOL_SIZE) return;
    uint32_t s = occlusion_used[frame_index]++;
    vkCmdBeginQuery(cmd, occlusion_pools[frame_index], s, 0);
    if (host_reset_queries) {
        if (!vq->ranges[frame_index].count) {
            vq->ranges[frame_index].first = s;
            range_owners[frame_index][s] = vq;
        }
        ++vq->ranges[frame_index].count;
        work_recorded = 1;
    } else {
        vq->slots[vq->slot_count++] = s;
    }
    vq->running_slot = s;
    vq->running = 1;
    cur.occlusion = active_occlusion;
}

static void occlusion_pass_end(void)
{
    if (!cur.occlusion) return;
    vk_query *vq = (vk_query *)cur.occlusion->be;
    if (vq->running) { vkCmdEndQuery(cmd, occlusion_pools[frame_index], vq->running_slot); vq->running = 0; }
    cur.occlusion = NULL;
}

static void vk_query_begin(r10_device *d, r10_query *q)
{
    (void)d;
    if (q->type != D3D10_QUERY_OCCLUSION && q->type != D3D10_QUERY_OCCLUSION_PREDICATE) return;
    vk_query *vq = (vk_query *)q->be;
    if (debug_flags() & 2048) { vq->slot_count = 0; vq->frame = frame_index; return; }   /* measurements: no GPU queries */
    if (active_occlusion && cur.active) occlusion_pass_end();
    unlink_pending(vq);
    if (host_reset_queries) {
        forget_query_ranges(vq);
        vq->retired_samples = 0;
    }
    vq->slot_count = 0;
    vq->running = 0;
    vq->ready = 0;
    vq->frame = frame_index;
    active_occlusion = q;
    if (cur.active) occlusion_pass_begin();
}

static void vk_query_end(r10_device *d, r10_query *q)
{
    (void)d;
    vk_query *vq = (vk_query *)q->be;
    vq->serial = q->type == D3D10_QUERY_EVENT && !work_recorded && !upload_used ? submit_serial - 1 : submit_serial;
    vq->pending_since = 0;
    vq->ready = 0;
    if (q->type == D3D10_QUERY_OCCLUSION || q->type == D3D10_QUERY_OCCLUSION_PREDICATE) {
        if (active_occlusion == q) { if (cur.active) occlusion_pass_end(); active_occlusion = NULL; }
        if (vq->frame != frame_index) vq->slot_count = 0;   /* begun in another frame: its slots belong to that pool */
        if (debug_flags() & 2048) { q->samples = 1000; vq->ready = 1; return; }
        if (host_reset_queries) {
            int recorded = 0;
            for (int f = 0; f < FRAMES; ++f) recorded |= vq->ranges[f].count;
            if (!recorded) { q->samples = vq->retired_samples; vq->ready = 2; return; }
        } else if (!vq->slot_count) { q->samples = 0; vq->ready = 2; return; }
        vq->next_pending = pending_queries[frame_index];
        pending_queries[frame_index] = vq;
    }
}

/* Whether the GPU finished submission `serial` (polls the fences, never waits). */
static int serial_done(uint64_t serial)
{
    if (serial <= completed_serial) return 1;
    if (done_map) {
        uint64_t done = done_marker_read();
        if (done > completed_serial && done < submit_serial) completed_serial = done;
        return serial <= completed_serial;
    }
    for (int i = 0; i < FRAMES; ++i) {
        vk_frame *f = &frames[i];
        if (!f->fence_count) continue;
        /* the fences of a frame signal in submission order: the last one completes the frame */
        uint64_t status_start = r10_now_ns();
        VkResult r = vkGetFenceStatus(device, f->fences[f->fence_count - 1]);
        if (r10_dev) r10_dev->stats.status_us += (uint32_t)((r10_now_ns() - status_start) / 1000);
        if (r != VK_SUCCESS && r != VK_NOT_READY) vk_failed(r, "vkGetFenceStatus");
        if (r == VK_SUCCESS && f->serial > completed_serial) completed_serial = f->serial;
    }
    return serial <= completed_serial;
}

/* ------------------------------------------------------------------ for r10_scene_dirty.c */
const uint8_t *r10_vk_constants(r10_resource *cb)
{
    const vk_buffer *b = buf(cb);
    return !b ? NULL : b->data ? b->data : r10_buffer_shadow(cb);
}
const uint8_t *r10_vk_static_bytes(r10_resource *vb)
{
    const vk_buffer *b = buf(vb);
    return b && !b->data && b->buffer ? b->mem.map : NULL;
}
static struct { VkBuffer buffer; vk_alloc mem; uint64_t serial; } pair_reads[R10_VK_PAIR_READS];
int r10_vk_pair_read(r10_resource *a, r10_resource *b)
{
    int t = 0;
    while (t < R10_VK_PAIR_READS && pair_reads[t].buffer) ++t;
    vk_image *im[2] = { img(a), img(b) };
    if (t == R10_VK_PAIR_READS || !im[0] || !im[0]->image || !im[1] || !im[1]->image) return -1;
    VkDeviceSize bytes = (VkDeviceSize)a->desc.width * a->desc.height * a->fmt->bytes;
    VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, 2 * bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
    if (vkCreateBuffer(device, &bi, NULL, &pair_reads[t].buffer) != VK_SUCCESS) { pair_reads[t].buffer = VK_NULL_HANDLE; return -1; }
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(device, pair_reads[t].buffer, &req);
    if ((!mem_alloc(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 1, MK_STAGING, &pair_reads[t].mem) &&
         !mem_alloc(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 1, MK_STAGING, &pair_reads[t].mem))) {
        vkDestroyBuffer(device, pair_reads[t].buffer, NULL);
        pair_reads[t].buffer = VK_NULL_HANDLE;
        return -1;
    }
    vkBindBufferMemory(device, pair_reads[t].buffer, pair_reads[t].mem.block->memory, pair_reads[t].mem.offset);
    work_recorded = 1;
    end_pass();
    for (int i = 0; i < 2; ++i) {
        VkImageLayout back = read_layout(im[i]);
        transition(cmd, im[i], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy region = { (VkDeviceSize)i * bytes, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { a->desc.width, a->desc.height, 1 } };
        vkCmdCopyImageToBuffer(cmd, im[i]->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, pair_reads[t].buffer, 1, &region);
        transition(cmd, im[i], back);
        im[i]->gpu_use = submit_serial;
    }
    VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    pair_reads[t].serial = submit_serial;
    return t;
}
const uint8_t *r10_vk_pair_ready(int ticket) { return serial_done(pair_reads[ticket].serial) ? pair_reads[ticket].mem.map : NULL; }
void r10_vk_pair_free(int ticket)
{
    dead_push(DEAD_BUFFER, (uint64_t)pair_reads[ticket].buffer, &pair_reads[ticket].mem);
    pair_reads[ticket].buffer = VK_NULL_HANDLE;
}

static int vk_query_poll(r10_device *d, r10_query *q, int flush)
{
    (void)d;
    vk_query *vq = (vk_query *)q->be;
    if (q->type == D3D10_QUERY_TIMESTAMP) { q->samples = r10_now_ns(); return 1; }
    if (vq->ready == 1) return 1;
    if (vq->serial >= submit_serial) {
        if (!flush) {
            if (host_reset_queries && (q->type == D3D10_QUERY_OCCLUSION || q->type == D3D10_QUERY_OCCLUSION_PREDICATE))
                ++query_profile.unsubmitted;
            return 0;
        }
        submit_partial();
    }
    if (host_reset_queries && vq->ready != 2 &&
        (q->type == D3D10_QUERY_OCCLUSION || q->type == D3D10_QUERY_OCCLUSION_PREDICATE)) {
        if (vq->serial >= submit_serial) return 0;
        if (!finish_host_query(vq, 0)) { ++query_profile.unavailable; return 0; }
        ++query_profile.available;
        if (!q->samples) ++query_profile.zero;
        unlink_pending(vq);
        return 1;
    }
    if (!serial_done(vq->serial)) {
        if (q->type != D3D10_QUERY_EVENT || !flush) return 0;
        /* ReduceMouseLag polls a flushing EVENT in a loop. Fall back to the actual fence if the marker
         * stops moving, and report a stuck GPU instead of returning S_FALSE indefinitely. */
        uint64_t now = r10_now_ns();
        if (!vq->pending_since) vq->pending_since = now;
        if (now - vq->pending_since < 1000000000ull) return 0;
        R10_LOG("Vulkan: delayed EVENT query, waiting for fence (submission %llu, completed %llu)",
                (unsigned long long)vq->serial, (unsigned long long)completed_serial);
        dl_dump(vq->serial);
        lost_wait_what = "EVENT query";
        wait_serial(vq->serial);
        lost_wait_what = "";
    }
    if (vq->ready == 2) return 1;
    if (q->type == D3D10_QUERY_OCCLUSION || q->type == D3D10_QUERY_OCCLUSION_PREDICATE) {
        uint64_t total = 0;
        for (uint32_t i = 0; i < vq->slot_count; ++i) {
            uint64_t v = 0;
            if (vkGetQueryPoolResults(device, occlusion_pools[vq->frame], vq->slots[i], 1, sizeof v, &v, sizeof v, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) total += v;
        }
        unlink_pending(vq);
        vq->slot_count = 0;
        q->samples = total;
    }
    vq->ready = 1;
    return 1;
}

static void vk_flush(r10_device *d) { (void)d; }

/* ------------------------------------------------------------------ present */
static VkDescriptorSet present_set;

static uint32_t vk_present_inner(r10_device *d, r10_resource *bb, uint32_t interval);
static uint32_t vk_present(r10_device *d, r10_resource *bb, uint32_t interval)
{
    uint64_t start = r10_now_ns();
    if (dl_diag()) {
        static uint64_t previous, report, maximum;
        static uint32_t samples;
        uint64_t gap = previous ? start - previous : 0;
        previous = start;
        if (gap > maximum) maximum = gap;
        ++samples;
        if (gap > 500000000ull) R10_LOG("VK_DL frame gap frame=%llu ms=%.3f", (unsigned long long)d->frame, gap / 1e6);
        if (start - report >= 5000000000ull) {
            R10_LOG("VK_DL frame_stats frame=%llu samples=%u max_gap_ms=%.3f skipped=%llu max_decal_indices=%u", (unsigned long long)d->frame, samples, maximum / 1e6, (unsigned long long)dl_skipped, dl_max_decal_indices);
            report = start; maximum = 0; samples = 0;
        }
    }
    uint32_t r = vk_present_inner(d, bb, interval);
    d->stats.present_ns += (uint32_t)(r10_now_ns() - start);
    return r;
}
/* The slot's fences have been waited for (next_frame): its set is free to be written again. */
static VkDescriptorSet present_set_of_slot(void)
{
    static VkDescriptorPool pool;
    static VkDescriptorSet sets[FRAMES];
    if (!sets[frame_index]) {
        VkDescriptorPoolSize size = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, FRAMES };
        VkDescriptorPoolCreateInfo ci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, FRAMES, 1, &size };
        if (!pool && vkCreateDescriptorPool(device, &ci, NULL, &pool) != VK_SUCCESS) return allocate_set(present_set_layout);
        VkDescriptorSetAllocateInfo ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, pool, 1, &present_set_layout };
        if (vkAllocateDescriptorSets(device, &ai, &sets[frame_index]) != VK_SUCCESS) return allocate_set(present_set_layout);
    }
    return sets[frame_index];
}
static VkImageView whole_upscale(vk_image *im, VkImageView source, uint32_t w, uint32_t h);
static uint32_t vk_present_inner(r10_device *d, r10_resource *bb, uint32_t interval)
{
    (void)interval;
    if (pipe_audit && d->frame % 60 == 0) {
        if (audit_file) fflush(audit_file);
        if (recipe_file) fflush(recipe_file);
    }
    if (host_reset_queries && d->frame % 120 == 0) {
        R10_LOG("PanVK occlusion polls: %u unsubmitted, %u unavailable, %u available (%u zero)",
                query_profile.unsubmitted, query_profile.unavailable, query_profile.available, query_profile.zero);
        memset(&query_profile, 0, sizeof query_profile);
    }
    pending_flush_resource(panvk_opt(PANVK_ATTACHMENT_LOADS) ? bb : NULL);
    end_pass();
    vk_image *im = img(bb);
    transition(cmd, im, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    vk_frame *f = &frames[frame_index];
    uint32_t index = 0;
    picture_w = bb->desc.width; picture_h = bb->desc.height;
    const int held = hold_picture(d);
    int have_image = !held && follow_window();
    VkResult r = VK_ERROR_OUT_OF_DATE_KHR;
    if (have_image) {
        uint64_t acquire_start = r10_now_ns();
        void_machine_lend_begin();
        r = vkAcquireNextImageKHR(device, swapchain, 2000000000ull, f->acquire, VK_NULL_HANDLE, &index);
        void_machine_lend_end();
        d->stats.wait_us += (uint32_t)((r10_now_ns() - acquire_start) / 1000);
        d->stats.acquire_us += (uint32_t)((r10_now_ns() - acquire_start) / 1000);
        vk_lost(r, "vkAcquireNextImageKHR");
        if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_ERROR_SURFACE_LOST_KHR) { swap_broken = 1; have_image = 0; }
        else if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) { R10_LOG("Vulkan: acquire %d", r); have_image = 0; }
    }
    if (have_image) {
        VkSemaphore done = swap_images[index].done;
        /* The present pass: letterboxed and rotated for the pre-transform. */
        VkDescriptorSet set = heap_bits(4) ? present_set_of_slot() : allocate_set(present_set_layout);
        VkDescriptorImageInfo ii = { present_sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        /* A view of the back buffer (created once per back buffer image). */
        static VkImage bb_image;
        static VkImageView bb_view;
        if (bb_image != im->image) {
            if (bb_view) dead_push(DEAD_VIEW, (uint64_t)bb_view, NULL);
            VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, im->image, VK_IMAGE_VIEW_TYPE_2D, im->format,
                                         { 0, 0, 0, 0 }, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
            vkCreateImageView(device, &vi, NULL, &bb_view);
            bb_image = im->image;
        }
        int rotated = swap_transform == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR || swap_transform == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR;
        uint32_t lw = rotated ? swap_h : swap_w, lh = rotated ? swap_w : swap_h;
        int32_t x, y, w2, h2;
        r10_fit(bb->desc.width, bb->desc.height, lw, lh, &x, &y, &w2, &h2);
        VkImageView whole_picture = whole_upscale(im, bb_view, (uint32_t)w2, (uint32_t)h2);
        ii.imageView = whole_picture ? whole_picture : bb_view;
        VkWriteDescriptorSet w = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, set, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii, NULL, NULL };
        vkUpdateDescriptorSets(device, 1, &w, 0, NULL);
        present_set = set;
        float pc[8];
        float sx = (float)w2 / (float)lw, sy = (float)h2 / (float)lh;
        float ox = ((float)x + (float)w2 * 0.5f) / (float)lw * 2.0f - 1.0f, oy = ((float)y + (float)h2 * 0.5f) / (float)lh * 2.0f - 1.0f;
        switch (swap_transform) {
        case VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR: pc[0] = 0; pc[1] = -1; pc[2] = 1; pc[3] = 0; break;
        case VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR: pc[0] = -1; pc[1] = 0; pc[2] = 0; pc[3] = -1; break;
        case VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR: pc[0] = 0; pc[1] = 1; pc[2] = -1; pc[3] = 0; break;
        default: pc[0] = 1; pc[1] = 0; pc[2] = 0; pc[3] = 1; break;
        }
        pc[4] = sx; pc[5] = sy; pc[6] = ox; pc[7] = oy;
        VkClearValue black = { { { 0, 0, 0, 1 } } };
        VkRenderPassBeginInfo bi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, present_pass, swap_images[index].framebuffer,
                                     { { 0, 0 }, { swap_w, swap_h } }, 1, &black };
        int open = op_timer_begin("present pass", swap_w, swap_h);
        vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, present_pipeline);
        VkViewport vp = { 0, 0, (float)swap_w, (float)swap_h, 0, 1 };
        VkRect2D sc = { { 0, 0 }, { swap_w, swap_h } };
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &sc);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, present_layout, 0, 1, &set, 0, NULL);
        vkCmdPushConstants(cmd, present_layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 32, pc);
        float curve[24];
        r10_gamma_curve(curve);
        if (hdr_live() && hdr_frame == d->frame + 1) curve[1] += 2.0f;
        vkCmdPushConstants(cmd, present_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 32, 96, curve);
        vkCmdDraw(cmd, 4, 1, 0, 0);
        vkCmdEndRenderPass(cmd);
        op_timer_end(open);
        im->gpu_use = submit_serial;
        if (gpu_timer_pool && f->timed == 1) {
            vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, gpu_timer_pool, 2 * frame_index + 1);
            f->timed = 2;
        }
        submit(f->acquire, done);
        present_submitted = vkd_position();
        /* The limiter below gives the machine to every guest thread (r10_pace_frame sleeps inside
         * void_blocking_begin), and the game's texture streaming thread issues CopySubresourceRegion at any
         * time: what it records goes to a new command buffer of this frame slot, never into the one just
         * submitted (recording into a pending command buffer crashed the Adreno 650's driver, RMX3371). */
        begin_frame_commands();
        d->st.dirty = R10_DIRTY_ALL;
        probe_report();
        r10_pace_frame(swap_present_mode == VK_PRESENT_MODE_FIFO_KHR ? "fifo" : "mailbox",
                       swapchain && !swap_broken && swap_present_mode == VK_PRESENT_MODE_FIFO_KHR);
        if (!present_handoff(index, done)) {
            VkPresentInfoKHR pi = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, NULL, 1, &done, 1, &swapchain, &index, NULL };
            uint64_t present_start = r10_now_ns();
            vkd_drain();
            r = vkQueuePresentKHR(queue, &pi);
            if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) r10_note_present();
            vk_lost(r, "vkQueuePresentKHR");
            d->stats.wait_us += (uint32_t)((r10_now_ns() - present_start) / 1000);
            d->stats.queue_present_us += (uint32_t)((r10_now_ns() - present_start) / 1000);
            if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_ERROR_SURFACE_LOST_KHR) swap_broken = 1;
            else if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) R10_LOG("Vulkan: present %d", r);
        } else d->stats.queue_present_us += __atomic_exchange_n(&present_worker_us, 0, __ATOMIC_RELAXED);
    } else {
        submit(VK_NULL_HANDLE, VK_NULL_HANDLE);
        begin_frame_commands();
        d->st.dirty = R10_DIRTY_ALL;
        r10_pace_frame(swap_present_mode == VK_PRESENT_MODE_FIFO_KHR ? "fifo" : "mailbox", 0);
    }
    /* Work other threads recorded meanwhile is submitted before the next frame's; an empty command buffer is
     * reset with its frame slot. */
    if (work_recorded || upload_used) submit(VK_NULL_HANDLE, VK_NULL_HANDLE);
    next_frame();
    d->st.dirty = R10_DIRTY_ALL;
    static uint64_t saved;
    if (d->frame - saved >= 900 || (saved == 0 && d->frame == 600)) {
        /* New pipelines since the last save go to the file on a worker (save_pipeline_cache_async). */
        save_pipeline_cache_async();
        saved = d->frame;
    }
    return have_image || held ? 0 : DXGI_STATUS_OCCLUDED_;
}

/* r10_backend.read_region: the rectangle into a host buffer, the commands so far submitted and waited for (the
 * research camera's photo, once a shot). */
static uint8_t *vk_read_region(r10_device *d, r10_resource *r, uint32_t sub, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    (void)d;
    vk_image *im = img(r);
    if (!im || !im->image || im->lazy || im->decoded || im->converted || im->depth_kind || r->desc.dim != R10_DIM_TEXTURE2D ||
        r->desc.samples > 1 || sub >= r->subresources)
        return NULL;
    int b_order;
    switch (im->format) {
    case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R8G8B8A8_SRGB: b_order = 0; break;
    case VK_FORMAT_B8G8R8A8_UNORM: case VK_FORMAT_B8G8R8A8_SRGB: b_order = 1; break;
    default: return NULL;   /* a substituted wider target, or not 8-bit four-channel */
    }
    uint32_t lw, lh, ld;
    r10_subresource_size(r, sub, &lw, &lh, &ld);
    if (!w || !h || x >= lw || y >= lh || w > lw - x || h > lh - y) return NULL;
    VkDeviceSize bytes = (VkDeviceSize)w * h * 4;
    VkBuffer buffer = VK_NULL_HANDLE;
    vk_alloc mem = { 0 };
    VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                              VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
    if (vkCreateBuffer(device, &bi, NULL, &buffer) != VK_SUCCESS) return NULL;
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(device, buffer, &req);
    if (!mem_alloc(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 1, MK_STAGING, &mem) &&
        !mem_alloc(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 1, MK_STAGING, &mem)) {
        vkDestroyBuffer(device, buffer, NULL);
        return NULL;
    }
    vkBindBufferMemory(device, buffer, mem.block->memory, mem.offset);
    work_recorded = 1;
    pending_flush_resource(r);
    end_pass();
    uint32_t mip = sub % r->desc.mips, layer = sub / r->desc.mips;
    transition(cmd, im, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy region = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, mip, layer, 1 }, { (int32_t)x, (int32_t)y, 0 }, { w, h, 1 } };
    vkCmdCopyImageToBuffer(cmd, im->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &region);
    VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    transition(cmd, im, read_layout(im));
    uint64_t serial = submit_serial;
    im->gpu_use = serial;
    submit_partial();
    wait_serial(serial);
    uint8_t *out = (uint8_t *)malloc((size_t)bytes);
    if (out) {
        memcpy(out, mem.map, (size_t)bytes);
        if (b_order != (r->fmt->bgra != 0))
            for (size_t i = 0; i < (size_t)bytes; i += 4) { uint8_t t = out[i]; out[i] = out[i + 2]; out[i + 2] = t; }
    }
    dead_push(DEAD_BUFFER, (uint64_t)buffer, &mem);
    return out;
}

static void vk_layout_destroy(r10_device *d, r10_layout *l) { (void)d; (void)l; }
static void vk_state_destroy(r10_device *d, r10_state_object *s) { (void)d; (void)s; }

/* ------------------------------------------------------------------ AMD FSR1 */
/* The render scale draws the scene's tonemap into the top-left sw x sh of the back buffer; EASU upscales it
 * into an image of the back buffer's size, RCAS sharpens that back into the back buffer before the HUD. */
static VkDescriptorSetLayout fsr_set_layout;
static VkPipelineLayout fsr_layout;
static VkPipeline fsr_easu_pipe, fsr_rcas_pipe;
static VkRenderPass fsr_pass;
static VkSampler fsr_sampler;
static VkFormat fsr_format;
static int fsr_failed;
static vk_image fsr_temp;
static VkImageView fsr_temp_view, fsr_bb_view;
static VkFramebuffer fsr_temp_fb, fsr_bb_fb;
static VkImage fsr_bb_image;

static VkPipeline fsr_pipeline(VkShaderModule vs, VkShaderModule fs)
{
    VkPipelineShaderStageCreateInfo stages[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", NULL },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", NULL } };
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0,
                                                  VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE };
    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL };
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE; rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
    VkPipelineColorBlendAttachmentState att = { 0 };
    att.colorWriteMask = 0xF;
    VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, VK_FALSE,
                                               VK_LOGIC_OP_COPY, 1, &att, { 0, 0, 0, 0 } };
    VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dy = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2, dyn };
    VkGraphicsPipelineCreateInfo pi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, NULL, 0, 2, stages, &vi, &ia, NULL, &vp,
                                        &rs, &ms, &ds, &cb, &dy, fsr_layout, fsr_pass, 0, VK_NULL_HANDLE, -1 };
    VkPipeline pipe = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(device, pipeline_cache, 1, &pi, NULL, &pipe) != VK_SUCCESS) return VK_NULL_HANDLE;
    return pipe;
}

/* What the passes of FSR 1 and SGSR 1 share: one sampled image, 64 bytes of constants, one colour target. */
static int upscale_prepare(VkFormat format)
{
    if (!fsr_sampler) {
        VkDescriptorSetLayoutBinding b = { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL };
        VkDescriptorSetLayoutCreateInfo sl = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 1, &b };
        VkPushConstantRange range = { VK_SHADER_STAGE_FRAGMENT_BIT, 0, 64 };
        VkPipelineLayoutCreateInfo pl = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &fsr_set_layout, 1, &range };
        VkSamplerCreateInfo si = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
        si.magFilter = si.minFilter = VK_FILTER_LINEAR;
        si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        si.maxLod = 0.25f;
        if (vkCreateDescriptorSetLayout(device, &sl, NULL, &fsr_set_layout) != VK_SUCCESS ||
            vkCreatePipelineLayout(device, &pl, NULL, &fsr_layout) != VK_SUCCESS ||
            vkCreateSampler(device, &si, NULL, &fsr_sampler) != VK_SUCCESS) {
            fsr_sampler = VK_NULL_HANDLE;
            return 0;
        }
    }
    pass_key k;
    memset(&k, 0, sizeof k);
    k.color[0] = (uint32_t)format;
    k.color_count = 1;
    k.color_load[0] = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    fsr_pass = render_pass(&k);
    return fsr_pass != VK_NULL_HANDLE;
}

static int fsr_prepare(VkFormat format)
{
    if (fsr_easu_pipe && fsr_format == format) return 1;
    if (fsr_failed) return 0;
    if (!upscale_prepare(format)) { fsr_failed = 1; return 0; }
    VkShaderModule vs = module_from(r10_fsr_vert, sizeof r10_fsr_vert);
    VkShaderModule easu = half_shaders && (debug_flags() & 8192) ? module_from(r10_fsr_easu_half_frag, sizeof r10_fsr_easu_half_frag)
                                                                 : module_from(r10_fsr_easu_frag, sizeof r10_fsr_easu_frag);
    VkShaderModule rcas = module_from(r10_fsr_rcas_frag, sizeof r10_fsr_rcas_frag);
    if (fsr_easu_pipe) { present_drain(); vkDeviceWaitIdle(device); vkDestroyPipeline(device, fsr_easu_pipe, NULL); vkDestroyPipeline(device, fsr_rcas_pipe, NULL); }
    fsr_easu_pipe = vs && easu ? fsr_pipeline(vs, easu) : VK_NULL_HANDLE;
    fsr_rcas_pipe = vs && rcas ? fsr_pipeline(vs, rcas) : VK_NULL_HANDLE;
    if (vs) vkDestroyShaderModule(device, vs, NULL);
    if (easu) vkDestroyShaderModule(device, easu, NULL);
    if (rcas) vkDestroyShaderModule(device, rcas, NULL);
    if (!fsr_easu_pipe || !fsr_rcas_pipe || !fsr_pass) {
        fsr_failed = 1;
        R10_LOG("Vulkan: FSR1 unavailable; the render scale stretches the scene bilinearly");
        return 0;
    }
    fsr_format = format;
    R10_LOG("Vulkan: FSR1 EASU (%s)/RCAS ready (format %d)", half_shaders && (debug_flags() & 8192) ? "fp16" : "fp32", (int)format);
    return 1;
}

static VkImageView fsr_view(VkImage image, VkFormat format)
{
    VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, image, VK_IMAGE_VIEW_TYPE_2D, format,
                                 { VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                                   VK_COMPONENT_SWIZZLE_IDENTITY }, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    VkImageView view = VK_NULL_HANDLE;
    vkCreateImageView(device, &vi, NULL, &view);
    return view;
}

static void fsr_targets_free(void)
{
    if (!fsr_temp.image && !fsr_bb_image) return;
    present_drain();
    vkDeviceWaitIdle(device);   /* a resize: nothing of the old targets may be in flight */
    if (fsr_temp_fb) vkDestroyFramebuffer(device, fsr_temp_fb, NULL);
    if (fsr_bb_fb) vkDestroyFramebuffer(device, fsr_bb_fb, NULL);
    if (fsr_temp_view) vkDestroyImageView(device, fsr_temp_view, NULL);
    if (fsr_bb_view) vkDestroyImageView(device, fsr_bb_view, NULL);
    if (fsr_temp.image) { vkDestroyImage(device, fsr_temp.image, NULL); mem_free(&fsr_temp.mem); }
    memset(&fsr_temp, 0, sizeof fsr_temp);
    fsr_temp_fb = fsr_bb_fb = VK_NULL_HANDLE;
    fsr_temp_view = fsr_bb_view = VK_NULL_HANDLE;
    fsr_bb_image = VK_NULL_HANDLE;
}

/* An image of one level for the upscalers: 1 when `im` holds it. */
static int upscale_image(vk_image *im, VkFormat format, uint32_t w, uint32_t h, VkImageUsageFlags usage)
{
    VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, format, { w, h, 1 },
                             1, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL, usage, VK_SHARING_MODE_EXCLUSIVE, 0, NULL,
                             VK_IMAGE_LAYOUT_UNDEFINED };
    memset(im, 0, sizeof *im);
    if (vkCreateImage(device, &ci, NULL, &im->image) != VK_SUCCESS) { im->image = VK_NULL_HANDLE; return 0; }
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(device, im->image, &req);
    if (!mem_alloc(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, MK_TARGET, &im->mem)) {
        vkDestroyImage(device, im->image, NULL);
        im->image = VK_NULL_HANDLE;
        return 0;
    }
    vkBindImageMemory(device, im->image, im->mem.block->memory, im->mem.offset);
    im->format = im->unorm_format = format;
    im->aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    im->layout = VK_IMAGE_LAYOUT_UNDEFINED;
    im->width = w; im->height = h; im->depth = 1; im->mips = 1; im->layers = 1;
    return 1;
}

/* Images of the back buffer's size: the temporary EASU target and the framebuffers of both passes. */
static int fsr_targets(vk_image *bb)
{
    if (fsr_bb_image == bb->image && fsr_temp.image && fsr_temp.width == bb->width && fsr_temp.height == bb->height &&
        fsr_temp.format == bb->format)
        return 1;
    fsr_targets_free();
    if (!upscale_image(&fsr_temp, bb->format, bb->width, bb->height, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT))
        return 0;
    fsr_temp_view = fsr_view(fsr_temp.image, bb->format);
    fsr_bb_view = fsr_view(bb->image, bb->format);
    VkFramebufferCreateInfo fi = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, fsr_pass, 1, &fsr_temp_view, bb->width, bb->height, 1 };
    vkCreateFramebuffer(device, &fi, NULL, &fsr_temp_fb);
    fi.pAttachments = &fsr_bb_view;
    vkCreateFramebuffer(device, &fi, NULL, &fsr_bb_fb);
    fsr_bb_image = bb->image;
    return fsr_temp_view && fsr_bb_view && fsr_temp_fb && fsr_bb_fb;
}

static int fsr_pass_run(VkFramebuffer fb, VkPipeline pipe, VkImageView source, uint32_t w, uint32_t h, const uint32_t *con)
{
    VkDescriptorSet set = allocate_set(fsr_set_layout);
    if (!set) return 0;
    VkDescriptorImageInfo ii = { fsr_sampler, source, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkWriteDescriptorSet w1 = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, set, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii, NULL, NULL };
    vkUpdateDescriptorSets(device, 1, &w1, 0, NULL);
    VkRenderPassBeginInfo bi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, fsr_pass, fb, { { 0, 0 }, { w, h } }, 0, NULL };
    int timed = r10_dev && r10_dev->tracing && pass_timer_pool && pass_timer_count < PASS_TIMERS;
    if (timed) {
        vkCmdResetQueryPool(cmd, pass_timer_pool, 2 * pass_timer_count, 2);
        vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, pass_timer_pool, 2 * pass_timer_count);
        memset(&pass_info[pass_timer_count], 0, sizeof pass_info[0]);
        pass_info[pass_timer_count].color = 9999; pass_info[pass_timer_count].w = w; pass_info[pass_timer_count].h = h;
    }
    vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    VkViewport vp = { 0, 0, (float)w, (float)h, 0, 1 };
    VkRect2D sc = { { 0, 0 }, { w, h } };
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &sc);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, fsr_layout, 0, 1, &set, 0, NULL);
    vkCmdPushConstants(cmd, fsr_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 64, con);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRenderPass(cmd);
    if (timed) { vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pass_timer_pool, 2 * pass_timer_count + 1); ++pass_timer_count; }
    return 1;
}

/* ------------------------------------------------------------------ Snapdragon GSR 1 */
/* The scene's region of the back buffer is copied into an image of its own size - the sampler's clamp then ends the twelve
 * taps at the scene's edge - and one pass upscales that over the whole back buffer before the HUD. */
static VkPipeline sgsr_pipe;
static VkFormat sgsr_format;
static int sgsr_failed;
static vk_image sgsr_scene;
static VkImageView sgsr_scene_view, sgsr_bb_view;
static VkFramebuffer sgsr_fb;
static VkImage sgsr_bb_image;
static uint32_t sgsr_bb_w, sgsr_bb_h;

static int sgsr_prepare(VkFormat format)
{
    if (sgsr_pipe && sgsr_format == format) return 1;
    if (sgsr_failed) return 0;
    if (sgsr_pipe) { present_drain(); vkDeviceWaitIdle(device); vkDestroyPipeline(device, sgsr_pipe, NULL); sgsr_pipe = VK_NULL_HANDLE; }
    if (upscale_prepare(format)) {
        VkShaderModule vs = module_from(r10_fsr_vert, sizeof r10_fsr_vert), fs = module_from(r10_sgsr1_frag, sizeof r10_sgsr1_frag);
        sgsr_pipe = vs && fs ? fsr_pipeline(vs, fs) : VK_NULL_HANDLE;
        if (vs) vkDestroyShaderModule(device, vs, NULL);
        if (fs) vkDestroyShaderModule(device, fs, NULL);
    }
    if (!sgsr_pipe) {
        sgsr_failed = 1;
        R10_LOG("Vulkan: SGSR1 unavailable; the render scale stretches the scene bilinearly");
        return 0;
    }
    sgsr_format = format;
    R10_LOG("Vulkan: SGSR1 ready (format %d)", (int)format);
    return 1;
}

static void sgsr_targets_free(void)
{
    if (!sgsr_scene.image && !sgsr_bb_image) return;
    present_drain();
    vkDeviceWaitIdle(device);
    if (sgsr_fb) vkDestroyFramebuffer(device, sgsr_fb, NULL);
    if (sgsr_scene_view) vkDestroyImageView(device, sgsr_scene_view, NULL);
    if (sgsr_bb_view) vkDestroyImageView(device, sgsr_bb_view, NULL);
    if (sgsr_scene.image) { vkDestroyImage(device, sgsr_scene.image, NULL); mem_free(&sgsr_scene.mem); }
    memset(&sgsr_scene, 0, sizeof sgsr_scene);
    sgsr_fb = VK_NULL_HANDLE;
    sgsr_scene_view = sgsr_bb_view = VK_NULL_HANDLE;
    sgsr_bb_image = VK_NULL_HANDLE;
}

static int sgsr_targets(vk_image *bb, uint32_t sw, uint32_t sh, int bilinear)
{
    if (sgsr_bb_image == bb->image && sgsr_bb_w == bb->width && sgsr_bb_h == bb->height && sgsr_scene.image &&
        sgsr_scene.width == sw && sgsr_scene.height == sh && sgsr_scene.format == bb->format && (bilinear || sgsr_fb))
        return 1;
    sgsr_targets_free();
    if (!upscale_image(&sgsr_scene, bb->format, sw, sh, VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                       VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT)) return 0;
    if (bilinear) {
        sgsr_bb_image = bb->image;
        sgsr_bb_w = bb->width; sgsr_bb_h = bb->height;
        return 1;
    }
    sgsr_scene_view = fsr_view(sgsr_scene.image, bb->format);
    sgsr_bb_view = fsr_view(bb->image, bb->format);
    VkFramebufferCreateInfo fi = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, fsr_pass, 1, &sgsr_bb_view, bb->width, bb->height, 1 };
    if (!sgsr_scene_view || !sgsr_bb_view || vkCreateFramebuffer(device, &fi, NULL, &sgsr_fb) != VK_SUCCESS) {
        sgsr_fb = VK_NULL_HANDLE;
        sgsr_targets_free();
        return 0;
    }
    sgsr_bb_image = bb->image;
    sgsr_bb_w = bb->width; sgsr_bb_h = bb->height;
    return 1;
}

static int scene_upscale(r10_device *d, r10_resource *bb, uint32_t sw, uint32_t sh, int bilinear)
{
    if (!bb) return bilinear || sgsr_pipe || sgsr_prepare(VK_FORMAT_R8G8B8A8_UNORM);
    vk_image *im = img(bb);
    if (!im || !im->image || im->depth_kind || (im->lazy && !image_ready(im)) || sw > im->width || sh > im->height ||
        (!bilinear && !sgsr_prepare(im->format)) || !sgsr_targets(im, sw, sh, bilinear))
        return 0;
    work_recorded = 1;
    pending_flush_resource(bb);
    end_pass();
    uint32_t con[16] = { 0 };
    r10_sgsr_constants(con, (float)sw, (float)sh, (float)im->width, (float)im->height);
    int timed = op_timer_begin(bilinear ? "bilinear copy" : "sgsr1 copy", sw, sh);
    transition(cmd, im, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    sgsr_scene.layout = VK_IMAGE_LAYOUT_UNDEFINED;   /* all of it is written */
    transition(cmd, &sgsr_scene, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageCopy region = { { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { sw, sh, 1 } };
    vkCmdCopyImage(cmd, im->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, sgsr_scene.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    if (bilinear) {
        transition(cmd, &sgsr_scene, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        transition(cmd, im, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkImageBlit blit = { { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { {0, 0, 0}, {(int32_t)sw, (int32_t)sh, 1} },
                             { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { {0, 0, 0}, {(int32_t)im->width, (int32_t)im->height, 1} } };
        vkCmdBlitImage(cmd, sgsr_scene.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, im->image,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
        transition(cmd, im, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        im->gpu_use = submit_serial;
        op_timer_end(timed);
        return 1;
    }
    transition(cmd, &sgsr_scene, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    transition(cmd, im, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    op_timer_end(timed);
    bound = VK_NULL_HANDLE;
    bound_sets.set = VK_NULL_HANDLE;
    d->st.dirty = R10_DIRTY_ALL;
    im->gpu_use = submit_serial;
    return fsr_pass_run(sgsr_fb, sgsr_pipe, sgsr_scene_view, im->width, im->height, con);
}

static int vk_upscale(r10_device *d, int mode, r10_resource *bb, uint32_t sw, uint32_t sh, float sharpness)
{
    if (mode == R10_UPSCALE_SGSR1 || mode == R10_UPSCALE_BILINEAR) {
        if (bb) fsr_targets_free();   /* the player chose the other upscaler */
        return scene_upscale(d, bb, sw, sh, mode == R10_UPSCALE_BILINEAR);
    }
    if (mode != R10_UPSCALE_FSR1) return 0;
    if (bb) sgsr_targets_free();
    if (!bb) return fsr_failed ? 0 : fsr_prepare(VK_FORMAT_R8G8B8A8_UNORM);
    vk_image *im = img(bb);
    if (!im || !im->image || im->depth_kind || (im->lazy && !image_ready(im)) || !fsr_prepare(im->format) || !fsr_targets(im)) return 0;
    work_recorded = 1;
    pending_flush_resource(bb);
    end_pass();
    uint32_t easu[16], rcas[16] = { 0 };
    r10_fsr_constants(easu, rcas, (float)sw, (float)sh, (float)im->width, (float)im->height, (float)im->width, (float)im->height,
                      sharpness);
    transition(cmd, im, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    transition(cmd, &fsr_temp, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    bound = VK_NULL_HANDLE;   /* also when the second pass gets no descriptor set */
    bound_sets.set = VK_NULL_HANDLE;
    d->st.dirty = R10_DIRTY_ALL;
    if (!fsr_pass_run(fsr_temp_fb, fsr_easu_pipe, fsr_bb_view, im->width, im->height, easu)) return 0;
    fsr_temp.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    transition(cmd, &fsr_temp, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    transition(cmd, im, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    if (!fsr_pass_run(fsr_bb_fb, fsr_rcas_pipe, fsr_temp_view, im->width, im->height, rcas)) return 0;
    im->gpu_use = submit_serial;
    return 1;
}

/* ------------------------------------------------------------------ the whole picture at present */
/* With the setting "Game resolution" below 100 % the game draws its whole picture, HUD included, smaller than the window. With an
 * upscaler chosen it is enlarged here to its size in the window, and the present pass then only turns it (and applies the gamma). */
static vk_image whole_out, whole_easu;
static VkImageView whole_out_view, whole_easu_view;
static VkFramebuffer whole_out_fb, whole_easu_fb;

static void whole_free(void)
{
    if (!whole_out.image && !whole_easu.image) return;
    present_drain();
    vkDeviceWaitIdle(device);
    if (whole_out_fb) vkDestroyFramebuffer(device, whole_out_fb, NULL);
    if (whole_easu_fb) vkDestroyFramebuffer(device, whole_easu_fb, NULL);
    if (whole_out_view) vkDestroyImageView(device, whole_out_view, NULL);
    if (whole_easu_view) vkDestroyImageView(device, whole_easu_view, NULL);
    if (whole_out.image) { vkDestroyImage(device, whole_out.image, NULL); mem_free(&whole_out.mem); }
    if (whole_easu.image) { vkDestroyImage(device, whole_easu.image, NULL); mem_free(&whole_easu.mem); }
    memset(&whole_out, 0, sizeof whole_out);
    memset(&whole_easu, 0, sizeof whole_easu);
    whole_out_fb = whole_easu_fb = VK_NULL_HANDLE;
    whole_out_view = whole_easu_view = VK_NULL_HANDLE;
}

static int whole_target(vk_image *im, VkImageView *view, VkFramebuffer *fb, VkFormat format, uint32_t w, uint32_t h)
{
    if (!upscale_image(im, format, w, h, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT)) return 0;
    *view = fsr_view(im->image, format);
    VkFramebufferCreateInfo fi = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, fsr_pass, 1, view, w, h, 1 };
    return *view && vkCreateFramebuffer(device, &fi, NULL, fb) == VK_SUCCESS;
}

static int whole_pass(vk_image *to, VkFramebuffer fb, VkPipeline pipe, VkImageView source, const uint32_t *con)
{
    to->layout = VK_IMAGE_LAYOUT_UNDEFINED;   /* all of it is written */
    transition(cmd, to, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    int ok = fsr_pass_run(fb, pipe, source, to->width, to->height, con);
    transition(cmd, to, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    return ok;
}

/* The enlarged picture, or none: the present pass takes the back buffer. */
static VkImageView whole_upscale(vk_image *im, VkImageView source, uint32_t w, uint32_t h)
{
    static int failed, reported;
    int mode = hdr_live() ? 0 : r10_picture_upscaler(im->width, im->height, w, h);   /* HDR: the picture's alpha holds brightness */
    if (mode != R10_UPSCALE_FSR1 && mode != R10_UPSCALE_SGSR1) mode = 0;
    if (!mode || mode == failed) {
        whole_free();
        reported = 0;
        return VK_NULL_HANDLE;
    }
    int fsr = mode == R10_UPSCALE_FSR1, ok = fsr ? fsr_prepare(im->format) : sgsr_prepare(im->format);
    if (ok && (!whole_out.image || whole_out.width != w || whole_out.height != h || whole_out.format != im->format || !whole_easu.image != !fsr)) {
        whole_free();
        ok = whole_target(&whole_out, &whole_out_view, &whole_out_fb, im->format, w, h) &&
             (!fsr || whole_target(&whole_easu, &whole_easu_view, &whole_easu_fb, im->format, w, h));
        reported = 0;
    }
    uint32_t con[16] = { 0 };
    if (ok && fsr) {
        uint32_t rcas[16] = { 0 };
        r10_fsr_constants(con, rcas, (float)im->width, (float)im->height, (float)im->width, (float)im->height, (float)w, (float)h, 0.2f);
        ok = whole_pass(&whole_easu, whole_easu_fb, fsr_easu_pipe, source, con) && whole_pass(&whole_out, whole_out_fb, fsr_rcas_pipe, whole_easu_view, rcas);
    } else if (ok) {
        r10_sgsr_constants(con, (float)im->width, (float)im->height, (float)w, (float)h);
        ok = whole_pass(&whole_out, whole_out_fb, sgsr_pipe, source, con);
    }
    if (reported != mode) R10_LOG("Vulkan: %s of the whole picture %ux%u -> %ux%u%s", fsr ? "FSR1" : "SGSR1", im->width, im->height, w, h, ok ? "" : ": FAILED, stretched");
    reported = mode;
    if (ok) return whole_out_view;
    failed = mode;
    return VK_NULL_HANDLE;
}

/* The statistics' memory line: the device memory blocks (64 MiB blocks are kept once allocated) and what the
 * allocations in them hold. */
static void vk_memory_line(char *out, size_t size)
{
    uint64_t linear = 0, optimal = 0, used = 0, dedicated = 0;
    uint32_t count = 0;
    for (vk_block *b = blocks; b; b = b->next) {
        ++count;
        if (b->linear) linear += b->size; else optimal += b->size;
        if (b->own) dedicated += b->size;
        used += b->used;
    }
    int n = snprintf(out, size, "Vulkan %llu MiB in %u blocks (%llu MiB buffers, %llu MiB images, %llu MiB own), %llu MiB used:",
                     (unsigned long long)((linear + optimal) >> 20), count, (unsigned long long)(linear >> 20),
                     (unsigned long long)(optimal >> 20), (unsigned long long)(dedicated >> 20), (unsigned long long)(used >> 20));
    for (int k = 0; k < MK_KINDS && n > 0 && (size_t)n < size; ++k)
        n += snprintf(out + n, size - (size_t)n, "%s %s %.1f MiB (%u)", k ? "," : "", mk_name[k], (double)mk_bytes[k] / 1048576.0,
                      mk_count[k]);
    if (n > 0 && (size_t)n < size)
        snprintf(out + n, size - (size_t)n, "; ring peak %.1f MiB per frame (chunks %u MiB), %u blocks released, %u shader modules, "
                 "%u targets without memory (%.1f MiB)", (double)ring_peak_bytes / 1048576.0, ring_base >> 20, blocks_released,
                 __atomic_load_n(&shader_modules, __ATOMIC_RELAXED), lazy_waiting, (double)lazy_waiting_bytes / 1048576.0);
    ring_peak_bytes = 0;
}

r10_backend r10_vulkan_backend = {
    "Vulkan", vk_init, vk_shutdown, 0,
    vk_resource_create, vk_resource_destroy, vk_resource_update, vk_resource_read, vk_copy, vk_resolve, vk_generate_mips,
    vk_view_create, vk_view_destroy, vk_sampler_create, vk_sampler_destroy, vk_shader_create, vk_shader_destroy,
    vk_layout_destroy, vk_state_destroy, vk_clear_rtv, vk_clear_dsv, vk_draw, vk_query_create, vk_query_destroy,
    vk_query_begin, vk_query_end, vk_query_poll, vk_flush, vk_present, vk_read_region, vk_upscale,
    vk_samples, 0, vk_resource_store, vk_memory_line, vk_buffer_read, vk_warm_progress,
};
