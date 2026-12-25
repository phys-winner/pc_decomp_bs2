/* BIOSHOCK_DEPTH_UNREAD in android/render10/r10_vulkan.c: the real functions (cut out by tests/test_depth_unread.py into cut.inc)
 * against a small model of a GPU. An image is one number, a depth draw writes a new one. What every draw must read is noted when
 * the game asks for it, and compared when the submitted command buffers run in their order. Layouts and buffer states are checked too.
 * Usage: test_depth_unread <mode 0..3> <seed> <pictures> */
#include <stdarg.h>
#define VK_NO_PROTOTYPES
#include "vulkan/vulkan_core.h"
#include "r10.h"

static uint64_t rng;
static uint32_t rnd(uint32_t n) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (uint32_t)((rng >> 11) % n); }
static int test_mode, failures;
static uint64_t reads_checked, reads_wrong, copies_run, spoils_run;
static char last_line[600];
void void_log(const char *format, ...) { va_list a; va_start(a, format); vsnprintf(last_line, sizeof last_line, format, a); va_end(a); if (strstr(last_line, "WRONG")) ++failures; }
int r10_env_int(const char *name, int fallback, int lo, int hi) { (void)lo; (void)hi; return strcmp(name, "BIOSHOCK_DEPTH_UNREAD") ? fallback : test_mode; }
static void fail(const char *what) { if (failures++ < 5) printf("  FAIL %s\n", what); }

/* ------------------------------------------------------------------ the GPU */
enum { IMAGES = 4096, SPOILED = 0x7FFFFFFF, UNKNOWN = -1 };
typedef enum { OP_BARRIER, OP_COPY, OP_CLEAR, OP_WRITE, OP_READ } op_kind;
typedef struct { op_kind kind; uint32_t a, b; int from, to; } gpu_op;
struct VkCommandBuffer_T { gpu_op op[4096]; uint32_t n; int state; };   /* 0 free, 1 recording, 2 ended, 3 submitted */
static int gpu_value[IMAGES], gpu_layout[IMAGES], want[IMAGES];
static uint32_t at(VkImage i) { return (uint32_t)(uintptr_t)i; }
static void put(VkCommandBuffer c, op_kind k, uint32_t a, uint32_t b, int from, int to)
{
    if (c->state != 1) { fail("a command in a buffer that is not being recorded"); return; }
    if (c->n == 4096) { fail("model: buffer full"); return; }
    c->op[c->n++] = (gpu_op){ k, a, b, from, to };
}
static VkResult vkEndCommandBuffer(VkCommandBuffer c) { if (c->state != 1) fail("ended twice"); c->state = 2; return VK_SUCCESS; }
static VkResult vkBeginCommandBuffer(VkCommandBuffer c, const VkCommandBufferBeginInfo *b) { (void)b; if (c->state == 1 || c->state == 2) fail("begun while in use"); c->n = 0; c->state = 1; return VK_SUCCESS; }
static VkResult vkAllocateCommandBuffers(VkDevice d, const VkCommandBufferAllocateInfo *i, VkCommandBuffer *c) { (void)d; (void)i; *c = calloc(1, sizeof **c); return VK_SUCCESS; }
static void vkCmdPipelineBarrier(VkCommandBuffer c, VkPipelineStageFlags s, VkPipelineStageFlags t, VkDependencyFlags f, uint32_t nm, const VkMemoryBarrier *m,
                                 uint32_t nb, const VkBufferMemoryBarrier *b, uint32_t ni, const VkImageMemoryBarrier *i)
{
    (void)s; (void)t; (void)f; (void)nm; (void)m; (void)nb; (void)b;
    for (uint32_t k = 0; k < ni; ++k) put(c, OP_BARRIER, at(i[k].image), 0, i[k].oldLayout, i[k].newLayout);
}
static void vkCmdCopyImage(VkCommandBuffer c, VkImage s, VkImageLayout sl, VkImage t, VkImageLayout tl, uint32_t n, const VkImageCopy *r)
{ (void)n; put(c, OP_COPY, at(s), at(t), sl, r->extent.width < 64 ? -1 : tl); }
static void vkCmdBlitImage(VkCommandBuffer c, VkImage s, VkImageLayout sl, VkImage t, VkImageLayout tl, uint32_t n, const VkImageBlit *r, VkFilter f) { (void)n; (void)r; (void)f; put(c, OP_COPY, at(s), at(t), sl, tl); }
static void vkCmdClearDepthStencilImage(VkCommandBuffer c, VkImage i, VkImageLayout l, const VkClearDepthStencilValue *v, uint32_t n, const VkImageSubresourceRange *r) { (void)v; (void)n; (void)r; put(c, OP_CLEAR, at(i), 0, l, 0); }
static void vkCmdClearColorImage(VkCommandBuffer c, VkImage i, VkImageLayout l, const VkClearColorValue *v, uint32_t n, const VkImageSubresourceRange *r) { (void)c; (void)i; (void)l; (void)v; (void)n; (void)r; fail("model: colour clear"); }
static void vkCmdCopyImageToBuffer(VkCommandBuffer c, VkImage i, VkImageLayout l, VkBuffer b, uint32_t n, const VkBufferImageCopy *r) { (void)c; (void)i; (void)l; (void)b; (void)n; (void)r; fail("model: read back"); }
static void run(VkCommandBuffer c)
{
    if (c->state != 2) { fail("submitted a buffer that is not ended, or twice"); return; }
    c->state = 3;
    for (uint32_t k = 0; k < c->n; ++k) {
        gpu_op *o = &c->op[k];
        switch (o->kind) {
        case OP_BARRIER:
            if (o->from != VK_IMAGE_LAYOUT_UNDEFINED && gpu_layout[o->a] != o->from) fail("barrier from a layout the image does not have");
            gpu_layout[o->a] = o->to; break;
        case OP_COPY:
            if (gpu_layout[o->a] != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL || gpu_layout[o->b] != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) fail("copy in a wrong layout");
            gpu_value[o->b] = o->to == -1 ? (gpu_value[o->a] * 31 + gpu_value[o->b] * 7) & 0xFFFFFF : gpu_value[o->a]; ++copies_run; break;
        case OP_CLEAR:
            if (gpu_layout[o->a] != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) fail("clear in a wrong layout");
            gpu_value[o->a] = SPOILED; ++spoils_run; break;
        case OP_WRITE:
            if (gpu_layout[o->a] != VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL) fail("draw into a wrong layout");
            gpu_value[o->a] = o->from; break;
        case OP_READ:
            if (gpu_layout[o->a] != VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL) fail("read in a wrong layout");
            if (o->from != UNKNOWN) { ++reads_checked; reads_wrong += gpu_value[o->a] != o->from; }
        }
    }
}

/* ------------------------------------------------------------------ what the cut functions need of r10_vulkan.c */
#define FRAMES 3
#define POOL_FLAGS 0
typedef struct vk_block { VkDeviceMemory memory; } vk_block;
typedef struct vk_alloc { vk_block *block; uint8_t *map; uint64_t offset, size; } vk_alloc;
typedef struct vk_dead vk_dead;
typedef struct vk_chunk vk_chunk;
typedef struct vk_view { VkImageView view; } vk_view;
typedef enum { DEAD_BUFFER } dead_kind;
enum { MK_STAGING };
static VkDevice device;
static uint32_t frame_index;
static uint64_t submit_serial = 1;
static VkCommandBuffer cmd, upload_cmd, bound_cmd;
static int upload_used, work_recorded, pass_open;
static struct { const char *op; } pass_info[256];
static uint32_t pass_timer_count;
static r10_device device_state;
r10_device *r10_dev = &device_state;
static VkImage pass_depth;
uint32_t g_cur_func;
uint8_t *test_memory;   /* tests/scene_dirty/com.h: guest memory; nothing here reads it */
static int debug_flags(void) { return 0; }
static void vk_failed(VkResult r, const char *w) { (void)r; fail(w); }
void void_fatal(const char *f, ...) { fail(f); exit(3); }
static void end_pass(void);
static void pending_flush_resource(r10_resource *r) { (void)r; }
static int mem_alloc(VkMemoryRequirements r, VkMemoryPropertyFlags p, int m, int k, vk_alloc *a) { (void)r; (void)p; (void)m; (void)k; (void)a; return 0; }
static void dead_push(dead_kind k, uint64_t h, const vk_alloc *m) { (void)k; (void)h; (void)m; }
static VkResult vkCreateBuffer(VkDevice d, const VkBufferCreateInfo *i, const VkAllocationCallbacks *a, VkBuffer *b) { (void)d; (void)i; (void)a; (void)b; return VK_SUCCESS; }
static void vkGetBufferMemoryRequirements(VkDevice d, VkBuffer b, VkMemoryRequirements *r) { (void)d; (void)b; (void)r; }
static void vkDestroyBuffer(VkDevice d, VkBuffer b, const VkAllocationCallbacks *a) { (void)d; (void)b; (void)a; }
static VkResult vkBindBufferMemory(VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize o) { (void)d; (void)b; (void)m; (void)o; return VK_SUCCESS; }
static void vk_resource_update(r10_device *d, r10_resource *r, uint32_t s, uint32_t x, uint32_t y, uint32_t z, uint32_t w, uint32_t h, uint32_t dd, const uint8_t *p, uint32_t a, uint32_t b)
{ (void)d; (void)r; (void)s; (void)x; (void)y; (void)z; (void)w; (void)h; (void)dd; (void)p; (void)a; (void)b; }
const uint8_t *r10_buffer_shadow(r10_resource *r) { (void)r; return NULL; }
void r10_subresource_size(const r10_resource *r, uint32_t s, uint32_t *w, uint32_t *h, uint32_t *d) { (void)s; *w = r->desc.width; *h = r->desc.height; *d = 1; }
uint32_t r10_format_row_pitch(const r10_format *f, uint32_t w) { (void)f; return w * 4; }
uint32_t r10_format_rows(const r10_format *f, uint32_t h) { (void)f; return h; }
void r10_shadow_finish(r10_resource *r, uint32_t lo, uint32_t hi, int drop) { (void)r; (void)lo; (void)hi; (void)drop; }
typedef struct vk_slice { VkBuffer buffer; } vk_slice;
typedef struct vk_image vk_image;
static int image_ready(vk_image *im);
static int image_in_pass(const vk_image *im);
#include "cut.inc"

static int image_ready(vk_image *im) { (void)im; return 1; }
static int image_in_pass(const vk_image *im) { return pass_open && pass_depth == im->image; }
static void end_pass(void) { if (pass_open) { pass_open = 0; pass_depth = VK_NULL_HANDLE; ++image_epoch; } }

/* ------------------------------------------------------------------ the game: two depth buffers, three snapshots, one more texture */
enum { SCENE, SCENE2, SNAP, SNAP2, SNAP3, OTHER, THINGS };
static const r10_format f45 = { .name = "D24", .bytes = 4, .block = 1 }, f46 = { .name = "R24", .bytes = 4, .block = 1 };
static r10_resource thing[THINGS];
static vk_image image[THINGS];
static r10_view view[THINGS];
static uint32_t handles = 1;
static r10_stage_state vs, ps;
static uint32_t shader = 1, last_shader, last_epoch;
static int bindings_dirty = 1;
static vk_binding bindings[8];
static uint32_t binding_count;

static void new_image(int i)
{
    image[i].image = (VkImage)(uintptr_t)(handles = handles % (IMAGES - 1) + 1);
    image[i].layout = i < SNAP ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_UNDEFINED;
    gpu_layout[handles] = VK_IMAGE_LAYOUT_UNDEFINED; gpu_value[handles] = want[handles] = UNKNOWN;
    ++image_epoch;
}
static void submit_all(int picture_ends)
{
    end_pass();
    VkCommandBuffer list[16];
    uint32_t n = finish_commands(list);
    for (uint32_t i = 0; i < n; ++i) run(list[i]);
    ++submit_serial; ++image_epoch;
    vk_frame *f = &frames[frame_index];
    if (picture_ends) {
        for (uint32_t i = 0; i < f->cb_next; ++i) if (f->cbs[i]->state == 1 && f->cbs[i] != cmd) fail("a buffer was left open");
        frame_index = (frame_index + 1) % FRAMES;
        f = &frames[frame_index];
        for (uint32_t i = 0; i < f->cb_next; ++i) f->cbs[i]->state = 0;
        f->cb_next = 0; f->depth_copy_tried = 0;
        ++device_state.frame;
    }
    cmd = new_cb(f); bound_cmd = VK_NULL_HANDLE;
}
static void shader_pick(void)
{
    shader = 1 + rnd(1000000); binding_count = rnd(5);
    for (uint32_t i = 0; i < binding_count; ++i)
        bindings[i] = (vk_binding){ i, rnd(6) ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLER, rnd(4) == 0, rnd(8), 0 };
}
static void draw(void)
{
    int target = rnd(8) ? SCENE : SCENE2, writes = rnd(4) != 0;
    if (rnd(3) == 0) shader_pick();
    if (rnd(4) == 0) { r10_stage_state *s = rnd(4) ? &ps : &vs; int t = SNAP + (int)rnd(THINGS - SNAP); s->srv[rnd(8)] = rnd(3) ? &view[t] : NULL; bindings_dirty = 1; }
    if (rnd(400) == 0) submit_all(0);                           /* ring_prepare, a query */
    if (pass_open && pass_depth != image[target].image) end_pass();
    int keep = last_shader == shader && last_epoch == image_epoch && !bindings_dirty;
    if (!keep) for (uint32_t i = 0; i < binding_count; ++i) {
        if (bindings[i].type != VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) continue;
        prepare_srv((bindings[i].stage ? &vs : &ps)->srv[bindings[i].slot]);
    }
    if (depth_copy_count && depth_unread() == 2) depth_copy_watch(&vs, &ps, bindings, binding_count);
    if (!pass_open) {
        transition(cmd, &image[target], VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
        pass_open = 1; pass_depth = image[target].image;
    }
    last_shader = shader; last_epoch = image_epoch; bindings_dirty = 0;
    for (uint32_t i = 0; i < binding_count; ++i) {
        const r10_view *v = bindings[i].type == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE ? (bindings[i].stage ? &vs : &ps)->srv[bindings[i].slot] : NULL;
        if (v && image[v - view].layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL) put(cmd, OP_READ, at(image[v - view].image), 0, want[at(image[v - view].image)], 0);
    }
    if (writes) { static int next = 1; next = next % 0xFFFFFF + 1; put(cmd, OP_WRITE, at(image[target].image), 0, next, 0); want[at(image[target].image)] = next; }
    ++device_state.stats.draws;
}
static void copy(int to, int from, int part)
{
    uint32_t box[6] = { 0, 0, 0, 32, 32, 1 }, a = at(image[from].image), b = at(image[to].image);
    vk_copy_inner(&device_state, &thing[to], 0, 0, 0, 0, &thing[from], 0, part ? box : NULL, 0);
    want[b] = part ? (want[a] * 31 + want[b] * 7) & 0xFFFFFF : want[a];
    if (want[a] == UNKNOWN || (part && want[b] == UNKNOWN)) want[b] = UNKNOWN;
}

int main(int argc, char **argv)
{
    if (argc < 4) return 2;
    test_mode = atoi(argv[1]); rng = strtoull(argv[2], NULL, 10) * 0x9E3779B97F4A7C15ull | 1;
    uint32_t pictures = (uint32_t)atoi(argv[3]);
    for (int i = 0; i < THINGS; ++i) {
        int depth = i < SNAP;
        thing[i].desc.dim = R10_DIM_TEXTURE2D; thing[i].desc.width = thing[i].desc.height = 64; thing[i].desc.mips = 1; thing[i].desc.samples = 1;
        thing[i].desc.format = depth ? 45 : 46; thing[i].desc.bind = depth ? D3D10_BIND_DEPTH_STENCIL : D3D10_BIND_SHADER_RESOURCE; thing[i].subresources = 1;
        thing[i].fmt = depth ? &f45 : &f46; thing[i].be = &image[i]; view[i].res = &thing[i]; view[i].fmt = thing[i].fmt;
        image[i] = (vk_image){ .format = VK_FORMAT_D24_UNORM_S8_UINT, .aspect = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, .width = 64, .height = 64, .depth = 1, .mips = 1, .layers = 1, .depth_kind = 1 };
        new_image(i);
    }
    cmd = new_cb(&frames[0]);
    for (uint32_t p = 0; p < pictures; ++p) {
        uint32_t copies = rnd(7);
        for (uint32_t c = 0; c <= copies; ++c) {
            for (uint32_t n = rnd(4) ? rnd(12) : rnd(60); n; --n) draw();
            if (c == copies) break;
            int to = rnd(5) ? SNAP : SNAP + 1 + (int)rnd(2), from = rnd(10) ? SCENE : SCENE2;
            copy(to, from, rnd(12) == 0);
            if (rnd(12) == 0) copy(OTHER, to, 0);              /* the snapshot as a copy's source */
            if (rnd(60) == 0) new_image(SNAP + (int)rnd(3));   /* the texture was made anew */
            if (rnd(60) == 0) submit_all(0);
        }
        submit_all(1);
    }
    int ok = test_mode == 3 ? reads_wrong > 0 && !failures : !reads_wrong && !failures && depth_unread_stats.wrong == 0 && (!test_mode || depth_unread_stats.left_out > pictures / 4);
    printf("mode %d seed %s: %s, %u asked, %llu copies run, %u left out (%u bound, not used), %llu fills, %llu reads, %llu wrong, %d other faults\n", test_mode, argv[2], ok ? "ok" : "BAD",
           depth_unread_stats.copies, (unsigned long long)copies_run, depth_unread_stats.left_out, depth_unread_stats.bound, (unsigned long long)spoils_run,
           (unsigned long long)reads_checked, (unsigned long long)reads_wrong, failures);
    return !ok;
}
