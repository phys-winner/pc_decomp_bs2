/* BIOSHOCK_NO_EFFECT in android/render10/r10_vulkan.c: the real functions (cut out by tests/test_no_effect.py into cut.inc) against a
 * GPU of small images that does load ops, clears, depth, stencil, blending and write masks for every pixel. The same random calls run
 * with mode 0 and mode 1; everything a game can see (pictures, copies, sampled texels, counted pixels) goes into one hash.
 * Usage: test_no_effect <mode> <seed> <pictures>; prints the hash, then what was left out. */
#include <stdarg.h>
#include <math.h>
#define VK_NO_PROTOTYPES
#include "vulkan/vulkan_core.h"
#include "r10.h"
#include "r10_panvk_options.h"
#include "r10_shaderlib.h"

static uint64_t rng;
static uint32_t rnd(uint32_t n) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (uint32_t)((rng >> 11) % n); }
static int test_mode, failures;
void void_log(const char *format, ...) { (void)format; }
int r10_env_int(const char *name, int fallback, int lo, int hi) { (void)lo; (void)hi; return strcmp(name, "BIOSHOCK_NO_EFFECT") ? fallback : test_mode; }
static void fail(const char *what) { if (failures++ < 5) printf("  FAIL %s\n", what); }
static uint64_t seen = 1469598103934665603ull;
static void see(const void *p, size_t n) { const uint8_t *b = p; while (n--) seen = (seen ^ *b++) * 1099511628211ull; }

/* ------------------------------------------------------------------ the GPU: everything happens at once, in the order of the commands */
enum { SIDE = 12 };
typedef struct { float c[4], z; uint8_t s; } texel;
typedef struct { texel t[SIDE][SIDE]; VkFormat format; int layout; } gimage;
typedef struct { gimage *im; } gview;
typedef struct { gview *view[9]; uint32_t n, w, h; } gframebuffer;
typedef struct { VkPipelineColorBlendAttachmentState at[8]; uint32_t n; VkPipelineDepthStencilStateCreateInfo ds; } gpipeline;
#define H(type, x) ((type *)(uintptr_t)(x))
static struct { gframebuffer *fb; uint32_t color[8], colors; int depth; VkExtent2D area; } gpass;
static uint64_t counted; static int counting;
static uint32_t gpu_passes, gpu_draws;

static float to_format(VkFormat f, int c, float v)
{
    if (f == VK_FORMAT_B10G11R11_UFLOAT_PACK32) return c == 3 ? 1.0f : isnan(v) ? NAN : v <= 0 ? 0 : v;   /* no sign: no -0 */
    if (f == VK_FORMAT_R16G16B16A16_SFLOAT) return v;
    return isnan(v) || v <= 0 ? 0 : v > 1 ? 1 : floorf(v * 255 + 0.5f) / 255;
}
static float factor(VkBlendFactor f, const float *s, const float *d, int c)
{
    switch (f) {
    case VK_BLEND_FACTOR_ZERO: return 0; case VK_BLEND_FACTOR_ONE: return 1;
    case VK_BLEND_FACTOR_SRC_COLOR: return s[c]; case VK_BLEND_FACTOR_SRC_ALPHA: return s[3];
    case VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA: return 1 - s[3]; case VK_BLEND_FACTOR_DST_ALPHA: return d[3];
    case VK_BLEND_FACTOR_DST_COLOR: return d[c]; default: fail("model: blend factor"); return 0;
    }
}
static float combine(VkBlendOp op, float s, float d, float sf, float df)
{
    switch (op) { case VK_BLEND_OP_ADD: return s * sf + d * df; case VK_BLEND_OP_SUBTRACT: return s * sf - d * df; case VK_BLEND_OP_REVERSE_SUBTRACT: return d * df - s * sf;
    case VK_BLEND_OP_MIN: return s < d ? s : d; default: return s > d ? s : d; }
}
static int passes_test(VkCompareOp op, float a, float b)
{
    switch (op) { case VK_COMPARE_OP_NEVER: return 0; case VK_COMPARE_OP_LESS: return a < b; case VK_COMPARE_OP_EQUAL: return a == b; case VK_COMPARE_OP_LESS_OR_EQUAL: return a <= b;
    case VK_COMPARE_OP_GREATER: return a > b; case VK_COMPARE_OP_NOT_EQUAL: return a != b; case VK_COMPARE_OP_GREATER_OR_EQUAL: return a >= b; default: return 1; }
}
static uint8_t stencil_op(VkStencilOp op, uint8_t v, uint8_t ref)
{
    switch (op) { case VK_STENCIL_OP_ZERO: return 0; case VK_STENCIL_OP_REPLACE: return ref; case VK_STENCIL_OP_INCREMENT_AND_CLAMP: return v == 255 ? v : v + 1;
    case VK_STENCIL_OP_DECREMENT_AND_CLAMP: return v ? v - 1 : v; case VK_STENCIL_OP_INVERT: return ~v; case VK_STENCIL_OP_INCREMENT_AND_WRAP: return v + 1;
    case VK_STENCIL_OP_DECREMENT_AND_WRAP: return v - 1; default: return v; }
}
static void gpu_draw(const gpipeline *p, int x0, int y0, int x1, int y1, float z, int back, uint8_t ref, float out[8][4])
{
    ++gpu_draws;
    if (x1 > (int)gpass.area.width) x1 = gpass.area.width;
    if (y1 > (int)gpass.area.height) y1 = gpass.area.height;
    if (p->n != gpass.colors) { fail("pipeline of other targets"); return; }
    for (int y = y0; y < y1; ++y) for (int x = x0; x < x1; ++x) {
        texel *d = gpass.depth >= 0 ? &gpass.fb->view[gpass.depth]->im->t[y][x] : NULL;
        int zok = 1;
        if (d && p->ds.stencilTestEnable) {
            const VkStencilOpState *o = back ? &p->ds.back : &p->ds.front;
            int sok = passes_test(o->compareOp, ref & o->compareMask, d->s & o->compareMask);
            zok = !p->ds.depthTestEnable || passes_test(p->ds.depthCompareOp, z, d->z);
            uint8_t n = stencil_op(!sok ? o->failOp : zok ? o->passOp : o->depthFailOp, d->s, ref);
            d->s = (d->s & ~o->writeMask) | (n & o->writeMask);
            if (!sok) continue;
        } else if (d && p->ds.depthTestEnable) zok = passes_test(p->ds.depthCompareOp, z, d->z);
        if (!zok) continue;
        if (d && p->ds.depthTestEnable && p->ds.depthWriteEnable) d->z = z;
        counted += counting;
        for (uint32_t i = 0; i < p->n; ++i) {
            if (gpass.color[i] == ~0u) continue;
            gimage *im = gpass.fb->view[gpass.color[i]]->im;
            const VkPipelineColorBlendAttachmentState *a = &p->at[i];
            texel *t = &im->t[y][x]; float s[4], old[4]; int fixed = im->format == VK_FORMAT_R8G8B8A8_UNORM;
            for (int c = 0; c < 4; ++c) { s[c] = fixed ? to_format(im->format, c, out[i][c]) : out[i][c]; old[c] = t->c[c]; }
            for (int c = 0; c < 4; ++c) {
                if (!(a->colorWriteMask & (1u << c))) continue;
                float v = s[c];
                if (a->blendEnable) v = c < 3 ? combine(a->colorBlendOp, s[c], old[c], factor(a->srcColorBlendFactor, s, old, c), factor(a->dstColorBlendFactor, s, old, c))
                                              : combine(a->alphaBlendOp, s[c], old[c], factor(a->srcAlphaBlendFactor, s, old, c), factor(a->dstAlphaBlendFactor, s, old, c));
                t->c[c] = to_format(im->format, c, v);
            }
        }
    }
}

/* ------------------------------------------------------------------ what the cut functions need of r10_vulkan.c */
typedef struct vk_block { VkDeviceMemory memory; } vk_block;
typedef struct vk_alloc { vk_block *block; uint8_t *map; uint64_t offset, size; } vk_alloc;
typedef struct vk_slice { VkBuffer buffer; uint32_t offset; uint8_t *map; } vk_slice;
typedef struct audit_key audit_key;
typedef enum { DEAD_VIEW } dead_kind;
#define FRAMES 3
#define PASS_TIMERS 256
#define VOID_PERF_PROGRAM_LINK 0
static VkDevice device; static VkCommandBuffer cmd; static uint64_t submit_serial = 1; static uint32_t frame_index, pipelines_since_save, panvk_options;
static VkQueryPool pass_timer_pool, gpu_timer_pool; static uint32_t pass_timer_count; static int pass_timer_open, work_recorded, hdr_wanted, pipe_feedback;
static struct { uint32_t color, depth, w, h, load_color, load_depth, first_draw, last_draw; const char *op; } pass_info[PASS_TIMERS];
static VkPipelineCache pipeline_cache; static VkPhysicalDeviceFeatures gpu_features;
static r10_device device_state; r10_device *r10_dev = &device_state; r10_scene_area_t r10_area; uint32_t g_cur_func;
static r10_query *active_occlusion; static uint32_t image_epoch;
static int panvk_opt(enum panvk_option f) { return (panvk_options & f) != 0; }
static int debug_flags(void) { return 0; }
static int dl_diag(void) { return 0; }
static int dl_hash_list(const char *a, uint64_t h) { (void)a; (void)h; return 0; }
static void dl_boundary(void) { }
static int format_blends(VkFormat f) { (void)f; return 1; }
static uint64_t now; uint64_t r10_now_ns(void) { return ++now; }
static void void_machine_lend_begin(void) { }
static void void_machine_lend_end(void) { }
static void void_perf_add(int a, uint64_t b, int c) { (void)a; (void)b; (void)c; }
static void vkCmdEndRenderPass(VkCommandBuffer c) { (void)c; if (!gpass.fb) fail("no pass to end"); gpass.fb = NULL; }
static void vkCmdWriteTimestamp(VkCommandBuffer c, VkPipelineStageFlagBits s, VkQueryPool p, uint32_t i) { (void)c; (void)s; (void)p; (void)i; }
static void vkCmdResetQueryPool(VkCommandBuffer c, VkQueryPool p, uint32_t a, uint32_t b) { (void)c; (void)p; (void)a; (void)b; }
static VkResult vkCreateQueryPool(VkDevice d, const VkQueryPoolCreateInfo *i, const VkAllocationCallbacks *a, VkQueryPool *p) { (void)d; (void)i; (void)a; (void)p; return VK_SUCCESS; }
static void occlusion_pass_begin(void) { counting = active_occlusion != NULL; }
static void occlusion_pass_end(void) { counting = 0; }
static const r10_format color_format[3] = { { .name = "R11", .bytes = 4, .block = 1 }, { .name = "RGBA8", .bytes = 4, .block = 1 }, { .name = "D24S8", .bytes = 4, .block = 1, .stencil = 1 } };
const r10_format *r10_format_get(uint32_t d) { (void)d; return NULL; }
typedef struct vk_image vk_image;
static void transition(VkCommandBuffer c, vk_image *im, VkImageLayout to);
static void vkCmdBeginRenderPass(VkCommandBuffer c, const VkRenderPassBeginInfo *b, VkSubpassContents s);
static void vkCmdClearAttachments(VkCommandBuffer c, uint32_t n, const VkClearAttachment *a, uint32_t m, const VkClearRect *r);
static VkResult vkCreateGraphicsPipelines(VkDevice d, VkPipelineCache c, uint32_t n, const VkGraphicsPipelineCreateInfo *i, const VkAllocationCallbacks *a, VkPipeline *p);
static VkRenderPass render_pass(const void *k);
static VkFramebuffer framebuffer(VkRenderPass p, const VkImageView *v, uint32_t n, uint32_t w, uint32_t h);
static VkShaderModule shader_module(r10_shader *s) { (void)s; return (VkShaderModule)(uintptr_t)1; }
static void forget_framebuffers(VkImageView v) { (void)v; }
static void dead_push(dead_kind k, uint64_t h, const vk_alloc *m) { (void)k; (void)h; (void)m; }
typedef struct { const char *dli_fname; void *dli_fbase; } Dl_info;
static int dladdr(const void *a, Dl_info *i) { (void)a; (void)i; return 0; }
typedef struct vk_set_ref { int unused; } vk_set_ref;
typedef struct vk_view vk_view;
static vk_view *view_current(r10_view *v);
static void left_clear_settle(r10_view **attachments, uint32_t n, VkExtent2D extent);
static void left_clear_now(void);
static void pending_flush_conflicts(r10_view *v, VkExtent2D extent);
static void pending_forget(r10_view *v);
static void pending_clear_flush(r10_view *v);
#include "cut.inc"

static vk_view *view_current(r10_view *v) { return (vk_view *)v->be; }
static VkFramebuffer framebuffer(VkRenderPass p, const VkImageView *v, uint32_t n, uint32_t w, uint32_t h)
{
    static gframebuffer list[64]; static uint32_t at;
    (void)p; gframebuffer *f = &list[at++ % 64]; f->n = n; f->w = w; f->h = h;
    for (uint32_t i = 0; i < n; ++i) f->view[i] = H(gview, v[i]);
    return (VkFramebuffer)(uintptr_t)f;
}
static VkRenderPass render_pass(const void *k)
{
    static pass_key list[64]; static uint32_t at;
    pass_key *p = &list[at++ % 64]; *p = *(const pass_key *)k; return (VkRenderPass)(uintptr_t)p;
}
static void clear_texel(texel *t, VkFormat f, VkImageAspectFlags a, const VkClearValue *v)
{
    if (a & VK_IMAGE_ASPECT_COLOR_BIT) for (int c = 0; c < 4; ++c) t->c[c] = to_format(f, c, v->color.float32[c]);
    if (a & VK_IMAGE_ASPECT_DEPTH_BIT) t->z = v->depthStencil.depth;
    if (a & VK_IMAGE_ASPECT_STENCIL_BIT) t->s = (uint8_t)v->depthStencil.stencil;
}
static void vkCmdBeginRenderPass(VkCommandBuffer c, const VkRenderPassBeginInfo *b, VkSubpassContents s)
{
    (void)c; (void)s; ++gpu_passes;
    if (gpass.fb) fail("a pass inside a pass");
    const pass_key *k = H(pass_key, b->renderPass); uint32_t n = 0;
    gpass.fb = H(gframebuffer, b->framebuffer); gpass.area = b->renderArea.extent; gpass.colors = k->color_count; gpass.depth = -1;
    if (gpass.area.width > gpass.fb->w || gpass.area.height > gpass.fb->h) fail("render area outside the framebuffer");
    for (uint32_t i = 0; i < k->color_count; ++i) gpass.color[i] = k->color[i] ? n++ : ~0u;
    if (k->depth) gpass.depth = n++;
    if (n != gpass.fb->n || n != b->clearValueCount) fail("attachments");
    for (uint32_t i = 0; i < n; ++i) {
        gimage *im = gpass.fb->view[i]->im; int depth = (int)i == gpass.depth; VkImageAspectFlags a = 0; uint32_t slot = 0;
        if (im->layout != (depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)) fail("attachment in a wrong layout");
        if (depth) a = (k->depth_load == VK_ATTACHMENT_LOAD_OP_CLEAR ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) | (k->stencil_load == VK_ATTACHMENT_LOAD_OP_CLEAR ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
        else { while (gpass.color[slot] != i) ++slot; if (k->color_load[slot] == VK_ATTACHMENT_LOAD_OP_CLEAR) a = VK_IMAGE_ASPECT_COLOR_BIT; }
        if (a) for (uint32_t y = 0; y < gpass.area.height; ++y) for (uint32_t x = 0; x < gpass.area.width; ++x) clear_texel(&im->t[y][x], im->format, a, &b->pClearValues[i]);
    }
}
static void vkCmdClearAttachments(VkCommandBuffer c, uint32_t n, const VkClearAttachment *a, uint32_t m, const VkClearRect *r)
{
    (void)c; (void)n; (void)m;
    gimage *im = gpass.fb->view[a->aspectMask & VK_IMAGE_ASPECT_COLOR_BIT ? a->colorAttachment : (uint32_t)gpass.depth]->im;
    for (uint32_t y = 0; y < r->rect.extent.height; ++y) for (uint32_t x = 0; x < r->rect.extent.width; ++x) clear_texel(&im->t[y][x], im->format, a->aspectMask, &a->clearValue);
}
static VkResult vkCreateGraphicsPipelines(VkDevice d, VkPipelineCache c, uint32_t n, const VkGraphicsPipelineCreateInfo *i, const VkAllocationCallbacks *a, VkPipeline *p)
{
    static gpipeline g;   /* the test makes one for every draw */
    (void)d; (void)c; (void)n; (void)a;
    g.n = i->pColorBlendState->attachmentCount; memcpy(g.at, i->pColorBlendState->pAttachments, g.n * sizeof *g.at); g.ds = *i->pDepthStencilState;
    if (!gpu_features.independentBlend) for (uint32_t k = 1; k < g.n; ++k) if (memcmp(&g.at[k], &g.at[0], sizeof *g.at)) fail("attachments blend differently without independentBlend");
    *p = (VkPipeline)(uintptr_t)&g; return VK_SUCCESS;
}
static void transition(VkCommandBuffer c, vk_image *im, VkImageLayout to)
{
    (void)c; gimage *g = H(gimage, im->image);
    if (g->layout != (int)im->layout) fail("layout"); if (im->layout == to) return;
    if (gpass.fb) fail("a barrier inside a pass");
    im->layout = to; g->layout = to; ++image_epoch;
}

/* ------------------------------------------------------------------ the game */
enum { TARGETS = 5, DEPTHS = 2, IMAGES = TARGETS + DEPTHS, VIEWS = 2 };
static r10_resource thing[IMAGES]; static vk_image image[IMAGES]; static gimage storage[IMAGES]; static r10_view view[IMAGES][VIEWS]; static vk_view be[IMAGES][VIEWS]; static gview gv[IMAGES][VIEWS];
static r10_state *st = &device_state.st;
static uint32_t calls_draw, dropped, idle;

static void new_view(int i, int k)
{
    memset(&be[i][k], 0, sizeof be[i][k]); memset(&view[i][k], 0, sizeof view[i][k]);
    gv[i][k].im = &storage[i];
    be[i][k].view = (VkImageView)(uintptr_t)&gv[i][k]; be[i][k].width = image[i].width; be[i][k].height = image[i].height;
    view[i][k].res = &thing[i]; view[i][k].be = &be[i][k]; view[i][k].obj.kind = i < TARGETS ? R10_KIND_RTV : R10_KIND_DSV; view[i][k].fmt = &color_format[i < TARGETS ? (image[i].format != VK_FORMAT_B10G11R11_UFLOAT_PACK32) : 2];
}
static void new_image(int i)
{
    static const VkFormat f[TARGETS] = { VK_FORMAT_B10G11R11_UFLOAT_PACK32, VK_FORMAT_B10G11R11_UFLOAT_PACK32, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R16G16B16A16_SFLOAT };
    memset(&image[i], 0, sizeof image[i]);
    image[i].image = (VkImage)(uintptr_t)&storage[i]; image[i].format = i < TARGETS ? f[i] : VK_FORMAT_D24_UNORM_S8_UINT; image[i].depth_kind = i >= TARGETS;
    image[i].width = image[i].height = i == 3 || i == 6 ? 8 : SIDE; image[i].layout = VK_IMAGE_LAYOUT_UNDEFINED;
    storage[i].format = image[i].format; storage[i].layout = VK_IMAGE_LAYOUT_UNDEFINED;
    for (int y = 0; y < SIDE; ++y) for (int x = 0; x < SIDE; ++x) storage[i].t[y][x] = (texel){ { 0.25f, 0.5f, 0.75f, 1 }, 0.5f, 3 };
    if (i < TARGETS) for (int y = 0; y < SIDE; ++y) for (int x = 0; x < SIDE; ++x) for (int c = 0; c < 4; ++c) storage[i].t[y][x].c[c] = to_format(image[i].format, c, storage[i].t[y][x].c[c]);
    thing[i].be = &image[i]; thing[i].desc.width = image[i].width; thing[i].desc.height = image[i].height; thing[i].desc.mips = 1;
    ++image_epoch;
}
static void read_image(int i) { pending_flush_resource(&thing[i]); end_pass(); transition(cmd, &image[i], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL); }
static void see_image(int i) { for (uint32_t y = 0; y < image[i].height; ++y) for (uint32_t x = 0; x < image[i].width; ++x) see(&storage[i].t[y][x], sizeof(float) * 5 + 1); }

static void random_state(void)
{
    static r10_state_object blend, depth; static r10_shader vs, ps;
    r10_blend_desc *b = &blend.d.blend; r10_depth_desc *z = &depth.d.depth;
    static const uint8_t masks[8] = { 8, 7, 7, 7, 15, 0, 1, 8 };
    memset(&blend, 0, sizeof blend); memset(&depth, 0, sizeof depth);
    b->src = b->src_alpha = D3D10_BLEND_ZERO; b->dst = b->dst_alpha = D3D10_BLEND_ONE; b->op = b->op_alpha = D3D10_BLEND_OP_ADD;
    for (int i = 0; i < 8; ++i) { b->mask[i] = masks[rnd(8)]; b->enable[i] = rnd(4) != 0; }
    static const uint32_t factors[5] = { D3D10_BLEND_ZERO, D3D10_BLEND_ONE, D3D10_BLEND_SRC_ALPHA, D3D10_BLEND_INV_SRC_ALPHA, D3D10_BLEND_DEST_ALPHA };
    switch (rnd(12)) {   /* nearly the shadow volume's state */
    case 0: b->src = factors[rnd(5)]; break; case 1: b->dst = factors[rnd(5)]; break; case 2: b->src_alpha = factors[rnd(5)]; break; case 3: b->dst_alpha = factors[rnd(5)]; break;
    case 4: b->op = 1 + rnd(5); break; case 5: b->op_alpha = 1 + rnd(5); break;
    }
    z->depth_enable = rnd(2); z->depth_write_mask = rnd(2); z->depth_func = 1 + rnd(8); z->stencil_enable = rnd(2);
    z->stencil_read_mask = rnd(3) ? 255 : rnd(256); z->stencil_write_mask = rnd(4) ? 255 : rnd(4) * 5;
    z->front = (r10_stencil_op_desc){ 1 + rnd(8), 1 + rnd(8), 1 + rnd(8), 1 + rnd(8) }; z->back = (r10_stencil_op_desc){ 1 + rnd(8), 1 + rnd(8), 1 + rnd(8), 1 + rnd(8) };
    st->blend = rnd(24) ? &blend : NULL; st->depth = rnd(12) ? &depth : NULL;
    ps.hash = rnd(3) ? R10_SHADOW_STENCIL_PS : 0x1000 + rnd(4);
    st->vs.shader = &vs; st->ps.shader = &ps; st->stencil_ref = rnd(256);
}
static void random_targets(void)
{
    static const uint8_t common[8] = { 0, 0, 0, 1, 2, 2, 3, 4 };
    st->rtv_count = rnd(10) ? 1 : rnd(3); st->dsv = rnd(5) < 2 ? &view[TARGETS + (rnd(5) == 0)][0] : NULL;
    memset(st->rtv, 0, sizeof st->rtv);
    for (uint32_t i = 0; i < st->rtv_count; ++i) {
        int t = common[rnd(8)];
        if (i && st->rtv[0] && st->rtv[0]->res == &thing[t]) t = (t + 1) % TARGETS;
        st->rtv[i] = &view[t][rnd(5) == 0];
    }
    if (st->rtv_count == 2 && !rnd(4)) st->rtv[0] = NULL;
    if (!st->dsv && (!st->rtv_count || (!st->rtv[0] && st->rtv_count < 2))) { st->rtv_count = 1; st->rtv[0] = &view[0][0]; }
}
static void draw(void)
{
    uint64_t hash = st->ps.shader->hash;
    int x0 = rnd(SIDE), y0 = rnd(SIDE), x1 = x0 + 1 + rnd(SIDE - x0), y1 = y0 + 1 + rnd(SIDE - y0), back = rnd(2), sampled = -1; float z = rnd(5) / 4.0f, out[8][4], wild = (float)rnd(9) / 4 - 0.5f;
    if (rnd(3) == 0) { x0 = y0 = 0; x1 = y1 = SIDE; }
    if (hash == 0x1003 || rnd(6) == 0) { sampled = rnd(TARGETS); for (uint32_t i = 0; i < st->rtv_count; ++i) if (st->rtv[i] && st->rtv[i]->res == &thing[sampled]) sampled = -1; }
    st->ps.shader->used_srv = sampled >= 0; st->vs.shader->lib = st->ps.shader->lib = (const void *)&gpass;   /* only looked at for NULL */
    ++calls_draw;
    work_recorded = 1;
    idle += no_effect_target(st) != NULL;
    if (no_effect() == 1 && no_effect_drop(&device_state)) { ++dropped; return; }
    int same = cur.active && cur.dsv == st->dsv && cur.rtv_count == st->rtv_count && !memcmp(cur.rtv, st->rtv, st->rtv_count * sizeof *st->rtv);
    if (!same) end_pass();
    if (sampled >= 0) read_image(sampled);
    if (!cur.active && !begin_pass(st->rtv, st->rtv_count, st->dsv)) { fail("begin_pass"); return; }
    if (cur.limited && (x1 > (int)cur.width || y1 > (int)cur.height)) { area_full_next = 1; begin_pass(st->rtv, st->rtv_count, st->dsv); }
    pipe_key k; memset(&k, 0, sizeof k);
    k.topology = 4; k.blend = st->blend ? st->blend->d.blend : default_blend; k.depth = st->depth ? st->depth->d.depth : (r10_depth_desc){ 1, 1, 2, 0, 255, 255, { 0, 0 }, { 1, 1, 1, 8 }, { 1, 1, 1, 8 } };
    k.raster = (r10_raster_desc){ 3, 1 }; k.pass = targets_key(cur.rtv, cur.rtv_count, cur.dsv, 0); k.sample_mask = ~0u;
    if (!cur.dsv) { k.depth.depth_enable = 0; k.depth.depth_write_mask = 0; k.depth.stencil_enable = 0; }
    static vk_program p; p.vs = st->vs.shader; p.ps = st->ps.shader; p.layout = (VkPipelineLayout)(uintptr_t)1;
    VkPipeline pipeline = compile_pipeline(&p, &k, NULL, cur.pass, cur.dsv != NULL, 1, NULL);
    for (int i = 0; i < 8; ++i) for (int c = 0; c < 4; ++c) out[i][c] = hash == R10_SHADOW_STENCIL_PS ? c == 0 : hash == 0x1000 ? INFINITY : hash == 0x1001 ? NAN : wild + c * 0.2f;
    if (sampled >= 0 && hash != R10_SHADOW_STENCIL_PS) memcpy(out[0], storage[sampled].t[y0 % 8][x0 % 8].c, sizeof out[0]);
    gpu_draw(H(gpipeline, pipeline), x0, y0, x1, y1, z, back, (uint8_t)st->stencil_ref, out);
}
static void picture(void)
{
    static r10_query query; static int scaled;
    if (!rnd(150)) { scaled = !scaled; r10_area.w = r10_area.h = scaled ? 6 : 0; r10_area.full_w = r10_area.full_h = scaled ? SIDE : 0; }   /* the render scale changes between two pictures */
    random_targets();
    for (uint32_t n = 20 + rnd(40); n; --n) {
        int i = rnd(TARGETS), k = rnd(5) == 0;
        /* the start of a real picture: clear, fill, then the scene */
        if (!rnd(12)) { static const float grey[4] = { 0.5f, 0.25f, 2, 0.5f }; vk_clear_rtv(&device_state, &view[i][k], grey); st->rtv_count = 1; st->rtv[0] = &view[i][k]; st->dsv = NULL; random_state(); draw(); random_targets(); continue; }
        switch (rnd(24)) {
        case 0: case 1: { float c[4]; for (int q = 0; q < 4; ++q) c[q] = rnd(9) / 4.0f; vk_clear_rtv(&device_state, &view[i][k], c); break; }
        case 2: vk_clear_dsv(&device_state, &view[TARGETS + rnd(2)][k], 1 + rnd(3), rnd(5) / 4.0f, rnd(256)); break;
        case 3: { int j = i < 2 ? !i : i < 4 ? 5 - i : -1; if (j < 0) break;   /* a copy */
            pending_flush_resource(&thing[i]); pending_flush_resource(&thing[j]); end_pass();
            transition(cmd, &image[i], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL); transition(cmd, &image[j], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            for (int y = 0; y < 8; ++y) for (int x = 0; x < 8; ++x) storage[j].t[y][x] = storage[i].t[y][x]; break; }
        case 4: read_image(i); see_image(i); break;
        case 5: if (!rnd(3)) { int v = rnd(IMAGES); r10_view *old = &view[v][1]; int bound = st->dsv == old; for (uint32_t q = 0; q < st->rtv_count; ++q) bound |= st->rtv[q] == old;
            if (!bound) { vk_view *heap = malloc(sizeof *heap); *heap = be[v][1]; old->be = heap; vk_view_destroy(&device_state, old); new_view(v, 1); } } break;
        case 6: if (!rnd(4)) { end_pass(); int v = rnd(IMAGES); pending_flush_resource(&thing[v]); if (left_clear && left_clear->res == &thing[v]) left_clear = NULL; new_image(v); } break;   /* new storage */
        case 7: if (!rnd(3)) { active_occlusion = active_occlusion ? NULL : &query; if (cur.active) { occlusion_pass_end(); cur.occlusion = NULL; if (active_occlusion) { occlusion_pass_begin(); cur.occlusion = active_occlusion; } } } break;
        case 8: if (scaled && !rnd(6)) { end_pass(); if (r10_area.w) r10_area.w = 0; else { r10_area.w = r10_area.h = 6; r10_area.full_w = r10_area.full_h = SIDE; } } break;
        case 9: case 10: case 11: case 12: random_targets(); random_state(); draw(); break;
        default: random_state(); draw(); break;
        }
    }
    pending_flush_resource(NULL);   /* Present */
    end_pass();
    for (int i = 0; i < IMAGES; ++i) see_image(i);
    see(&counted, sizeof counted);
    ++device_state.frame;
}

int main(int argc, char **argv)
{
    test_mode = atoi(argv[1]); uint32_t seed = (uint32_t)atoi(argv[2]); int n = atoi(argv[3]); (void)argc;
    rng = 0x9E3779B97F4A7C15ull * (seed + 1);
    gpu_features.independentBlend = seed & 1; gpu_features.depthClamp = 1;
    hdr_wanted = seed % 11 == 10; if (seed % 13 == 12) panvk_options = PANVK_ATTACHMENT_LOADS;
    for (int i = 0; i < IMAGES; ++i) { new_image(i); for (int k = 0; k < VIEWS; ++k) new_view(i, k); }
    random_state();
    for (int p = 0; p < n; ++p) picture();
    printf("%016llx\n", (unsigned long long)seen);
    printf("mode %d seed %u: %u draws, %u cannot change their target, %u left out, %u draws and %u passes on the GPU, %d failures\n", test_mode, seed, calls_draw, idle, dropped, gpu_draws, gpu_passes, failures);
    return failures != 0;
}
