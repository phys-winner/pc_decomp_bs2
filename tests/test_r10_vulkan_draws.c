/* The Vulkan backend's draws against a mock driver: the same random frames with two settings must show the GPU the same
 * things.  Built by test_r10_vulkan_draws.py for the PC; r10_vulkan.c is compiled in unchanged.
 *
 * The mock keeps handles short of supply (a destroyed object's handle is the next one given out), runs a submission only
 * when the CPU learns that it completed (so memory, sets or views reused too early are seen), and gives every image a
 * content hash: draws mix the pipeline, the dynamic state, the fetched indices and vertices, the bytes of the constant
 * buffers, samplers and the contents of the sampled images into their targets.  A line per frame is printed. */
#define _GNU_SOURCE
#include <sys/mman.h>
#include "../android/render10/r10_vulkan.c"
#include "../android/render10/r10_claim.c"
#include "../android/render10/r10_ahead.c"          /* BIOSHOCK_R10_AHEAD: hints only, nothing may change */

/* ---------------------------------------------------------------- the mock driver */
static uint64_t mx(uint64_t h, uint64_t w) { h = (h ^ w) * 0x9FB21C651E98DF25ull; return h ^ h >> 29; }
static uint64_t bytes_hash(uint64_t h, const void *p, size_t n)
{
    const uint8_t *b = (const uint8_t *)p;
    for (; n >= 8; n -= 8, b += 8) { uint64_t w; memcpy(&w, b, 8); h = mx(h, w); }
    for (; n; --n) h = mx(h, *b++);
    return h;
}
static pthread_mutex_t mock_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
#define M_LOCK pthread_mutex_lock(&mock_lock)
#define M_UNLOCK pthread_mutex_unlock(&mock_lock)
static uint32_t mock_errors, exec_draws;
static void bad(const char *what, uint64_t a, uint64_t b)
{
    if (mock_errors++ < 40) printf("MOCK ERROR draw %u: %s (%llx %llx)\n", exec_draws, what, (unsigned long long)a, (unsigned long long)b);
}
enum { K_MEM, K_BUF, K_IMG, K_VIEW, K_SAMP, K_FB, K_PASS, K_PIPE, K_LAY, K_SETLAY, K_MODULE, K_POOL, K_SET, K_CPOOL, K_CB, K_FENCE, K_SEM, K_QP, K_N };
typedef struct mcmd { int op; uint32_t n; struct mcmd *next; uint64_t a[]; } mcmd;
typedef struct mset_slot { uint32_t type; void *obj, *obj2; uint64_t serial, offset, range; uint32_t layout; int written; } mset_slot;
typedef struct mobj {
    int kind, alive; uint64_t serial, content; struct mobj *free_next;
    uint64_t size; uint8_t *mem;                          /* buffers and memory */
    uint32_t layout[16], mips, aspect;                    /* images */
    struct mobj *ref[9]; uint64_t ref_serial[9]; uint32_t refs; /* views, framebuffers */
    VkRenderPassCreateInfo pass; VkAttachmentDescription at[9]; VkAttachmentReference cref[8], dref; int has_depth;
    uint32_t vb_n, va_n; VkVertexInputBindingDescription vbind[16]; VkVertexInputAttributeDescription vattr[32];
    uint32_t bind_n; VkDescriptorSetLayoutBinding binds[96];
    mset_slot slots[96];
    struct mobj *pool; uint32_t sets, limit[2]; int recording, pending;
    mcmd *first, **tail;
    int signaled;
    uint32_t reads[2];                                    /* modules [0], pipelines [pixel, vertex]: bytes of constant buffer 0 the program reads */
} mobj;
static mobj *free_list[K_N];
static uint64_t serials[K_N], live[K_N];
static mobj *mnew(int kind)
{
    M_LOCK;
    mobj *o = free_list[kind];
    if (o) free_list[kind] = o->free_next; else o = (mobj *)malloc(sizeof *o);
    memset(o, 0, sizeof *o);
    o->kind = kind; o->alive = 1; o->serial = ++serials[kind]; ++live[kind];
    M_UNLOCK;
    return o;
}
static void mdel(mobj *o)
{
    if (!o) return;
    M_LOCK;
    if (!o->alive) bad("destroyed twice", (uint64_t)o->kind, o->serial);
    o->alive = 0; --live[o->kind];
    o->free_next = free_list[o->kind]; free_list[o->kind] = o;
    M_UNLOCK;
}
#define O(h) ((mobj *)(h))
#define A VKAPI_ATTR
#define NEW(kind, out) do { *(void **)(out) = mnew(kind); } while (0)

static A VkResult VKAPI_CALL m_AllocateMemory(VkDevice d, const VkMemoryAllocateInfo *i, const VkAllocationCallbacks *c, VkDeviceMemory *out)
{ mobj *o = mnew(K_MEM); o->size = i->allocationSize; o->mem = (uint8_t *)mmap(NULL, o->size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); *out = (VkDeviceMemory)o; return VK_SUCCESS; }
static A void VKAPI_CALL m_FreeMemory(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *c) { if (m) { munmap(O(m)->mem, O(m)->size); mdel(O(m)); } }
static A VkResult VKAPI_CALL m_MapMemory(VkDevice d, VkDeviceMemory m, VkDeviceSize at, VkDeviceSize n, VkMemoryMapFlags f, void **out) { *out = O(m)->mem + at; return VK_SUCCESS; }
static A void VKAPI_CALL m_UnmapMemory(VkDevice d, VkDeviceMemory m) {}
static A VkResult VKAPI_CALL m_InvalidateMappedMemoryRanges(VkDevice d, uint32_t n, const VkMappedMemoryRange *r) { return VK_SUCCESS; }
static A VkResult VKAPI_CALL m_CreateBuffer(VkDevice d, const VkBufferCreateInfo *i, const VkAllocationCallbacks *c, VkBuffer *out) { mobj *o = mnew(K_BUF); o->size = i->size; *out = (VkBuffer)o; return VK_SUCCESS; }
static A VkResult VKAPI_CALL m_BindBufferMemory(VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize at) { O(b)->mem = O(m)->mem + at; return VK_SUCCESS; }
static A void VKAPI_CALL m_GetBufferMemoryRequirements(VkDevice d, VkBuffer b, VkMemoryRequirements *r) { *r = (VkMemoryRequirements){ (O(b)->size + 255) & ~255ull, 256, 1 }; }
static A VkResult VKAPI_CALL m_CreateImage(VkDevice d, const VkImageCreateInfo *i, const VkAllocationCallbacks *c, VkImage *out)
{
    mobj *o = mnew(K_IMG); o->size = (uint64_t)i->extent.width * i->extent.height * i->extent.depth * i->arrayLayers * 8; o->mips = i->mipLevels;
    o->content = mx(mx(o->serial, i->format), i->extent.width << 16 | i->extent.height); *out = (VkImage)o; return VK_SUCCESS;
}
static A VkResult VKAPI_CALL m_BindImageMemory(VkDevice d, VkImage b, VkDeviceMemory m, VkDeviceSize at) { return VK_SUCCESS; }
static A void VKAPI_CALL m_GetImageMemoryRequirements(VkDevice d, VkImage b, VkMemoryRequirements *r) { *r = (VkMemoryRequirements){ (O(b)->size + 4095) & ~4095ull, 4096, 1 }; }
static A VkResult VKAPI_CALL m_CreateImageView(VkDevice d, const VkImageViewCreateInfo *i, const VkAllocationCallbacks *c, VkImageView *out)
{
    mobj *o = mnew(K_VIEW); o->ref[0] = O(i->image); o->ref_serial[0] = O(i->image)->serial; o->mips = i->subresourceRange.baseMipLevel;
    o->content = bytes_hash(mx(i->viewType, i->format), &i->components, sizeof i->components);
    o->content = bytes_hash(o->content, &i->subresourceRange, sizeof i->subresourceRange); *out = (VkImageView)o; return VK_SUCCESS;
}
static A VkResult VKAPI_CALL m_CreateSampler(VkDevice d, const VkSamplerCreateInfo *i, const VkAllocationCallbacks *c, VkSampler *out)
{ mobj *o = mnew(K_SAMP); VkSamplerCreateInfo k = *i; k.pNext = NULL; o->content = bytes_hash(7, &k.magFilter, sizeof k - offsetof(VkSamplerCreateInfo, magFilter)); *out = (VkSampler)o; return VK_SUCCESS; }
static A VkResult VKAPI_CALL m_CreateShaderModule(VkDevice d, const VkShaderModuleCreateInfo *i, const VkAllocationCallbacks *c, VkShaderModule *out)
{ mobj *o = mnew(K_MODULE); o->content = bytes_hash(9, i->pCode, i->codeSize); o->reads[0] = i->codeSize > 32 && i->pCode[5] == (4u << 16 | 5u) ? i->pCode[7] : ~0u; *out = (VkShaderModule)o; return VK_SUCCESS; }
static A VkResult VKAPI_CALL m_CreateGraphicsPipelines(VkDevice d, VkPipelineCache pc, uint32_t n, const VkGraphicsPipelineCreateInfo *i, const VkAllocationCallbacks *c, VkPipeline *out)
{
    mobj *o = mnew(K_PIPE);
    uint64_t h = 11;
    for (uint32_t s = 0; s < i->stageCount; ++s) {
        h = mx(mx(h, i->pStages[s].stage), O(i->pStages[s].module)->content);
        o->reads[i->pStages[s].stage == VK_SHADER_STAGE_VERTEX_BIT] = O(i->pStages[s].module)->reads[0];
    }
    const VkPipelineVertexInputStateCreateInfo *v = i->pVertexInputState;
    o->vb_n = v->vertexBindingDescriptionCount; memcpy(o->vbind, v->pVertexBindingDescriptions, o->vb_n * sizeof *o->vbind);
    o->va_n = v->vertexAttributeDescriptionCount; memcpy(o->vattr, v->pVertexAttributeDescriptions, o->va_n * sizeof *o->vattr);
    h = bytes_hash(h, o->vbind, o->vb_n * sizeof *o->vbind); h = bytes_hash(h, o->vattr, o->va_n * sizeof *o->vattr);
    h = mx(h, i->pInputAssemblyState->topology);
    VkPipelineRasterizationStateCreateInfo r = *i->pRasterizationState;
    h = mx(mx(mx(mx(h, r.polygonMode), r.cullMode), r.frontFace), r.depthBiasEnable);
    VkPipelineDepthStencilStateCreateInfo z = *i->pDepthStencilState;
    h = mx(mx(mx(mx(h, z.depthTestEnable), z.depthWriteEnable), z.depthCompareOp), z.stencilTestEnable);
    h = bytes_hash(bytes_hash(h, &z.front, sizeof z.front), &z.back, sizeof z.back);
    const VkPipelineColorBlendStateCreateInfo *b = i->pColorBlendState;
    h = bytes_hash(h, b->pAttachments, b->attachmentCount * sizeof *b->pAttachments);
    if (i->pMultisampleState->pSampleMask) h = mx(h, *i->pMultisampleState->pSampleMask);
    o->content = mx(h, O(i->renderPass)->content); o->ref[0] = O(i->layout); *out = (VkPipeline)o; return VK_SUCCESS;
}
static A VkResult VKAPI_CALL m_CreateDescriptorSetLayout(VkDevice d, const VkDescriptorSetLayoutCreateInfo *i, const VkAllocationCallbacks *c, VkDescriptorSetLayout *out)
{ mobj *o = mnew(K_SETLAY); o->bind_n = i->bindingCount; memcpy(o->binds, i->pBindings, o->bind_n * sizeof *o->binds); *out = (VkDescriptorSetLayout)o; return VK_SUCCESS; }
static A VkResult VKAPI_CALL m_CreatePipelineLayout(VkDevice d, const VkPipelineLayoutCreateInfo *i, const VkAllocationCallbacks *c, VkPipelineLayout *out)
{ mobj *o = mnew(K_LAY); o->ref[0] = O(i->pSetLayouts[0]); *out = (VkPipelineLayout)o; return VK_SUCCESS; }
static A VkResult VKAPI_CALL m_CreateDescriptorPool(VkDevice d, const VkDescriptorPoolCreateInfo *i, const VkAllocationCallbacks *c, VkDescriptorPool *out)
{ mobj *o = mnew(K_POOL); o->limit[0] = i->maxSets; o->limit[1] = i->maxSets * 6; *out = (VkDescriptorPool)o; return VK_SUCCESS; }
static mobj *all_sets[1 << 17]; static uint32_t all_set_count;
static A VkResult VKAPI_CALL m_ResetDescriptorPool(VkDevice d, VkDescriptorPool p, VkDescriptorPoolResetFlags f)
{
    M_LOCK;
    uint32_t k = 0;
    for (uint32_t i = 0; i < all_set_count; ++i) if (all_sets[i]->pool == O(p)) mdel(all_sets[i]); else all_sets[k++] = all_sets[i];
    all_set_count = k; O(p)->sets = 0;
    M_UNLOCK;
    return VK_SUCCESS;
}
static uint64_t sets_allocated, sets_updated, sets_bound;
static int no_set_memory;   /* every allocation fails */
static A VkResult VKAPI_CALL m_AllocateDescriptorSets(VkDevice d, const VkDescriptorSetAllocateInfo *i, VkDescriptorSet *out)
{
    M_LOCK;
    mobj *p = O(i->descriptorPool);
    if (no_set_memory || p->sets == p->limit[0]) { M_UNLOCK; return VK_ERROR_OUT_OF_POOL_MEMORY; }
    ++p->sets; ++sets_allocated;
    mobj *o = mnew(K_SET); o->pool = p; o->ref[0] = O(i->pSetLayouts[0]); all_sets[all_set_count++] = o; *out = (VkDescriptorSet)o;
    M_UNLOCK;
    return VK_SUCCESS;
}
static int slot_of(const mobj *layout, uint32_t binding) { for (uint32_t i = 0; i < layout->bind_n; ++i) if (layout->binds[i].binding == binding) return (int)i; return -1; }
static A void VKAPI_CALL m_UpdateDescriptorSets(VkDevice d, uint32_t n, const VkWriteDescriptorSet *w, uint32_t cn, const VkCopyDescriptorSet *cp)
{
    M_LOCK;
    ++sets_updated;
    for (uint32_t i = 0; i < n; ++i) {
        mobj *s = O(w[i].dstSet);
        if (!s->alive || s->kind != K_SET) { bad("update of a dead set", w[i].dstBinding, 0); continue; }
        int at = slot_of(s->ref[0], w[i].dstBinding);
        if (at < 0 || s->ref[0]->binds[at].descriptorType != w[i].descriptorType) { bad("update outside the layout", w[i].dstBinding, 0); continue; }
        mset_slot *k = &s->slots[at];
        k->type = w[i].descriptorType; k->written = 1;
        if (w[i].pBufferInfo && !w[i].pImageInfo) { k->obj = (void *)w[i].pBufferInfo->buffer; k->serial = O(k->obj)->serial; k->offset = w[i].pBufferInfo->offset; k->range = w[i].pBufferInfo->range; }
        else {
            k->obj = w[i].descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER ? (void *)w[i].pImageInfo->sampler : (void *)w[i].pImageInfo->imageView;
            k->serial = O(k->obj)->serial; k->layout = w[i].pImageInfo->imageLayout;
        }
        if (!O(k->obj)->alive) bad("a dead object is written into a set", w[i].dstBinding, k->serial);
    }
    M_UNLOCK;
}
static A VkResult VKAPI_CALL m_CreateFramebuffer(VkDevice d, const VkFramebufferCreateInfo *i, const VkAllocationCallbacks *c, VkFramebuffer *out)
{ mobj *o = mnew(K_FB); o->refs = i->attachmentCount; for (uint32_t k = 0; k < o->refs; ++k) { o->ref[k] = O(i->pAttachments[k]); o->ref_serial[k] = o->ref[k]->serial; } *out = (VkFramebuffer)o; return VK_SUCCESS; }
static A VkResult VKAPI_CALL m_CreateRenderPass(VkDevice d, const VkRenderPassCreateInfo *i, const VkAllocationCallbacks *c, VkRenderPass *out)
{
    mobj *o = mnew(K_PASS); o->refs = i->attachmentCount; memcpy(o->at, i->pAttachments, o->refs * sizeof *o->at);
    const VkSubpassDescription *s = i->pSubpasses;
    o->mips = s->colorAttachmentCount; memcpy(o->cref, s->pColorAttachments, o->mips * sizeof *o->cref);
    if (s->pDepthStencilAttachment && s->pDepthStencilAttachment->attachment != VK_ATTACHMENT_UNUSED) { o->has_depth = 1; o->dref = *s->pDepthStencilAttachment; }
    uint64_t h = 13; for (uint32_t k = 0; k < o->refs; ++k) h = mx(h, o->at[k].format);
    o->content = h; *out = (VkRenderPass)o; return VK_SUCCESS;
}
static A VkResult VKAPI_CALL m_CreateCommandPool(VkDevice d, const VkCommandPoolCreateInfo *i, const VkAllocationCallbacks *c, VkCommandPool *out) { NEW(K_CPOOL, out); return VK_SUCCESS; }
static uint32_t reset_open;      /* command buffers reset while they were being recorded (BIOSHOCK_R10_HEAP bit 1) */
static mobj *all_cbs[4096]; static uint32_t all_cb_count;
static void cb_clear(mobj *cb) { for (mcmd *c = cb->first; c;) { mcmd *n = c->next; free(c); c = n; } cb->first = NULL; cb->tail = &cb->first; }
static A VkResult VKAPI_CALL m_ResetCommandPool(VkDevice d, VkCommandPool p, VkCommandPoolResetFlags f)
{
    M_LOCK;
    for (uint32_t i = 0; i < all_cb_count; ++i) if (all_cbs[i]->pool == O(p)) {
        if (all_cbs[i]->pending) bad("pool reset while a command buffer is pending", i, 0);
        if (all_cbs[i]->recording == 1) ++reset_open;
        cb_clear(all_cbs[i]); all_cbs[i]->recording = 0;
    }
    M_UNLOCK;
    return VK_SUCCESS;
}
static A VkResult VKAPI_CALL m_AllocateCommandBuffers(VkDevice d, const VkCommandBufferAllocateInfo *i, VkCommandBuffer *out)
{ M_LOCK; mobj *o = mnew(K_CB); o->pool = O(i->commandPool); o->tail = &o->first; all_cbs[all_cb_count++] = o; *out = (VkCommandBuffer)o; M_UNLOCK; return VK_SUCCESS; }
static A VkResult VKAPI_CALL m_BeginCommandBuffer(VkCommandBuffer cb, const VkCommandBufferBeginInfo *i)
{ if (O(cb)->recording || O(cb)->first) bad("begin of a command buffer that was not reset", O(cb)->serial, 0); O(cb)->recording = 1; return VK_SUCCESS; }
static A VkResult VKAPI_CALL m_EndCommandBuffer(VkCommandBuffer cb) { if (O(cb)->recording != 1) bad("end without begin", O(cb)->serial, 0); O(cb)->recording = 2; return VK_SUCCESS; }

enum { C_PIPE, C_VIEWPORT, C_SCISSOR, C_BLEND, C_STENCIL, C_SETS, C_IB, C_VB, C_DRAW, C_DRAWI, C_COPYBUF, C_COPYIMG, C_BLIT, C_B2I, C_I2B, C_CLEARIMG, C_CLEARAT,
       C_BARRIER, C_PASS, C_ENDPASS, C_FILL };
static uint64_t *rec(VkCommandBuffer cb, int op, uint32_t n)
{
    if (O(cb)->recording != 1) bad("a command outside begin and end", (uint64_t)op, O(cb)->serial);
    mcmd *c = (mcmd *)calloc(1, sizeof *c + n * 8u);
    c->op = op; c->n = n;
    *O(cb)->tail = c; O(cb)->tail = &c->next;
    return c->a;
}
static void put(uint64_t *a, const void *p, size_t n) { memcpy(a, p, n); }
#define W(n) (uint32_t)(((n) + 7) / 8)
static A void VKAPI_CALL m_CmdBindPipeline(VkCommandBuffer cb, VkPipelineBindPoint b, VkPipeline p) { rec(cb, C_PIPE, 1)[0] = (uint64_t)p; }
static A void VKAPI_CALL m_CmdSetViewport(VkCommandBuffer cb, uint32_t f, uint32_t n, const VkViewport *v) { put(rec(cb, C_VIEWPORT, W(sizeof *v)), v, sizeof *v); }
static A void VKAPI_CALL m_CmdSetScissor(VkCommandBuffer cb, uint32_t f, uint32_t n, const VkRect2D *v) { put(rec(cb, C_SCISSOR, W(sizeof *v)), v, sizeof *v); }
static A void VKAPI_CALL m_CmdSetBlendConstants(VkCommandBuffer cb, const float c[4]) { put(rec(cb, C_BLEND, 2), c, 16); }
static A void VKAPI_CALL m_CmdSetStencilReference(VkCommandBuffer cb, VkStencilFaceFlags f, uint32_t r) { rec(cb, C_STENCIL, 1)[0] = r; }
static A void VKAPI_CALL m_CmdBindDescriptorSets(VkCommandBuffer cb, VkPipelineBindPoint b, VkPipelineLayout l, uint32_t f, uint32_t n, const VkDescriptorSet *s, uint32_t dn, const uint32_t *dy)
{ uint64_t *a = rec(cb, C_SETS, 4 + dn); a[0] = (uint64_t)l; a[1] = (uint64_t)s[0]; a[2] = O(s[0])->serial; a[3] = dn; for (uint32_t i = 0; i < dn; ++i) a[4 + i] = dy[i]; ++sets_bound; }
static A void VKAPI_CALL m_CmdBindIndexBuffer(VkCommandBuffer cb, VkBuffer b, VkDeviceSize at, VkIndexType t) { uint64_t *a = rec(cb, C_IB, 4); a[0] = (uint64_t)b; a[1] = O(b)->serial; a[2] = at; a[3] = t; }
static A void VKAPI_CALL m_CmdBindVertexBuffers(VkCommandBuffer cb, uint32_t f, uint32_t n, const VkBuffer *b, const VkDeviceSize *at)
{ for (uint32_t i = 0; i < n; ++i) { uint64_t *a = rec(cb, C_VB, 4); a[0] = f + i; a[1] = (uint64_t)b[i]; a[2] = O(b[i])->serial; a[3] = at[i]; } }
static A void VKAPI_CALL m_CmdDraw(VkCommandBuffer cb, uint32_t v, uint32_t i, uint32_t fv, uint32_t fi) { uint64_t *a = rec(cb, C_DRAW, 5); a[0] = v; a[1] = i; a[2] = fv; a[3] = 0; a[4] = fi; }
static A void VKAPI_CALL m_CmdDrawIndexed(VkCommandBuffer cb, uint32_t n, uint32_t i, uint32_t f, int32_t bv, uint32_t fi) { uint64_t *a = rec(cb, C_DRAWI, 5); a[0] = n; a[1] = i; a[2] = f; a[3] = (uint64_t)(int64_t)bv; a[4] = fi; }
static A void VKAPI_CALL m_CmdCopyImage(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage t, VkImageLayout tl, uint32_t n, const VkImageCopy *r)
{ uint64_t *a = rec(cb, C_COPYIMG, 7); a[0] = (uint64_t)s; a[1] = sl; a[2] = (uint64_t)t; a[3] = tl; a[4] = bytes_hash(17, r, n * sizeof *r); a[5] = r->srcSubresource.mipLevel; a[6] = r->dstSubresource.mipLevel; }
static A void VKAPI_CALL m_CmdBlitImage(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage t, VkImageLayout tl, uint32_t n, const VkImageBlit *r, VkFilter f)
{ uint64_t *a = rec(cb, C_COPYIMG, 7); a[0] = (uint64_t)s; a[1] = sl; a[2] = (uint64_t)t; a[3] = tl; a[4] = bytes_hash(19, r, n * sizeof *r); a[5] = r->srcSubresource.mipLevel; a[6] = r->dstSubresource.mipLevel; }
static A void VKAPI_CALL m_CmdCopyBufferToImage(VkCommandBuffer cb, VkBuffer b, VkImage t, VkImageLayout tl, uint32_t n, const VkBufferImageCopy *r)
{ uint64_t *a = rec(cb, C_B2I, 6); a[0] = (uint64_t)b; a[1] = r->bufferOffset; a[2] = (uint64_t)t; a[3] = tl; a[4] = r->imageSubresource.mipLevel; a[5] = (uint64_t)r->imageExtent.width * r->imageExtent.height * 4; }
static A void VKAPI_CALL m_CmdFillBuffer(VkCommandBuffer cb, VkBuffer b, VkDeviceSize at, VkDeviceSize n, uint32_t v) { uint64_t *a = rec(cb, C_FILL, 4); a[0] = (uint64_t)b; a[1] = at; a[2] = n; a[3] = v; }
static A void VKAPI_CALL m_CmdClearColorImage(VkCommandBuffer cb, VkImage t, VkImageLayout l, const VkClearColorValue *v, uint32_t n, const VkImageSubresourceRange *r)
{ uint64_t *a = rec(cb, C_CLEARIMG, 3); a[0] = (uint64_t)t; a[1] = l; a[2] = bytes_hash(23, v, sizeof *v); }
static A void VKAPI_CALL m_CmdClearAttachments(VkCommandBuffer cb, uint32_t n, const VkClearAttachment *t, uint32_t rn, const VkClearRect *r)
{ uint64_t *a = rec(cb, C_CLEARAT, 3); a[0] = t->aspectMask; a[1] = t->colorAttachment; a[2] = bytes_hash(bytes_hash(29, &t->clearValue, sizeof t->clearValue), r, sizeof *r); }
static A void VKAPI_CALL m_CmdPipelineBarrier(VkCommandBuffer cb, VkPipelineStageFlags s, VkPipelineStageFlags t, VkDependencyFlags f, uint32_t mn, const VkMemoryBarrier *m, uint32_t bn,
                                              const VkBufferMemoryBarrier *b, uint32_t n, const VkImageMemoryBarrier *i)
{ for (uint32_t k = 0; k < n; ++k) { uint64_t *a = rec(cb, C_BARRIER, 5); a[0] = (uint64_t)i[k].image; a[1] = i[k].oldLayout; a[2] = i[k].newLayout; a[3] = i[k].subresourceRange.baseMipLevel; a[4] = i[k].subresourceRange.levelCount; } }
static A void VKAPI_CALL m_CmdBeginRenderPass(VkCommandBuffer cb, const VkRenderPassBeginInfo *i, VkSubpassContents c)
{ uint64_t *a = rec(cb, C_PASS, 4 + 2 * 9); a[0] = (uint64_t)i->renderPass; a[1] = (uint64_t)i->framebuffer; a[2] = O(i->framebuffer)->serial; put(a + 3, &i->renderArea.extent, 8); put(a + 4, i->pClearValues, i->clearValueCount * sizeof(VkClearValue)); }
static A void VKAPI_CALL m_CmdEndRenderPass(VkCommandBuffer cb) { rec(cb, C_ENDPASS, 1); }

/* The GPU: everything runs when the CPU learns that it is done. */
typedef struct msubmit { mobj *cb[4]; uint32_t n; mobj *fence; } msubmit;
static msubmit queue_[4096]; static uint64_t queue_head, queue_tail;
static uint64_t frame_trace, draw_trace;   /* with and without barriers and pass boundaries */
static FILE *draw_log;
static uint8_t *range_of(mobj *b, uint64_t at, uint64_t n, uint64_t *len) { if (at >= b->size) { *len = 0; return NULL; } *len = n < b->size - at ? n : b->size - at; return b->mem + at; }
static void check_layout(mobj *im, uint32_t mip, uint32_t want, const char *what) { if (!im->alive) bad("a dead image is used", im->serial, 0); else if (im->layout[mip] != want) bad(what, im->layout[mip], want); }
static void run_cb(mobj *cb)
{
    mobj *pipe = NULL, *pass = NULL, *fb = NULL, *set = NULL, *set_layout = NULL, *ib = NULL, *vb[16] = { 0 };
    uint64_t vp = 0, sc = 0, bl = 0, st = 0, dyn[96], vb_at[16] = { 0 }, ib_at = 0; uint32_t dn = 0, it = 0;
    for (mcmd *c = cb->first; c; c = c->next) {
        uint64_t *a = c->a;
        switch (c->op) {
        case C_PIPE: pipe = O(a[0]); if (!pipe->alive) bad("a dead pipeline is bound", pipe->serial, 0); break;
        case C_VIEWPORT: vp = bytes_hash(1, a, sizeof(VkViewport)); break;
        case C_SCISSOR: sc = bytes_hash(1, a, sizeof(VkRect2D)); break;
        case C_BLEND: bl = bytes_hash(1, a, 16); break;
        case C_STENCIL: st = a[0]; break;
        case C_SETS:
            set = O(a[1]); set_layout = O(a[0])->ref[0]; dn = (uint32_t)a[3]; memcpy(dyn, a + 4, dn * 8);
            if (!set->alive || set->serial != a[2]) bad("a set was reset before its commands ran", set->serial, a[2]);
            break;
        case C_IB: ib = O(a[0]); if (!ib->alive || ib->serial != a[1]) bad("a dead index buffer", a[1], 0); ib_at = a[2]; it = (uint32_t)a[3]; break;
        case C_VB: vb[a[0]] = O(a[1]); if (!O(a[1])->alive || O(a[1])->serial != a[2]) bad("a dead vertex buffer", a[2], 0); vb_at[a[0]] = a[3]; break;
        case C_DRAW: case C_DRAWI: {
            ++exec_draws;
            uint64_t h = 31;
            if (!pipe || !pass) { bad("a draw without pipeline or pass", 0, 0); break; }
            h = mx(mx(mx(mx(mx(h, pipe->content), vp), sc), bl), st); h = bytes_hash(h, a, 40);
            if (draw_log) fprintf(draw_log, "%u pipe %llx vp %llx sc %llx blend %llx stencil %llx\n", exec_draws, (unsigned long long)pipe->content, (unsigned long long)vp, (unsigned long long)sc, (unsigned long long)bl, (unsigned long long)st);
            int reads = pipe->ref[0]->ref[0]->bind_n != 0;   /* a program without bindings does not care what is bound */
            if (reads && pipe->ref[0]->ref[0] != set_layout) bad("the bound set has another program's layout", 0, 0);
            uint32_t di = 0;
            for (uint32_t i = 0, last = 0; reads && set && i < set_layout->bind_n; ++i) {   /* in binding order, as dynamic offsets are */
                uint32_t best = UINT32_MAX, k = 0;
                for (uint32_t j = 0; j < set_layout->bind_n; ++j) if (set_layout->binds[j].binding < best && (!i || set_layout->binds[j].binding > last)) { best = set_layout->binds[j].binding; k = j; }
                last = best;
                mset_slot *s = &set->slots[k];
                if (!s->written) { bad("a binding was never written", best, set->serial); continue; }
                mobj *o = O(s->obj);
                if (!o->alive || o->serial != s->serial) { bad("a set holds a destroyed object", best, s->serial); continue; }
                h = mx(mx(h, best), s->type);
                if (s->type == VK_DESCRIPTOR_TYPE_SAMPLER) h = mx(h, o->content);
                else if (s->type == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) {
                    mobj *im = o->ref[0];
                    check_layout(im, o->mips, s->layout, "a sampled image is in another layout");
                    h = mx(mx(mx(h, o->content), im->content), s->layout);
                } else {
                    uint64_t at = s->offset + (s->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC ? dyn[di++] : 0), n;
                    uint8_t *p = range_of(o, at, s->range, &n);
                    if (best % 160 == 0 && n > pipe->reads[best / 160]) n = pipe->reads[best / 160];      /* the rest may be anything */
                    h = mx(bytes_hash(h, p, n), s->range);
                }
                if (draw_log) fprintf(draw_log, "%u binding %u type %u object %llu: %llx\n", exec_draws, best, s->type, (unsigned long long)o->serial, (unsigned long long)h);
            }
            if (reads && set && di != dn) bad("wrong number of dynamic offsets", di, dn);
            uint32_t n = (uint32_t)a[0] < 256 ? (uint32_t)a[0] : 256;
            for (uint32_t i = 0; i < n; ++i) {
                uint64_t v = a[2] + i, len;
                if (c->op == C_DRAWI) {
                    uint32_t is = it == VK_INDEX_TYPE_UINT32 ? 4 : 2, x = 0;
                    uint8_t *p = range_of(ib, ib_at + v * is, is, &len);
                    if (len == is) memcpy(&x, p, is);
                    h = mx(h, x); v = (uint64_t)((int64_t)x + (int64_t)a[3]);
                }
                for (uint32_t k = 0; k < pipe->va_n; ++k) for (uint32_t b = 0; b < pipe->vb_n; ++b) if (pipe->vbind[b].binding == pipe->vattr[k].binding) {
                    uint32_t slot = pipe->vattr[k].binding;
                    if (!vb[slot]) { bad("no vertex buffer", slot, 0); continue; }
                    uint8_t *p = range_of(vb[slot], vb_at[slot] + v * pipe->vbind[b].stride + pipe->vattr[k].offset, 4, &len);
                    h = bytes_hash(h, p, len);
                }
            }
            for (uint32_t i = 0; i < fb->refs; ++i) { mobj *im = fb->ref[i]->ref[0]; im->content = mx(im->content, h); }
            frame_trace = mx(frame_trace, h); draw_trace = mx(draw_trace, h);
            if (draw_log) fprintf(draw_log, "%u %016llx\n", exec_draws, (unsigned long long)h);
            break; }
        case C_COPYIMG: check_layout(O(a[0]), (uint32_t)a[5], (uint32_t)a[1], "copy source layout"); check_layout(O(a[2]), (uint32_t)a[6], (uint32_t)a[3], "copy target layout");
            O(a[2])->content = mx(mx(O(a[2])->content, O(a[0])->content), a[4]); break;
        case C_B2I: { uint64_t n; check_layout(O(a[2]), (uint32_t)a[4], (uint32_t)a[3], "upload layout"); uint8_t *p = range_of(O(a[0]), a[1], a[5], &n); O(a[2])->content = bytes_hash(mx(O(a[2])->content, a[4]), p, n); break; }
        case C_CLEARIMG: check_layout(O(a[0]), 0, (uint32_t)a[1], "clear layout"); O(a[0])->content = a[2]; break;
        case C_CLEARAT: for (uint32_t i = 0; i < fb->refs; ++i) { mobj *im = fb->ref[i]->ref[0]; im->content = mx(mx(mx(im->content, a[0]), a[1]), a[2]); } break;
        case C_BARRIER: {
            mobj *im = O(a[0]);
            for (uint32_t m = (uint32_t)a[3]; m < im->mips && (a[4] == VK_REMAINING_MIP_LEVELS || m < a[3] + a[4]); ++m) { if (a[1]) check_layout(im, m, (uint32_t)a[1], "barrier from another layout"); im->layout[m] = (uint32_t)a[2]; }
            if (pass) bad("a barrier inside a pass", 0, 0);
            frame_trace = mx(mx(mx(frame_trace, im->serial), a[1]), a[2]);
            break; }
        case C_PASS:
            pass = O(a[0]); fb = O(a[1]);
            if (!fb->alive || fb->serial != a[2]) bad("a dead framebuffer", a[2], 0);
            for (uint32_t i = 0; i < fb->refs; ++i) {
                mobj *v = fb->ref[i], *im = v->ref[0];
                if (!v->alive || v->serial != fb->ref_serial[i] || im->serial != v->ref_serial[0]) { bad("a framebuffer of a destroyed view", v->serial, 0); continue; }
                check_layout(im, v->mips, pass->at[i].initialLayout, "attachment layout");
                im->layout[v->mips] = pass->at[i].finalLayout;
                uint64_t clear = bytes_hash(37, a + 4 + 2 * i, 16);
                if (pass->at[i].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) im->content = mx(clear, a[3]);
                if (pass->at[i].stencilLoadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) im->content = mx(im->content, clear);
                frame_trace = mx(mx(mx(frame_trace, im->serial), pass->at[i].loadOp), pass->at[i].storeOp);
            }
            break;
        case C_ENDPASS: pass = NULL; break;
        case C_FILL: for (uint64_t i = 0; i < a[2]; i += 4) { uint32_t v = (uint32_t)a[3]; memcpy(O(a[0])->mem + a[1] + i, &v, 4); } break;
        default: break;
        }
    }
}
static void run_one(void)
{
    msubmit *s = &queue_[queue_tail++ % 4096];
    for (uint32_t i = 0; i < s->n; ++i) { run_cb(s->cb[i]); s->cb[i]->pending = 0; }
    if (s->fence) s->fence->signaled = 2;
}
static A VkResult VKAPI_CALL m_QueueSubmit(VkQueue q, uint32_t n, const VkSubmitInfo *i, VkFence f)
{
    M_LOCK;
    msubmit *s = &queue_[queue_head++ % 4096];
    s->n = i->commandBufferCount; s->fence = O(f);
    for (uint32_t k = 0; k < s->n; ++k) { s->cb[k] = O(i->pCommandBuffers[k]); if (s->cb[k]->recording != 2) bad("a command buffer was submitted while it recorded", k, 0); s->cb[k]->pending = 1; }
    if (f) O(f)->signaled = 1;
    if (queue_head & 1) while (queue_tail < queue_head) run_one();               /* a GPU without a delay; the other submissions run at a fence */
    M_UNLOCK;
    return VK_SUCCESS;
}
static A VkResult VKAPI_CALL m_WaitForFences(VkDevice d, uint32_t n, const VkFence *f, VkBool32 all, uint64_t t)
{ M_LOCK; for (uint32_t i = 0; i < n; ++i) { while (O(f[i])->signaled == 1 && queue_tail < queue_head) run_one(); if (O(f[i])->signaled != 2) bad("a wait for a fence nobody signals", 0, 0); } M_UNLOCK; return VK_SUCCESS; }
static A VkResult VKAPI_CALL m_GetFenceStatus(VkDevice d, VkFence f) { return O(f)->signaled == 2 ? VK_SUCCESS : VK_NOT_READY; }
static A VkResult VKAPI_CALL m_ResetFences(VkDevice d, uint32_t n, const VkFence *f) { for (uint32_t i = 0; i < n; ++i) O(f[i])->signaled = 0; return VK_SUCCESS; }
static A VkResult VKAPI_CALL m_CreateFence(VkDevice d, const VkFenceCreateInfo *i, const VkAllocationCallbacks *c, VkFence *out) { NEW(K_FENCE, out); return VK_SUCCESS; }
static A VkResult VKAPI_CALL m_CreateSemaphore(VkDevice d, const VkSemaphoreCreateInfo *i, const VkAllocationCallbacks *c, VkSemaphore *out) { NEW(K_SEM, out); return VK_SUCCESS; }
static A VkResult VKAPI_CALL m_QueueWaitIdle(VkQueue q) { M_LOCK; while (queue_tail < queue_head) run_one(); M_UNLOCK; return VK_SUCCESS; }
static A VkResult VKAPI_CALL m_DeviceWaitIdle(VkDevice q) { return m_QueueWaitIdle(NULL); }
static A VkResult VKAPI_CALL m_CreatePipelineCache(VkDevice d, const VkPipelineCacheCreateInfo *i, const VkAllocationCallbacks *c, VkPipelineCache *out) { *out = (VkPipelineCache)(uintptr_t)8; return VK_SUCCESS; }
#define DEL(name, type) static A void VKAPI_CALL m_Destroy##name(VkDevice d, type o, const VkAllocationCallbacks *c) { mdel(O(o)); }
DEL(Buffer, VkBuffer) DEL(Image, VkImage) DEL(ImageView, VkImageView) DEL(Sampler, VkSampler) DEL(Framebuffer, VkFramebuffer) DEL(Pipeline, VkPipeline) DEL(ShaderModule, VkShaderModule)
DEL(DescriptorSetLayout, VkDescriptorSetLayout) DEL(PipelineLayout, VkPipelineLayout)
static A void VKAPI_CALL m_GetPhysicalDeviceFormatProperties(VkPhysicalDevice g, VkFormat f, VkFormatProperties *p) { memset(p, 0xFF, sizeof *p); }
#define NONE(name) static void no_##name(void) { fprintf(stderr, "an unexpected call of " #name "\n"); abort(); }
VK_INSTANCE_FUNCS(NONE) VK_DEVICE_FUNCS(NONE)
#undef NONE

/* ---------------------------------------------------------------- what the backend needs from the port */
uint32_t g_cur_func, g_icall_from[ICALL_TRACE_SIZE], g_icall_trace[ICALL_TRACE_SIZE], g_icall_trace_idx;
r10_device *r10_dev;
r10_scene_area_t r10_area;
const uint8_t *r10_lib;
static int srgb_on = 1, verbose;
int void_bioshock_srgb_textures(void) { return srgb_on; }
uint64_t r10_now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
int r10_env_int(const char *name, int fallback, int lo, int hi) { const char *e = getenv(name); int v = e ? atoi(e) : fallback; return v < lo || v > hi ? fallback : v; }
void void_log(const char *f, ...) { char t[1024]; va_list ap; va_start(ap, f); vsnprintf(t, sizeof t, f, ap); va_end(ap); if (verbose || strstr(t, "DRAW CACHE") || strstr(t, "descriptor sets per frame")) fprintf(stderr, "%s\n", t); }
_Noreturn void void_fatal(const char *f, ...) { va_list ap; va_start(ap, f); vprintf(f, ap); va_end(ap); puts(""); abort(); }
int __android_log_print(int p, const char *t, const char *f, ...) { return 0; }
void void_native_worker_offload_begin(void) {}
void void_native_worker_affinity_begin(void) {}
void void_native_worker_affinity_end(void) {}
void void_perf_add(int k, uint64_t n, uint64_t b) {}
void void_blocking_begin_reason(int r) {}
void void_blocking_end(void) {}
void void_machine_lend_begin(void) {}
void void_machine_lend_end(void) {}
const char *void_data_dir(void) { return NULL; }
static uint32_t shadow_next = 0x10000;
int r10_resource_shadow(r10_device *d, r10_resource *r) { if (!r->shadow) { r->shadow = shadow_next; shadow_next += (r->desc.width + 63) & ~63u; } return 1; }
/* LATE=1: the bytes of a dynamic buffer arrive only when somebody waits for them, as with android/host/bioshock_skin_async.c (r10_claim.c is the real one). */
static int late, fresh;
static struct { uint32_t va, bytes, ticket; uint8_t *data, *ring; int open; } late_job[R10_CLAIMS];
static uint32_t late_ticket;
static uint64_t late_claims, late_ring, late_waits;
static void late_wait(uint32_t ticket)
{
    const uint32_t i = ticket % R10_CLAIMS;
    if (late_job[i].ticket != ticket || !late_job[i].open) return;
    late_job[i].open = 0; ++late_waits;
    memcpy(GPTR(late_job[i].va), late_job[i].data, late_job[i].bytes);
    if (late_job[i].ring) memcpy(late_job[i].ring, late_job[i].data, late_job[i].bytes);
}
const uint8_t *r10_buffer_shadow(r10_resource *r) { if (r->pending) r10_shadow_finish(r, 0, ~0u, 0); return r->shadow ? (const uint8_t *)GPTR(r->shadow) : NULL; }
void r10_subresource_size(const r10_resource *r, uint32_t sub, uint32_t *w, uint32_t *h, uint32_t *depth)
{ uint32_t m = sub % r->desc.mips; *w = r->desc.width >> m ? r->desc.width >> m : 1; *h = r->desc.height >> m ? r->desc.height >> m : 1; *depth = 1; }
void r10_stream_vertex_range(const r10_device *d, const r10_draw *dr, uint32_t slot, int gles, uint32_t *lo, uint32_t *hi)
{ *lo = d->st.vb[slot].offset + dr->vertex_lo * d->st.vb[slot].stride; *hi = d->st.vb[slot].offset + dr->vertex_hi * d->st.vb[slot].stride; }
void r10_verify_stream(r10_device *d, const r10_draw *dr, r10_stream_visible v, int g) {}
uint32_t r10_sampler_filter(const r10_sampler_desc *sd, uint32_t *a) { *a = sd->max_anisotropy; return sd->filter; }
float r10_sampler_lod_bias(const r10_sampler_desc *sd, uint32_t f) { return sd->mip_lod_bias; }
/* A program as the translator writes it, as far as r10_spirv_constants.h looks: which registers of constant buffer 0 it reads. Word 7 tells the mock driver. */
static uint32_t cb0_known;
uint32_t *r10_shaderlib_spirv(const r10_lib_shader *s, int noclip, uint32_t *words)
{
    enum { CB = 7, ZERO = 8, REG = 9 };                /* ids: the buffer, the constant 0, the constants of the registers */
    uint32_t *w = (uint32_t *)malloc(4 * 256), n = 0, x = (uint32_t)s->hash * 2654435761u ^ s->type, top = 0;
#define X() (x ^= x << 13, x ^= x >> 17, x ^= x << 5, x)
    const uint32_t base = s->type ? 160 : 0, count = X() % 6, dynamic = X() % 7 == 0;
    w[n++] = 0x07230203u; w[n++] = 0x10300u; w[n++] = (uint32_t)s->hash; w[n++] = 40; w[n++] = 0;
    w[n++] = 4u << 16 | 5u; w[n++] = CB; const uint32_t told = n; w[n++] = 0; w[n++] = 0;
    w[n++] = 4u << 16 | 71u; w[n++] = CB; w[n++] = 33; w[n++] = base;
    w[n++] = 4u << 16 | 71u; w[n++] = 30; w[n++] = 33; w[n++] = base + 16;
    w[n++] = 4u << 16 | 71u; w[n++] = 31; w[n++] = 6; w[n++] = 16;
    w[n++] = 4u << 16 | 43u; w[n++] = 2; w[n++] = ZERO; w[n++] = 0;
    for (uint32_t k = 0; k < count; ++k) {
        const uint32_t reg = X() % (X() % 3 ? 8 : 90);
        w[n++] = 4u << 16 | 43u; w[n++] = 2; w[n++] = REG + k; w[n++] = reg;
        if (reg + 1 > top) top = reg + 1;
    }
    w[n++] = 4u << 16 | 59u; w[n++] = 3; w[n++] = CB; w[n++] = 2;
    for (uint32_t k = 0; k < count; ++k) { w[n++] = 6u << 16 | 65u; w[n++] = 4; w[n++] = 20 + k; w[n++] = CB; w[n++] = ZERO; w[n++] = REG + k; }
    if (dynamic) { w[n++] = 6u << 16 | 65u; w[n++] = 4; w[n++] = 28; w[n++] = CB; w[n++] = ZERO; w[n++] = 20; }
    w[n++] = 1u << 16 | 253u;
    w[told] = dynamic ? ~0u : top * 16u;
    cb0_known += !dynamic;
    *words = n; return w;
}
const r10_lib_shader *r10_shaderlib_by_hash(uint64_t h, int t) { return NULL; }
uint64_t r10_shaderlib_key(void) { return 1; }
int r10_shaderlib_warmup(r10_warmup *o) { return 0; }
void r10_shaderlib_warmup_release(void) {}
void r10_demand_thread_setup(void) {}
int r10_background_thread_setup(void) { return 0; }
void r10_fit(uint32_t a, uint32_t b, uint32_t c, uint32_t d, int32_t *x, int32_t *y, int32_t *w, int32_t *h) { abort(); }
void r10_fsr_constants(uint32_t e[16], uint32_t r[4], float a, float b, float c, float d, float f, float g, float h) { abort(); }
void r10_gamma_curve(float c[24]) { abort(); }
int ANativeWindow_getWidth(ANativeWindow *w) { return 0; }
int ANativeWindow_getHeight(ANativeWindow *w) { return 0; }
void ANativeWindow_release(ANativeWindow *w) {}
PFN_vkGetInstanceProcAddr r10_vk_loader(char *e, size_t n, uint32_t *o) { return NULL; }
int r10_vk_driver_active(PFN_vkGetInstanceProcAddr g, VkInstance i, VkPhysicalDevice p, const VkPhysicalDeviceProperties *q, uint32_t a) { return 1; }
void r10_note_present(void) {}
void r10_pace_frame(const char *m, int v) {}
int r10_pack_family(void) { return 0; }
void r10_renderer_failed(int l, const char *w) { abort(); }
int r10_renderer_has_presented(void) { return 1; }
void r10_start_error(const char *f, ...) {}

/* ---------------------------------------------------------------- the scene */
static uint64_t rng = 1;
static uint32_t rnd(uint32_t n) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return n ? (uint32_t)((rng >> 11) % n) : 0; }
static int chance(uint32_t percent) { return rnd(100) < percent; }
static r10_device dev_, *D = &dev_;
#define TEXTURES 40
#define TARGETS 6
#define DEPTHS 2
typedef struct tex { r10_resource r; r10_view srv[2], rtv, dsv; int used, kind; } tex;   /* kind 0 texture, 1 target, 2 depth */
static tex texs[TEXTURES];
static r10_state_object samplers[12], blends[6], depths[6], rasters[4];
static int sampler_used[12];
static r10_resource cbs[16], vbs[10], ibs[4], dyn_vb[3], dyn_ib;
static r10_lib_binding lib_bindings[40][24];
static struct { r10_shader s; int used; } shaders[40];   /* even: vertex */
static r10_layout layouts[4];
static r10_draw draw_;
typedef struct material { int vs, ps, srv[8], srv_view[8], smp[8]; } material;
static material materials[24];
static uint8_t lib_blob[4096];
static struct { uint8_t memory[1024 + sizeof lib_bindings]; _Alignas(16) r10_lib_shader shaders[40]; } lib_all;      /* the library: offsets from its start */
#define libs lib_all.shaders
#define lib_memory lib_all.memory

static void obj_new(r10_object *o, r10_kind k) { memset(o, 0, sizeof *o); o->kind = k; o->id = ++D->next_id; o->com.refs = 1; }
static void view_new(tex *t, r10_view *v, r10_kind kind, uint32_t format, uint32_t dimension, uint32_t mip, uint32_t mips)
{
    memset(v, 0, sizeof *v);
    obj_new(&v->obj, kind);
    v->res = &t->r; v->format = format; v->fmt = r10_format_get(format); v->dimension = dimension; v->first_mip = mip; v->mips = mips; v->layers = 1;
    if (!vk_view_create(D, v)) abort();
}
static uint8_t scratch[1 << 20];
static void fill(uint32_t n) { for (uint32_t i = 0; i < n; i += 8) { rnd(0); memcpy(scratch + i, &rng, 8); } }
static void tex_upload(tex *t)
{
    uint32_t w, h, dd, m = rnd(t->r.desc.mips);
    r10_subresource_size(&t->r, m, &w, &h, &dd);
    fill(w * h * 4);
    vk_resource_update(D, &t->r, m, 0, 0, 0, w, h, 1, scratch, w * 4, w * h * 4);
}
static void tex_new(int i)
{
    tex *t = &texs[i];
    memset(t, 0, sizeof *t);
    t->used = 1;
    t->kind = i < TARGETS ? 1 : i < TARGETS + DEPTHS ? 2 : 0;
    obj_new(&t->r.obj, R10_KIND_TEXTURE2D);
    static const uint32_t color[4] = { 28, 29, 28, 29 };
    uint32_t f = t->kind == 1 ? (i & 1 ? 10 : 28) : t->kind == 2 ? 45 : color[rnd(4)];
    uint32_t big = t->kind && i % 3 == 0 ? 1024 : 64;
    t->r.desc = (r10_resource_desc){ R10_DIM_TEXTURE2D, t->kind ? big : 16u << rnd(3), t->kind ? big : 16, 1, t->kind ? 1 : 1 + rnd(3), 1, f, 1, 0, D3D10_USAGE_DEFAULT,
        D3D10_BIND_SHADER_RESOURCE | (t->kind == 1 ? D3D10_BIND_RENDER_TARGET : t->kind == 2 ? D3D10_BIND_DEPTH_STENCIL : 0), 0, 0 };
    t->r.fmt = t->r.store = r10_format_get(f);
    t->r.subresources = t->r.desc.mips;
    if (!vk_resource_create(D, &t->r, NULL)) abort();
    if (!t->kind) for (uint32_t m = 0; m < t->r.desc.mips; ++m) tex_upload(t);
    view_new(t, &t->srv[0], R10_KIND_SRV, t->kind == 2 ? 46 : f, D3D10_SRV_DIMENSION_TEXTURE2D, 0, t->r.desc.mips);
    view_new(t, &t->srv[1], R10_KIND_SRV, t->kind == 2 ? 46 : f == 29 ? 28 : f, D3D10_SRV_DIMENSION_TEXTURE2D, t->r.desc.mips - 1, 1);
    if (t->kind == 1) view_new(t, &t->rtv, R10_KIND_RTV, f, D3D10_RTV_DIMENSION_TEXTURE2D, 0, 1);
    if (t->kind == 2) view_new(t, &t->dsv, R10_KIND_DSV, f, D3D10_DSV_DIMENSION_TEXTURE2D, 0, 1);
}
static r10_stage_state *stages[2];
static void set_srv(int stage, uint32_t slot, r10_view *v)
{ if (stages[stage]->srv[slot] != v) { stages[stage]->srv[slot] = v; D->st.dirty |= stage ? R10_DIRTY_VS_RESOURCES : R10_DIRTY_PS_RESOURCES; } }
static void set_smp(int stage, uint32_t slot, r10_state_object *v)
{ if (stages[stage]->sampler[slot] != v) { stages[stage]->sampler[slot] = v; D->st.dirty |= stage ? R10_DIRTY_VS_RESOURCES : R10_DIRTY_PS_RESOURCES; } }
static void set_cb(int stage, uint32_t slot, r10_resource *v)
{ if (stages[stage]->cb[slot] != v) { stages[stage]->cb[slot] = v; D->st.dirty |= stage ? R10_DIRTY_VS_CB : R10_DIRTY_PS_CB; } }
static void unbind_view(r10_view *v)
{
    for (int s = 0; s < 2; ++s) for (int i = 0; i < 8; ++i) if (stages[s]->srv[i] == v) set_srv(s, i, NULL);
    for (uint32_t i = 0; i < D->st.rtv_count; ++i) if (D->st.rtv[i] == v) { D->st.rtv[i] = NULL; D->st.dirty |= R10_DIRTY_TARGETS; }
    if (D->st.dsv == v) { D->st.dsv = NULL; D->st.dirty |= R10_DIRTY_TARGETS; }
}
static void tex_delete(int i)
{
    tex *t = &texs[i];
    r10_view *v[4] = { &t->srv[0], &t->srv[1], t->kind == 1 ? &t->rtv : NULL, t->kind == 2 ? &t->dsv : NULL };
    for (int k = 0; k < 4; ++k) if (v[k]) { unbind_view(v[k]); vk_view_destroy(D, v[k]); }
    vk_resource_destroy(D, &t->r);
    t->used = 0;
}
static void buffer_new(r10_resource *r, uint32_t size, uint32_t bind, uint32_t usage)
{
    memset(r, 0, sizeof *r);
    obj_new(&r->obj, R10_KIND_BUFFER);
    r->desc = (r10_resource_desc){ R10_DIM_BUFFER, size, 1, 1, 1, 1, 0, 1, 0, usage, bind, 0, 0 };
    r->subresources = 1;
    if (!vk_resource_create(D, r, NULL)) abort();
}
static void buffer_fill(r10_resource *r, uint32_t at, uint32_t n) { fill(n); vk_resource_update(D, r, 0, at, 0, 0, n, 1, 1, scratch, n, n); }
static void index_fill(uint16_t *p, uint32_t n) { for (uint32_t i = 0; i < n; ++i) p[i] = (uint16_t)rnd(100); }
static void dyn_map(r10_resource *r, int discard, uint32_t at, uint32_t n, int index)
{
    if (index) index_fill((uint16_t *)scratch, n / 2); else fill(n);
    /* as 112AA580 and r10_resource_map / r10_resource_unmap */
    const int range_known = !discard && chance(90), wanted = chance(85);
    r10_resource_shadow(D, r);
    if (range_known) void_bs2_lock_range(r->obj.com.guest, at, n);
    r->map_type = discard ? D3D10_MAP_WRITE_DISCARD : D3D10_MAP_WRITE_NO_OVERWRITE;
    r10_claims_map(r, r->map_type);
    if (discard) { ++r->discards; ++r->version; }
    r->mapped = 1;
    const uint32_t ticket = late_ticket + 1u, i = ticket % R10_CLAIMS;
    if (late_job[i].open) late_wait(late_job[i].ticket);
    uint8_t *ring = NULL;
    if (late && wanted && r10_shadow_claim(r->shadow + at, n, ticket, late_wait, &ring)) {
        late_ticket = ticket; ++late_claims; late_ring += ring != NULL;
        free(late_job[i].data);
        late_job[i].va = r->shadow + at; late_job[i].bytes = n; late_job[i].ticket = ticket; late_job[i].ring = ring; late_job[i].open = 1;
        late_job[i].data = (uint8_t *)malloc(n);
        memcpy(late_job[i].data, scratch, n);
        memset(GPTR(r->shadow + at), 0xDB, n);
        if (ring) memset(ring, 0xDB, n);
    } else memcpy(GPTR(r->shadow + at), scratch, n);
    r->mapped = 0;
    r10_claims_unmap(r);
    ++r->write_serial;
    if (r->discards) return;
    ++r->version;
    vk_resource_update(D, r, 0, 0, 0, 0, r->desc.width, 1, 1, GPTR(r->shadow), r->desc.width, r->desc.width);
}
/* The engine's shared vertex buffers: never discarded, a mesh gets the next free part, two of them take turns by frame. */
enum { CHUNK = 1 << 18, MESHES = 40 };
static r10_resource chunk[2];
static struct { uint32_t at, bytes; } mesh[MESHES];
static uint32_t meshes, chunk_used, chunk_now, chunk_read;      /* chunk_read: the end of what the draws of this scene have read */
/* Bytes that a draw may have read are written again. NO_OVERWRITE forbids that, and stream_buffer notices it only when the very next
 * draw reads the same part; so the copy in the ring is dropped here, in every mode. FRESH=1 drops it before every draw: the truth. */
static void forget_copy(r10_resource *r) { buf(r)->slice_frame = upload_epoch - 1; }
static void mesh_fill(void)
{
    const uint32_t n = chance(80) ? 3584 + 32 * rnd(120) : 32 * (1 + rnd(100));
    if (meshes == MESHES || chunk_used + n > CHUNK) return;
    dyn_map(&chunk[chunk_now], 0, chunk_used, n, 0);
    if (chunk_used < chunk_read) forget_copy(&chunk[chunk_now]);
    mesh[meshes].at = chunk_used; mesh[meshes++].bytes = n;
    chunk_used = (chunk_used + n + 127) & ~127u;
}
static void scene_begin(void)
{
    chunk_now ^= 1; chunk_used = meshes = chunk_read = 0;
    for (uint32_t k = rnd(24); k--; ) mesh_fill();
}
static void sampler_new(int i)
{
    obj_new(&samplers[i].obj, R10_KIND_SAMPLER);
    samplers[i].d.sampler = (r10_sampler_desc){ rnd(2) ? 0x15 : 0x55, 1 + rnd(3), 1 + rnd(3), 1, (float)rnd(3), 1 + rnd(8), 1, { 0, 0, 0, 0 }, 0, 1000 };
    if (!vk_sampler_create(D, &samplers[i])) abort();
    sampler_used[i] = 1;
}
static void sampler_delete(int i)
{
    for (int s = 0; s < 2; ++s) for (int k = 0; k < 8; ++k) if (stages[s]->sampler[k] == &samplers[i]) set_smp(s, k, NULL);
    vk_sampler_destroy(D, &samplers[i]);
    sampler_used[i] = 0;
}
#define PLAIN 36   /* shaders from here on have no bindings */
static void shader_new(int i)
{
    static uint64_t hashes;
    int vs = !(i & 1);
    r10_lib_shader *l = &libs[i];
    memset(l, 0, sizeof *l);
    cb0_registers[i] = 0;                               /* the real library never changes */
    r10_lib_binding *b = lib_bindings[i];
    uint32_t n = 0, base = vs ? 160 : 0;
    l->hash = 0x1000 + ++hashes; l->type = (uint8_t)vs; l->input_mask = vs ? 3 : 0;
    if (i >= PLAIN) { }   /* the untextured shapes of the user interface: no bindings at all */
    else for (uint32_t c = 0; c < 4; ++c) if (chance(c ? 45 : 90)) b[n++] = (r10_lib_binding){ VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, base + c, 0x7FFFFFFF };
    if (i < PLAIN && chance(15)) { b[n++] = (r10_lib_binding){ VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, base + 14, 0x7FFFFFFF }; l->icb = 64 * rnd(8); l->icb_size = 64; }
    if (i < PLAIN) for (uint32_t c = 0; c < (vs ? 1u : 6u); ++c) if (chance(vs ? 20 : 60)) {
        b[n++] = (r10_lib_binding){ VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, base + 32 + c, chance(4) ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_2D };
        b[n++] = (r10_lib_binding){ VK_DESCRIPTOR_TYPE_SAMPLER, base + 16 + c, 0x7FFFFFFF };
    }
    l->binding_count = n; l->bindings = (uint32_t)((const uint8_t *)b - (const uint8_t *)lib_bindings) + 1024;
    memcpy(lib_memory + l->bindings, b, n * sizeof *b);
    r10_shader *s = &shaders[i].s;
    memset(s, 0, sizeof *s);
    obj_new(&s->obj, vs ? R10_KIND_VS : R10_KIND_PS);
    s->type = vs; s->lib = l; s->hash = l->hash;
    if (!vk_shader_create(D, s)) abort();
    shaders[i].used = 1;
}
static void shader_set(int i)
{
    r10_shader **at = i & 1 ? &D->st.ps.shader : &D->st.vs.shader;
    if (*at != &shaders[i].s) { *at = &shaders[i].s; D->st.dirty |= R10_DIRTY_SHADERS; }
}
static void material_new(material *m)
{
    m->vs = 2 * rnd(20); m->ps = 2 * rnd(20) + 1;
    for (int i = 0; i < 8; ++i) { m->srv[i] = chance(20) ? rnd(TARGETS + DEPTHS) : TARGETS + DEPTHS + rnd(TEXTURES - TARGETS - DEPTHS); m->srv_view[i] = rnd(2); m->smp[i] = rnd(12); }
}
static void material_set(const material *m)
{
    shader_set(m->vs); shader_set(m->ps);
    for (int i = 0; i < 6; ++i) { set_srv(0, i, texs[m->srv[i]].used ? &texs[m->srv[i]].srv[m->srv_view[i]] : NULL); set_smp(0, i, sampler_used[m->smp[i]] ? &samplers[m->smp[i]] : NULL); }
    set_srv(1, 0, texs[m->srv[6]].used ? &texs[m->srv[6]].srv[m->srv_view[6]] : NULL); set_smp(1, 0, sampler_used[m->smp[6]] ? &samplers[m->smp[6]] : NULL);
}
static void targets_set(void)
{
    r10_state *st = &D->st;
    st->rtv_count = chance(80) ? 1 : 2;
    for (uint32_t i = 0; i < 2; ++i) st->rtv[i] = i < st->rtv_count ? &texs[(rnd(TARGETS / 2) * 2 + i) % TARGETS].rtv : NULL;
    st->dsv = chance(70) ? &texs[TARGETS + rnd(DEPTHS)].dsv : NULL;
    if (st->rtv_count == 2 && st->rtv[0] == st->rtv[1]) st->rtv_count = 1, st->rtv[1] = NULL;
    st->dirty |= R10_DIRTY_TARGETS;
    if (!chance(15)) for (int s = 0; s < 2; ++s) for (int i = 0; i < 6; ++i) {   /* the hazard rule, mostly */
        r10_view *v = stages[s]->srv[i];
        for (uint32_t k = 0; v && k <= st->rtv_count; ++k) { r10_view *t = k < st->rtv_count ? st->rtv[k] : st->dsv; if (t && t->res == v->res) { set_srv(s, i, NULL); break; } }
    }
    st->viewports = 1;
    st->viewport[0] = (r10_viewport){ 0, 0, 64, 64, 0, 1 };
    st->dirty |= R10_DIRTY_VIEWPORT;
}
#define SET_STATE(field, value, bit) do { if (D->st.field != (value)) { D->st.field = (value); D->st.dirty |= bit; } } while (0)
static void vb_set(uint32_t slot, r10_resource *r, uint32_t stride, uint32_t offset)
{ if (D->st.vb[slot].buf != r || D->st.vb[slot].stride != stride || D->st.vb[slot].offset != offset) { D->st.vb[slot].buf = r; D->st.vb[slot].stride = stride; D->st.vb[slot].offset = offset; D->st.dirty |= R10_DIRTY_VB; } }
static void draw(void)
{
    r10_draw *dr = &draw_;
    r10_state *st = &D->st;
    if (chance(60)) {
        static const uint32_t strides[3] = { 16, 24, 32 };
        int dynamic = chance(25);
        if (meshes && chance(40)) vb_set(0, &chunk[chunk_now], 32, mesh[rnd(meshes)].at + 32 * rnd(4));
        else vb_set(0, dynamic ? &dyn_vb[rnd(3)] : &vbs[rnd(10)], strides[chance(80) ? 0 : rnd(3)], 32 * rnd(4));
        vb_set(1, &vbs[rnd(10)], 16, 0);
        st->ib = chance(20) ? &dyn_ib : &ibs[rnd(4)]; st->ib_format = 57; st->ib_offset = 2 * rnd(8); st->dirty |= R10_DIRTY_IB;
    }
    *dr = (r10_draw){ chance(85), 3 * (1 + rnd(12)), 1, rnd(40), 0, 0, 0, 0, 0, 0 };
    if (fresh) { for (int k = 0; k < 2; ++k) forget_copy(&chunk[k]); for (int k = 0; k < 3; ++k) forget_copy(&dyn_vb[k]); forget_copy(&dyn_ib); }
    if (st->vb[0].buf == &chunk[chunk_now] && st->vb[0].offset + 32 * 128 > chunk_read) chunk_read = st->vb[0].offset + 32 * 128;
    if (dr->indexed) {
        dr->base_vertex = (int32_t)rnd(3) * 4;
        dr->vertex_lo = (uint32_t)dr->base_vertex; dr->vertex_hi = (uint32_t)dr->base_vertex + 100; dr->index_hi = 99;
    } else { dr->vertex_lo = dr->first; dr->vertex_hi = dr->first + dr->count; }
    ++D->stats.draws;
    D->soft_sprite = chance(3);
    r10_ahead_step(D->frame, dr->first * 31u ^ dr->count ^ (uint32_t)((uintptr_t)D->st.vs.shader >> 4) ^ (uint32_t)((uintptr_t)D->st.ps.shader >> 2));
    vk_draw(D, dr);
    r10_ahead_drawn();
}
/* A draw, then other textures and a program that reads none, then the first program again: what the draw in the
 * middle saw as changed must still be new for the last one. */
static void draw_around_plain(void)
{
    r10_shader *vs = D->st.vs.shader, *ps = D->st.ps.shader;
    draw();
    for (uint32_t i = 0; i < 6; ++i) if (chance(60)) {
        tex *t = &texs[TARGETS + DEPTHS + rnd(TEXTURES - TARGETS - DEPTHS)];
        if (t->used) set_srv(0, i, &t->srv[rnd(2)]);
        if (chance(30) && sampler_used[i]) set_smp(0, i, &samplers[i]);
    }
    if (chance(30)) set_srv(1, 0, NULL);
    shader_set(PLAIN + 2 * rnd(2)); shader_set(PLAIN + 1 + 2 * rnd(2));
    draw();
    D->st.vs.shader = vs; D->st.ps.shader = ps; D->st.dirty |= R10_DIRTY_SHADERS;
    draw();
}
static void end_frame(void)
{
    pending_flush_resource(NULL);
    end_pass();
    submit(VK_NULL_HANDLE, VK_NULL_HANDLE);
    begin_frame_commands();
    D->st.dirty = R10_DIRTY_ALL;
    next_frame();
    D->st.dirty = R10_DIRTY_ALL;
    ++D->frame;
}
static void frame(int churn)
{
    uint32_t draws = 20 + rnd(80);
    targets_set();
    scene_begin();
    for (uint32_t i = 0; i < draws; ++i) {
        if (chance(45)) material_set(&materials[chance(90) ? rnd(24) : rnd(3)]);
        if (chance(8)) targets_set();
        if (chance(6)) { r10_view *v = chance(60) ? &texs[rnd(TARGETS)].rtv : &texs[TARGETS + rnd(DEPTHS)].dsv; float c[4] = { 1, (float)rnd(4), 0, 0 };
            if (v->obj.kind == R10_KIND_RTV) vk_clear_rtv(D, v, c); else vk_clear_dsv(D, v, 1 + rnd(3), 1.0f, 0); }
        if (chance(6)) {                                                         /* a copy between dynamic buffers, both possibly unsettled */
            const int a = rnd(3), b = (a + 1 + rnd(2)) % 3;
            const uint32_t at = 4 * rnd(1024), n = 4 + 4 * rnd(1000), box[6] = { at, 0, 0, at + n, 1, 1 };
            vk_copy(D, &dyn_vb[a], 0, 4 * rnd(1024), 0, 0, &dyn_vb[b], 0, box);
        }
        if (chance(4)) { int a = rnd(TARGETS / 2) * 2, b = rnd(TARGETS / 2) * 2; if (a != b && texs[a].r.desc.width == texs[b].r.desc.width) vk_copy(D, &texs[a].r, 0, 0, 0, 0, &texs[b].r, 0, NULL); }
        if (chance(3)) tex_upload(&texs[TARGETS + DEPTHS + rnd(TEXTURES - TARGETS - DEPTHS)]);
        if (chance(2)) { tex *t = &texs[TARGETS + DEPTHS + rnd(TEXTURES - TARGETS - DEPTHS)]; vk_generate_mips(D, &t->srv[0]); }
        if (chance(1)) { submit_partial(); }
        if (chance(1) && frames[frame_index].ring) ring_prepare(frames[frame_index].ring->size);         /* no room: the ring starts again within the scene */
        if (chance(2)) srgb_on = !srgb_on;
        if (chance(churn)) { int k = rnd(TEXTURES); if (k >= TARGETS + DEPTHS || chance(20)) { tex_delete(k); tex_new(k); if (k < TARGETS + DEPTHS) targets_set(); } }
        if (chance(churn)) { tex *t = &texs[TARGETS + DEPTHS + rnd(TEXTURES - TARGETS - DEPTHS)]; vk_resource_store(D, &t->r); for (uint32_t m = 0; m < t->r.desc.mips; ++m) tex_upload(t); }
        if (chance(churn)) { int k = rnd(12); if (sampler_used[k]) sampler_delete(k); else sampler_new(k); }
        if (chance(churn)) { int k = rnd(40); D->st.vs.shader = &shaders[0].s; D->st.ps.shader = &shaders[1].s; D->st.dirty |= R10_DIRTY_SHADERS; if (k > 1) { vk_shader_destroy(D, &shaders[k].s); shader_new(k); } }
        if (chance(churn)) material_new(&materials[rnd(24)]);
        for (int k = 0; k < 3; ++k) if (chance(50)) {
            r10_resource *cb = &cbs[rnd(16)];
            if (chance(15)) { const vk_buffer *b = buf(cb); memcpy(scratch, b->data, cb->desc.width); vk_resource_update(D, cb, 0, 0, 0, 0, cb->desc.width, 1, 1, scratch, 0, 0); }
            else buffer_fill(cb, 0, chance(70) ? cb->desc.width : 16);
        }
        if (chance(30)) set_cb(rnd(2), rnd(4), chance(95) ? &cbs[rnd(16)] : NULL);
        if (chance(10)) dyn_map(&dyn_vb[rnd(3)], 1, 0, 8192, 0);
        if (chance(12)) mesh_fill();                                             /* particles are filled right before their draw */
        if (meshes && chance(4)) { const uint32_t k = rnd(meshes); dyn_map(&chunk[chunk_now], 0, mesh[k].at, mesh[k].bytes, 0); forget_copy(&chunk[chunk_now]); }     /* a part written again */
        if (meshes && chance(1)) { const uint32_t k = rnd(meshes); fill(64); r10_shadow_settle(&chunk[chunk_now]); vk_resource_update(D, &chunk[chunk_now], 0, mesh[k].at, 0, 0, 64, 1, 1, scratch, 64, 64); ++chunk[chunk_now].version; forget_copy(&chunk[chunk_now]); }
        if (chance(5)) { dyn_map(&dyn_ib, chance(50), 0, 512, 1); forget_copy(&dyn_ib); }
        if (chance(3)) buffer_fill(&vbs[rnd(10)], 0, 4096);
        if (chance(20)) SET_STATE(blend, chance(20) ? NULL : &blends[rnd(6)], R10_DIRTY_BLEND);
        if (chance(20)) SET_STATE(depth, chance(20) ? NULL : &depths[rnd(6)], R10_DIRTY_DEPTH);
        if (chance(10)) SET_STATE(raster, chance(20) ? NULL : &rasters[rnd(4)], R10_DIRTY_RASTER);
        if (chance(5)) SET_STATE(topology, chance(80) ? 4 : 5, R10_DIRTY_TOPOLOGY);
        if (chance(5)) SET_STATE(layout, &layouts[rnd(4)], R10_DIRTY_LAYOUT);
        if (chance(5)) SET_STATE(sample_mask, chance(80) ? 0xFFFFFFFFu : 1, R10_DIRTY_BLEND);
        if (chance(5)) SET_STATE(stencil_ref, rnd(3), R10_DIRTY_STENCIL_REF);
        if (chance(5)) { D->st.blend_factor[0] = (float)rnd(3); D->st.dirty |= R10_DIRTY_BLEND_FACTOR; }
        if (chance(10)) draw_around_plain();
        draw();
    }
    if (chance(50)) { r10_claims_end(); for (uint32_t k = 0; k < 6; ++k) draw(); }        /* draws behind the scene in the same frame */
    end_frame();
    r10_claims_end();
}
int main(int argc, char **argv)
{
    uint32_t seed = argc > 1 ? (uint32_t)atoi(argv[1]) : 1, frames_ = argc > 2 ? (uint32_t)atoi(argv[2]) : 200;
    int churn = argc > 3 ? atoi(argv[3]) : 1;
    verbose = getenv("VERBOSE") != NULL;
    late = getenv("LATE") != NULL; fresh = getenv("FRESH") != NULL;
    if (getenv("DRAWLOG")) draw_log = fopen(getenv("DRAWLOG"), "w");
    rng = seed * 0x9E3779B97F4A7C15ull | 1;
    if (mmap((void *)VOID_GUEST_BASE, 64u << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED) return 2;
#define NONE(name) name = (PFN_##name)no_##name;
    VK_INSTANCE_FUNCS(NONE) VK_DEVICE_FUNCS(NONE)
#define USE(x) vk##x = m_##x;
    USE(AllocateMemory) USE(FreeMemory) USE(MapMemory) USE(UnmapMemory) USE(InvalidateMappedMemoryRanges) USE(CreateBuffer) USE(BindBufferMemory) USE(GetBufferMemoryRequirements)
    USE(CreateImage) USE(BindImageMemory) USE(GetImageMemoryRequirements) USE(CreateImageView) USE(CreateSampler) USE(CreateShaderModule) USE(CreateGraphicsPipelines)
    USE(CreateDescriptorSetLayout) USE(CreatePipelineLayout) USE(CreateDescriptorPool) USE(ResetDescriptorPool) USE(AllocateDescriptorSets) USE(UpdateDescriptorSets)
    USE(CreateFramebuffer) USE(CreateRenderPass) USE(CreateCommandPool) USE(ResetCommandPool) USE(AllocateCommandBuffers) USE(BeginCommandBuffer) USE(EndCommandBuffer)
    USE(CmdBindPipeline) USE(CmdSetViewport) USE(CmdSetScissor) USE(CmdSetBlendConstants) USE(CmdSetStencilReference) USE(CmdBindDescriptorSets) USE(CmdBindIndexBuffer)
    USE(CmdBindVertexBuffers) USE(CmdDraw) USE(CmdDrawIndexed) USE(CmdCopyImage) USE(CmdBlitImage) USE(CmdCopyBufferToImage) USE(CmdFillBuffer) USE(CmdClearColorImage) USE(CmdClearAttachments)
    USE(CmdPipelineBarrier) USE(CmdBeginRenderPass) USE(CmdEndRenderPass) USE(QueueSubmit) USE(WaitForFences) USE(GetFenceStatus) USE(ResetFences) USE(CreateFence)
    USE(CreateSemaphore) USE(QueueWaitIdle) USE(DeviceWaitIdle) USE(CreatePipelineCache) USE(DestroyBuffer) USE(DestroyImage) USE(DestroyImageView) USE(DestroySampler)
    USE(DestroyFramebuffer) USE(DestroyPipeline) USE(DestroyShaderModule) USE(DestroyDescriptorSetLayout) USE(DestroyPipelineLayout) USE(GetPhysicalDeviceFormatProperties)
    device = (VkDevice)(uintptr_t)8; queue = (VkQueue)(uintptr_t)8;
    gpu_props.limits.minUniformBufferOffsetAlignment = 64; gpu_props.limits.maxUniformBufferRange = 65536; gpu_props.limits.maxDescriptorSetUniformBuffersDynamic = 4;
    gpu_props.limits.nonCoherentAtomSize = 64; gpu_props.limits.maxSamplerAnisotropy = 16; gpu_features.samplerAnisotropy = 1; gpu_features.shaderClipDistance = 1;
    mem_props.memoryTypeCount = 1; mem_props.memoryTypes[0].propertyFlags = 15; mem_props.memoryHeapCount = 1; mem_props.memoryHeaps[0].size = 1ull << 34;
    bc_ok = d24s8_ok = native_r32f = 1;
    draw_cache = r10_env_int("BIOSHOCK_R10_DRAW_CACHE", 1, 0, 2);
    vkd_install(r10_env_int("BIOSHOCK_R10_VK_WORKER", 1, 0, 1024));
    r10_dev = D; D->stream_fix = 1; D->be = &r10_vulkan_backend;
    for (int i = 0; i < FRAMES; ++i) frames[i].pool = (VkCommandPool)mnew(K_CPOOL);
    begin_frame_commands();
    if (!create_dummies()) return 3;
    for (uint32_t i = 0; i < 1024; ++i) lib_blob[i] = (uint8_t)(i * 7);
    r10_lib = lib_memory; memcpy(lib_memory, lib_blob, 1024);
    ((r10_lib_header *)lib_memory)->shaders = (uint32_t)((uint8_t *)libs - lib_memory);
    stages[0] = &D->st.ps; stages[1] = &D->st.vs;
    for (int i = 0; i < TEXTURES; ++i) tex_new(i);
    for (int i = 0; i < 12; ++i) sampler_new(i);
    for (int i = 0; i < 16; ++i) { buffer_new(&cbs[i], 64u << (i % 5), D3D10_BIND_CONSTANT_BUFFER, D3D10_USAGE_DEFAULT); buffer_fill(&cbs[i], 0, cbs[i].desc.width); }
    for (int i = 0; i < 10; ++i) { buffer_new(&vbs[i], 4096, D3D10_BIND_VERTEX_BUFFER, D3D10_USAGE_DEFAULT); buffer_fill(&vbs[i], 0, 4096); }
    for (int i = 0; i < 4; ++i) { buffer_new(&ibs[i], 512, D3D10_BIND_INDEX_BUFFER, D3D10_USAGE_DEFAULT); index_fill((uint16_t *)scratch, 256); vk_resource_update(D, &ibs[i], 0, 0, 0, 0, 512, 1, 1, scratch, 0, 0); }
    uint32_t dynamic_size = argc > 4 ? (uint32_t)atoi(argv[4]) : 65536;
    for (int i = 0; i < 3; ++i) { buffer_new(&dyn_vb[i], dynamic_size, D3D10_BIND_VERTEX_BUFFER, D3D10_USAGE_DYNAMIC); dyn_map(&dyn_vb[i], 1, 0, 8192, 0); }
    for (int i = 0; i < 2; ++i) { buffer_new(&chunk[i], CHUNK, D3D10_BIND_VERTEX_BUFFER, D3D10_USAGE_DYNAMIC); chunk[i].obj.com.guest = 0x7000u + 16u * (uint32_t)i; }
    buffer_new(&dyn_ib, 512, D3D10_BIND_INDEX_BUFFER, D3D10_USAGE_DYNAMIC); dyn_map(&dyn_ib, 1, 0, 512, 1);
    for (int i = 0; i < 40; ++i) shader_new(i);
    for (int i = 0; i < 6; ++i) { obj_new(&blends[i].obj, R10_KIND_BLEND); blends[i].d.blend = default_blend; blends[i].d.blend.enable[0] = i & 1; blends[i].d.blend.src = 1 + (uint32_t)i; blends[i].d.blend.mask[0] = i == 5 ? 0 : 15; }
    for (int i = 0; i < 6; ++i) { obj_new(&depths[i].obj, R10_KIND_DEPTH); depths[i].d.depth = default_depth; depths[i].d.depth.depth_func = 1 + (uint32_t)i; depths[i].d.depth.depth_write_mask = i & 1; }
    for (int i = 0; i < 4; ++i) { obj_new(&rasters[i].obj, R10_KIND_RASTER); rasters[i].d.raster = default_raster; rasters[i].d.raster.cull = 1 + (uint32_t)i % 3; rasters[i].d.raster.scissor = i == 3; }
    for (int i = 0; i < 4; ++i) {
        obj_new(&layouts[i].obj, R10_KIND_LAYOUT);
        layouts[i].count = 2; layouts[i].slot_mask = i & 1 ? 3 : 1;
        layouts[i].el[0] = (r10_element){ 0, 28, 0, 0, 0, 0 }; layouts[i].el[1] = (r10_element){ 1, 28, i & 1, i & 1 ? (uint32_t)i : 8, 0, 0 };
    }
    for (int i = 0; i < 24; ++i) material_new(&materials[i]);
    D->st.layout = &layouts[0]; D->st.topology = 4; D->st.sample_mask = 0xFFFFFFFFu; D->st.dirty = R10_DIRTY_ALL;
    material_set(&materials[0]);
    for (uint32_t i = 0; i < frames_; ++i) {
        frame(churn);
        if (i % 16 == 15 || i + 1 == frames_) {
            vkDeviceWaitIdle(device);
            printf("frame %u draws %u picture %016llx calls %016llx\n", i, exec_draws, (unsigned long long)draw_trace, (unsigned long long)frame_trace);
        }
    }
    /* A driver without memory: the pool list must not fill up, and sets come again when there is memory again. */
    VkDescriptorSetLayout some = VK_NULL_HANDLE;
    VkDescriptorSetLayoutBinding one = { 0, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo sl = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 1, &one };
    vkCreateDescriptorSetLayout(device, &sl, NULL, &some);
    uint32_t before = set_groups[set_gen % SET_GROUPS].count;
    no_set_memory = 1;
    for (int i = 0; i < 200; ++i) if (set_allocate(some)) bad("a set without memory", 0, 0);
    no_set_memory = 0;
    if (set_groups[set_gen % SET_GROUPS].count > before + 1 || !set_allocate(some)) bad("descriptor pools used up", before, set_groups[set_gen % SET_GROUPS].count);
    fprintf(stderr, "mode %d: %u draws, sets allocated %llu, updates %llu, binds %llu; %llu differences; %u mock errors\n", draw_cache, exec_draws, (unsigned long long)sets_allocated,
            (unsigned long long)sets_updated, (unsigned long long)sets_bound, (unsigned long long)set_stats.differ, mock_errors);
    fprintf(stderr, "command buffers reset open: %u\n", reset_open);
    if (heap_bits(1) ? reset_open : !reset_open) bad("command buffers reset open", reset_open, 0);
    fprintf(stderr, "constants: %llu of %llu KB copied, %u programs with a known part\n", (unsigned long long)constants_copied >> 10, (unsigned long long)constants_whole >> 10, cb0_known);
    fprintf(stderr, "late: %llu claims, %llu of them in the ring, %llu waited for\n", (unsigned long long)late_claims, (unsigned long long)late_ring, (unsigned long long)late_waits);
    return mock_errors != 0 || set_stats.differ != 0;
}
