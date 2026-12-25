/* The Vulkan calls of the render thread on a worker thread (included by r10_vulkan.c after its function table).
 *
 * All guest threads share one lock (the machine), so the time the driver spends in vkCmd*, vkUpdateDescriptorSets
 * and vkQueueSubmit is time in which no guest thread runs.  Here those calls are recorded into a ring with deep
 * copies of their arrays, and one native thread outside the machine makes them, in the same order.
 *
 * - One producer: whoever holds the machine.  One consumer: vkd_main.
 * - The producer publishes in batches (vkd_kick): the worker sleeps between batches, it does not spin.
 * - Positions are byte counts that only grow.  vkd_wait(position) returns when everything before it was executed.
 * - A call that needs an external synchronisation with recorded ones (command pools, idle waits) waits first.
 * - vkQueueSubmit runs on the worker and vkQueuePresentKHR on the present thread: vkd_queue_lock is the queue's.
 * - A structure with a pNext chain, or a record too large for the ring, is executed directly after a wait.
 *
 * BIOSHOCK_R10_VK_WORKER: 0 = off (the calls go straight to the driver), 1 = on, more = on, batch size in KiB. */
#include <errno.h>
#include <linux/futex.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <time.h>

#define VKD_FUNCS(X) \
    X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkUpdateDescriptorSets) X(vkQueueSubmit) X(vkQueueWaitIdle) \
    X(vkDeviceWaitIdle) X(vkWaitForFences) X(vkGetFenceStatus) X(vkResetFences) X(vkAllocateCommandBuffers) \
    X(vkResetCommandPool) X(vkDestroyCommandPool) X(vkDestroyDevice) \
    X(vkCmdBindPipeline) X(vkCmdSetViewport) X(vkCmdSetScissor) X(vkCmdSetBlendConstants) X(vkCmdSetStencilReference) \
    X(vkCmdBindDescriptorSets) X(vkCmdBindIndexBuffer) X(vkCmdBindVertexBuffers) X(vkCmdDraw) X(vkCmdDrawIndexed) \
    X(vkCmdCopyBuffer) X(vkCmdCopyImage) X(vkCmdBlitImage) X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) \
    X(vkCmdFillBuffer) X(vkCmdClearColorImage) X(vkCmdClearDepthStencilImage) X(vkCmdClearAttachments) \
    X(vkCmdResolveImage) X(vkCmdPipelineBarrier) X(vkCmdBeginQuery) X(vkCmdEndQuery) X(vkCmdResetQueryPool) \
    X(vkCmdPushConstants) X(vkCmdWriteTimestamp) X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass)
#define VKD_REAL(name) PFN_##name name;
static struct { VKD_FUNCS(VKD_REAL) } vkr;   /* the driver's own entry points */
#undef VKD_REAL

#define VKD_SIZE (4u << 20)
#define VKD_MASK ((uint64_t)VKD_SIZE - 1)
#define VKD_LARGEST (VKD_SIZE / 4)

enum { VKD_WRAP, VKD_BEGIN, VKD_END, VKD_UPDATE_SETS, VKD_SUBMIT, VKD_PIPELINE, VKD_VIEWPORT, VKD_SCISSOR, VKD_BLEND, VKD_STENCIL,
       VKD_SETS, VKD_INDEX, VKD_VERTEX, VKD_DRAW, VKD_DRAW_INDEXED, VKD_COPY_BUFFER, VKD_COPY_IMAGE, VKD_BLIT, VKD_COPY_B2I, VKD_COPY_I2B,
       VKD_FILL, VKD_CLEAR_COLOR, VKD_CLEAR_DEPTH, VKD_CLEAR_ATTACHMENTS, VKD_RESOLVE, VKD_BARRIER, VKD_BEGIN_QUERY, VKD_END_QUERY,
       VKD_RESET_QUERIES, VKD_PUSH, VKD_TIMESTAMP, VKD_BEGIN_PASS, VKD_END_PASS, VKD_RESET_POOL };

/* A record: this header, the structure of the operation, its arrays (8-byte aligned each). */
typedef struct vkd_head { uint32_t op, size; VkCommandBuffer cb; } vkd_head;

static struct {
    /* producer */
    uint8_t *ring;
    uint64_t head, batch, seen_tail;
    uint32_t submit_next, on, started;
    struct { VkFence fence; uint64_t position; } submits[64];
    uint64_t waits, wait_ns, full, direct;
    /* producer -> worker */
    uint64_t kicked __attribute__((aligned(128)));
    uint32_t go, sleeping;
    /* worker */
    uint64_t tail __attribute__((aligned(128)));
    uint64_t commands, busy_ns, wakes;
    /* waiters */
    uint32_t waiting __attribute__((aligned(128)));
    pthread_mutex_t lock;
    pthread_cond_t cond;
} vkd = { .lock = PTHREAD_MUTEX_INITIALIZER, .cond = PTHREAD_COND_INITIALIZER };
static pthread_mutex_t vkd_queue_lock = PTHREAD_MUTEX_INITIALIZER;

#define VKD_ALIGN(n) (((size_t)(n) + 7) & ~(size_t)7)

/* Everything recorded so far may be executed. */
static void vkd_kick(void)
{
    if (vkd.kicked == vkd.head) return;
    __atomic_store_n(&vkd.kicked, vkd.head, __ATOMIC_RELEASE);
    __atomic_store_n(&vkd.go, (uint32_t)(vkd.head >> 3), __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&vkd.sleeping, __ATOMIC_SEQ_CST)) syscall(SYS_futex, &vkd.go, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
}

static uint64_t vkd_position(void) { return vkd.head; }

/* Until the worker has executed everything before `position` (any thread, for positions already kicked;
 * the producer for all). */
static void vkd_wait(uint64_t position)
{
    if (!vkd.on || __atomic_load_n(&vkd.tail, __ATOMIC_ACQUIRE) >= position) return;
    if (position > __atomic_load_n(&vkd.kicked, __ATOMIC_ACQUIRE)) vkd_kick();
    uint64_t start = r10_now_ns();
    pthread_mutex_lock(&vkd.lock);
    __atomic_add_fetch(&vkd.waiting, 1, __ATOMIC_SEQ_CST);
    while (__atomic_load_n(&vkd.tail, __ATOMIC_ACQUIRE) < position) {
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_nsec += 1000000;   /* a wake-up missed between the test and the wait costs at most this */
        if (until.tv_nsec >= 1000000000) { until.tv_nsec -= 1000000000; ++until.tv_sec; }
        pthread_cond_timedwait(&vkd.cond, &vkd.lock, &until);
    }
    __atomic_sub_fetch(&vkd.waiting, 1, __ATOMIC_SEQ_CST);
    pthread_mutex_unlock(&vkd.lock);
    __atomic_add_fetch(&vkd.waits, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&vkd.wait_ns, r10_now_ns() - start, __ATOMIC_RELAXED);
}

static void vkd_drain(void) { vkd_wait(vkd.head); }

/* Room for a record of `bytes` (header included, aligned) at the head; the caller fills it and commits. */
static __attribute__((noinline)) void vkd_room(uint64_t end)
{
    vkd.seen_tail = __atomic_load_n(&vkd.tail, __ATOMIC_ACQUIRE);
    if (end - vkd.seen_tail <= VKD_SIZE) return;
    ++vkd.full;
    vkd_wait(end - VKD_SIZE);
    vkd.seen_tail = __atomic_load_n(&vkd.tail, __ATOMIC_ACQUIRE);
}

static inline vkd_head *vkd_record(uint32_t op, VkCommandBuffer cb, size_t bytes)
{
    uint32_t offset = (uint32_t)(vkd.head & VKD_MASK);
    if (__builtin_expect(offset + bytes > VKD_SIZE, 0)) {
        uint32_t pad = VKD_SIZE - offset;
        if (vkd.head + pad - vkd.seen_tail > VKD_SIZE) vkd_room(vkd.head + pad);
        uint32_t *w = (uint32_t *)(vkd.ring + offset);   /* 8 bytes always fit: op and size only */
        w[0] = VKD_WRAP; w[1] = pad;
        vkd.head += pad;
        offset = 0;
    }
    if (__builtin_expect(vkd.head + bytes - vkd.seen_tail > VKD_SIZE, 0)) vkd_room(vkd.head + bytes);
    vkd_head *h = (vkd_head *)(vkd.ring + offset);
    h->op = op; h->size = (uint32_t)bytes; h->cb = cb;
    return h;
}

static inline void vkd_commit(const vkd_head *h)
{
    vkd.head += h->size;
    if (__builtin_expect(vkd.head - vkd.kicked >= vkd.batch, 0)) vkd_kick();
}

/* The next array of a record: copies `bytes` to *at and returns where. */
static inline void *vkd_put(uint8_t **at, const void *from, size_t bytes)
{
    void *to = *at;
    if (bytes) memcpy(to, from, bytes);
    *at += VKD_ALIGN(bytes);
    return to;
}

typedef struct { vkd_head h; VkCommandBufferUsageFlags flags; } vkd_begin;
typedef struct { vkd_head h; VkCommandPool pool; } vkd_pool;
typedef struct { vkd_head h; uint32_t count, pad; VkWriteDescriptorSet *writes; } vkd_update;
typedef struct { vkd_head h; VkQueue queue; VkFence fence; VkSubmitInfo info; } vkd_submit;
typedef struct { vkd_head h; VkPipelineBindPoint point; VkPipeline pipeline; } vkd_pipeline;
typedef struct { vkd_head h; uint32_t first, count; } vkd_range;                      /* + viewports or scissors */
typedef struct { vkd_head h; float c[4]; } vkd_blend;
typedef struct { vkd_head h; VkStencilFaceFlags faces; uint32_t reference; } vkd_stencil;
typedef struct { vkd_head h; VkPipelineBindPoint point; VkPipelineLayout layout; uint32_t first, count, dynamics; } vkd_sets;
typedef struct { vkd_head h; VkBuffer buffer; VkDeviceSize offset; VkIndexType type; } vkd_index;
typedef struct { vkd_head h; uint32_t a, b, c, d, e; } vkd_draw;
typedef struct { vkd_head h; uint64_t src, dst; VkImageLayout src_layout, dst_layout; uint32_t count; VkFilter filter; } vkd_copy;
typedef struct { vkd_head h; VkBuffer buffer; VkDeviceSize offset, size; uint32_t data; } vkd_fill;
typedef struct { vkd_head h; VkImage image; VkImageLayout layout; uint32_t count; union { VkClearColorValue color; VkClearDepthStencilValue depth; } v; } vkd_clear;
typedef struct { vkd_head h; uint32_t count, rects; } vkd_clear_at;
typedef struct { vkd_head h; VkPipelineStageFlags src, dst; VkDependencyFlags flags; uint32_t memory, buffer, image; } vkd_barrier;
typedef struct { vkd_head h; VkQueryPool pool; uint32_t query, extra; } vkd_query;    /* extra: flags, count or stage */
typedef struct { vkd_head h; VkPipelineLayout layout; VkShaderStageFlags stages; uint32_t offset, size; } vkd_push;
typedef struct { vkd_head h; VkRenderPassBeginInfo info; VkSubpassContents contents; } vkd_pass;

static void vkd_submit_now(VkQueue q, const VkSubmitInfo *info, VkFence fence)
{
    pthread_mutex_lock(&vkd_queue_lock);
    VkResult r = vkr.vkQueueSubmit(q, 1, info, fence);
    pthread_mutex_unlock(&vkd_queue_lock);
    if (r != VK_SUCCESS) vk_failed(r, "vkQueueSubmit");
}

/* ------------------------------------------------------------------ worker */
#define VKD_TAIL(type) ((const uint8_t *)h + VKD_ALIGN(sizeof(type)))
static void vkd_execute(const vkd_head *h)
{
    VkCommandBuffer cb = h->cb;
    switch (h->op) {
    case VKD_BEGIN: {
        VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, ((const vkd_begin *)h)->flags, NULL };
        VkResult r = vkr.vkBeginCommandBuffer(cb, &bi);
        if (r != VK_SUCCESS) vk_failed(r, "vkBeginCommandBuffer");
        break; }
    case VKD_END: {
        VkResult r = vkr.vkEndCommandBuffer(cb);
        if (r != VK_SUCCESS) vk_failed(r, "vkEndCommandBuffer");
        break; }
    case VKD_UPDATE_SETS: { const vkd_update *u = (const vkd_update *)h; vkr.vkUpdateDescriptorSets(device, u->count, u->writes, 0, NULL); break; }
    case VKD_SUBMIT: { const vkd_submit *s = (const vkd_submit *)h; vkd_submit_now(s->queue, &s->info, s->fence); break; }
    case VKD_PIPELINE: { const vkd_pipeline *p = (const vkd_pipeline *)h; vkr.vkCmdBindPipeline(cb, p->point, p->pipeline); break; }
    case VKD_VIEWPORT: { const vkd_range *v = (const vkd_range *)h; vkr.vkCmdSetViewport(cb, v->first, v->count, (const VkViewport *)VKD_TAIL(vkd_range)); break; }
    case VKD_SCISSOR: { const vkd_range *v = (const vkd_range *)h; vkr.vkCmdSetScissor(cb, v->first, v->count, (const VkRect2D *)VKD_TAIL(vkd_range)); break; }
    case VKD_BLEND: vkr.vkCmdSetBlendConstants(cb, ((const vkd_blend *)h)->c); break;
    case VKD_STENCIL: { const vkd_stencil *s = (const vkd_stencil *)h; vkr.vkCmdSetStencilReference(cb, s->faces, s->reference); break; }
    case VKD_SETS: {
        const vkd_sets *s = (const vkd_sets *)h;
        const uint8_t *sets = VKD_TAIL(vkd_sets), *dynamics = sets + VKD_ALIGN(s->count * sizeof(VkDescriptorSet));
        vkr.vkCmdBindDescriptorSets(cb, s->point, s->layout, s->first, s->count, (const VkDescriptorSet *)sets,
                                    s->dynamics, s->dynamics ? (const uint32_t *)dynamics : NULL);
        break; }
    case VKD_INDEX: { const vkd_index *i = (const vkd_index *)h; vkr.vkCmdBindIndexBuffer(cb, i->buffer, i->offset, i->type); break; }
    case VKD_VERTEX: {
        const vkd_range *v = (const vkd_range *)h;
        const uint8_t *buffers = VKD_TAIL(vkd_range), *offsets = buffers + VKD_ALIGN(v->count * sizeof(VkBuffer));
        vkr.vkCmdBindVertexBuffers(cb, v->first, v->count, (const VkBuffer *)buffers, (const VkDeviceSize *)offsets);
        break; }
    case VKD_DRAW: { const vkd_draw *d = (const vkd_draw *)h; vkr.vkCmdDraw(cb, d->a, d->b, d->c, d->d); break; }
    case VKD_DRAW_INDEXED: { const vkd_draw *d = (const vkd_draw *)h; vkr.vkCmdDrawIndexed(cb, d->a, d->b, d->c, (int32_t)d->d, d->e); break; }
    case VKD_COPY_BUFFER: {
        const vkd_copy *c = (const vkd_copy *)h;
        vkr.vkCmdCopyBuffer(cb, (VkBuffer)c->src, (VkBuffer)c->dst, c->count, (const VkBufferCopy *)VKD_TAIL(vkd_copy));
        break; }
    case VKD_COPY_IMAGE: {
        const vkd_copy *c = (const vkd_copy *)h;
        vkr.vkCmdCopyImage(cb, (VkImage)c->src, c->src_layout, (VkImage)c->dst, c->dst_layout, c->count, (const VkImageCopy *)VKD_TAIL(vkd_copy));
        break; }
    case VKD_BLIT: {
        const vkd_copy *c = (const vkd_copy *)h;
        vkr.vkCmdBlitImage(cb, (VkImage)c->src, c->src_layout, (VkImage)c->dst, c->dst_layout, c->count, (const VkImageBlit *)VKD_TAIL(vkd_copy), c->filter);
        break; }
    case VKD_COPY_B2I: {
        const vkd_copy *c = (const vkd_copy *)h;
        vkr.vkCmdCopyBufferToImage(cb, (VkBuffer)c->src, (VkImage)c->dst, c->dst_layout, c->count, (const VkBufferImageCopy *)VKD_TAIL(vkd_copy));
        break; }
    case VKD_COPY_I2B: {
        const vkd_copy *c = (const vkd_copy *)h;
        vkr.vkCmdCopyImageToBuffer(cb, (VkImage)c->src, c->src_layout, (VkBuffer)c->dst, c->count, (const VkBufferImageCopy *)VKD_TAIL(vkd_copy));
        break; }
    case VKD_RESOLVE: {
        const vkd_copy *c = (const vkd_copy *)h;
        vkr.vkCmdResolveImage(cb, (VkImage)c->src, c->src_layout, (VkImage)c->dst, c->dst_layout, c->count, (const VkImageResolve *)VKD_TAIL(vkd_copy));
        break; }
    case VKD_FILL: { const vkd_fill *f = (const vkd_fill *)h; vkr.vkCmdFillBuffer(cb, f->buffer, f->offset, f->size, f->data); break; }
    case VKD_CLEAR_COLOR: {
        const vkd_clear *c = (const vkd_clear *)h;
        vkr.vkCmdClearColorImage(cb, c->image, c->layout, &c->v.color, c->count, (const VkImageSubresourceRange *)VKD_TAIL(vkd_clear));
        break; }
    case VKD_CLEAR_DEPTH: {
        const vkd_clear *c = (const vkd_clear *)h;
        vkr.vkCmdClearDepthStencilImage(cb, c->image, c->layout, &c->v.depth, c->count, (const VkImageSubresourceRange *)VKD_TAIL(vkd_clear));
        break; }
    case VKD_CLEAR_ATTACHMENTS: {
        const vkd_clear_at *c = (const vkd_clear_at *)h;
        const uint8_t *at = VKD_TAIL(vkd_clear_at), *rects = at + VKD_ALIGN(c->count * sizeof(VkClearAttachment));
        vkr.vkCmdClearAttachments(cb, c->count, (const VkClearAttachment *)at, c->rects, (const VkClearRect *)rects);
        break; }
    case VKD_BARRIER: {
        const vkd_barrier *b = (const vkd_barrier *)h;
        const uint8_t *m = VKD_TAIL(vkd_barrier), *u = m + VKD_ALIGN(b->memory * sizeof(VkMemoryBarrier)),
                      *i = u + VKD_ALIGN(b->buffer * sizeof(VkBufferMemoryBarrier));
        vkr.vkCmdPipelineBarrier(cb, b->src, b->dst, b->flags, b->memory, (const VkMemoryBarrier *)m,
                                 b->buffer, (const VkBufferMemoryBarrier *)u, b->image, (const VkImageMemoryBarrier *)i);
        break; }
    case VKD_BEGIN_QUERY: { const vkd_query *q = (const vkd_query *)h; vkr.vkCmdBeginQuery(cb, q->pool, q->query, q->extra); break; }
    case VKD_END_QUERY: { const vkd_query *q = (const vkd_query *)h; vkr.vkCmdEndQuery(cb, q->pool, q->query); break; }
    case VKD_RESET_QUERIES: { const vkd_query *q = (const vkd_query *)h; vkr.vkCmdResetQueryPool(cb, q->pool, q->query, q->extra); break; }
    case VKD_TIMESTAMP: { const vkd_query *q = (const vkd_query *)h; vkr.vkCmdWriteTimestamp(cb, (VkPipelineStageFlagBits)q->extra, q->pool, q->query); break; }
    case VKD_PUSH: { const vkd_push *p = (const vkd_push *)h; vkr.vkCmdPushConstants(cb, p->layout, p->stages, p->offset, p->size, VKD_TAIL(vkd_push)); break; }
    case VKD_BEGIN_PASS: { const vkd_pass *p = (const vkd_pass *)h; vkr.vkCmdBeginRenderPass(cb, &p->info, p->contents); break; }
    case VKD_END_PASS: vkr.vkCmdEndRenderPass(cb); break;
    case VKD_RESET_POOL: vkr.vkResetCommandPool(device, ((const vkd_pool *)h)->pool, POOL_FLAGS); break;
    default: void_fatal("[r10] Vulkan: command worker: unknown record");
    }
}

static void vkd_wake_waiters(void)
{
    if (!__atomic_load_n(&vkd.waiting, __ATOMIC_SEQ_CST)) return;
    pthread_mutex_lock(&vkd.lock);
    pthread_cond_broadcast(&vkd.cond);
    pthread_mutex_unlock(&vkd.lock);
}

static void *vkd_main(void *arg)
{
    (void)arg;
    prctl(PR_SET_NAME, "r10-vk-cmd", 0, 0, 0);
    uint64_t tail = vkd.tail, count = 0;
    for (;;) {
        uint64_t end = __atomic_load_n(&vkd.kicked, __ATOMIC_ACQUIRE);
        if (tail == end) {
            __atomic_store_n(&vkd.sleeping, 1, __ATOMIC_SEQ_CST);
            if (__atomic_load_n(&vkd.go, __ATOMIC_SEQ_CST) == (uint32_t)(tail >> 3))
                syscall(SYS_futex, &vkd.go, FUTEX_WAIT_PRIVATE, (uint32_t)(tail >> 3), NULL, NULL, 0);
            __atomic_store_n(&vkd.sleeping, 0, __ATOMIC_SEQ_CST);
            ++vkd.wakes;
            continue;
        }
        uint64_t start = r10_now_ns();
        while (tail != end) {
            const vkd_head *h = (const vkd_head *)(vkd.ring + (tail & VKD_MASK));
            uint32_t op = h->op, size = h->size;
            if (op != VKD_WRAP) { vkd_execute(h); ++count; }
            tail += size;
            __atomic_store_n(&vkd.tail, tail, __ATOMIC_RELEASE);
            if (op == VKD_SUBMIT) vkd_wake_waiters();
        }
        vkd_wake_waiters();
        __atomic_store_n(&vkd.commands, count, __ATOMIC_RELAXED);
        __atomic_store_n(&vkd.busy_ns, vkd.busy_ns + (r10_now_ns() - start), __ATOMIC_RELAXED);
    }
    return NULL;
}

/* ------------------------------------------------------------------ recorders */
static VKAPI_ATTR VkResult VKAPI_CALL vkd_vkBeginCommandBuffer(VkCommandBuffer cb, const VkCommandBufferBeginInfo *bi)
{
    vkd_begin *r = (vkd_begin *)vkd_record(VKD_BEGIN, cb, VKD_ALIGN(sizeof *r));
    r->flags = bi->flags;   /* primary buffers without pNext only (new_cb, uploads, the depth copy) */
    vkd_commit(&r->h);
    return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL vkd_vkEndCommandBuffer(VkCommandBuffer cb)
{
    vkd_commit(vkd_record(VKD_END, cb, sizeof(vkd_head)));
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkd_vkUpdateDescriptorSets(VkDevice dev, uint32_t count, const VkWriteDescriptorSet *writes, uint32_t copies, const VkCopyDescriptorSet *copy)
{
    size_t bytes = VKD_ALIGN(sizeof(vkd_update)) + VKD_ALIGN(count * sizeof *writes);
    int direct = copies != 0;
    for (uint32_t i = 0; i < count; ++i) {
        const VkWriteDescriptorSet *w = &writes[i];
        if (w->pNext) direct = 1;
        switch (w->descriptorType) {
        case VK_DESCRIPTOR_TYPE_SAMPLER: case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER: case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
        case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:
            bytes += VKD_ALIGN(w->descriptorCount * sizeof(VkDescriptorImageInfo)); break;
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER: case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC: case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC:
            bytes += VKD_ALIGN(w->descriptorCount * sizeof(VkDescriptorBufferInfo)); break;
        default: direct = 1;
        }
    }
    if (direct || bytes > VKD_LARGEST) {
        ++vkd.direct;
        vkd_drain();
        vkr.vkUpdateDescriptorSets(dev, count, writes, copies, copy);
        return;
    }
    vkd_update *r = (vkd_update *)vkd_record(VKD_UPDATE_SETS, VK_NULL_HANDLE, bytes);
    uint8_t *at = (uint8_t *)r + VKD_ALIGN(sizeof *r);
    r->count = count;
    r->writes = (VkWriteDescriptorSet *)vkd_put(&at, writes, count * sizeof *writes);
    for (uint32_t i = 0; i < count; ++i) {
        VkWriteDescriptorSet *w = &r->writes[i];
        switch (w->descriptorType) {
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER: case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC: case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC:
            w->pBufferInfo = (const VkDescriptorBufferInfo *)vkd_put(&at, w->pBufferInfo, w->descriptorCount * sizeof(VkDescriptorBufferInfo));
            w->pImageInfo = NULL;
            break;
        default:
            w->pImageInfo = (const VkDescriptorImageInfo *)vkd_put(&at, w->pImageInfo, w->descriptorCount * sizeof(VkDescriptorImageInfo));
            w->pBufferInfo = NULL;
        }
        w->pTexelBufferView = NULL;
    }
    vkd_commit(&r->h);
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd_vkQueueSubmit(VkQueue q, uint32_t count, const VkSubmitInfo *si, VkFence fence)
{
    if (count != 1 || si->pNext) {
        ++vkd.direct;
        vkd_drain();
        pthread_mutex_lock(&vkd_queue_lock);
        VkResult r = vkr.vkQueueSubmit(q, count, si, fence);
        pthread_mutex_unlock(&vkd_queue_lock);
        return r;
    }
    size_t bytes = VKD_ALIGN(sizeof(vkd_submit)) + VKD_ALIGN(si->commandBufferCount * sizeof(VkCommandBuffer)) +
                   VKD_ALIGN(si->waitSemaphoreCount * sizeof(VkSemaphore)) + VKD_ALIGN(si->waitSemaphoreCount * sizeof(VkPipelineStageFlags)) +
                   VKD_ALIGN(si->signalSemaphoreCount * sizeof(VkSemaphore));
    vkd_submit *r = (vkd_submit *)vkd_record(VKD_SUBMIT, VK_NULL_HANDLE, bytes);
    uint8_t *at = (uint8_t *)r + VKD_ALIGN(sizeof *r);
    r->queue = q; r->fence = fence; r->info = *si;
    r->info.pCommandBuffers = (const VkCommandBuffer *)vkd_put(&at, si->pCommandBuffers, si->commandBufferCount * sizeof(VkCommandBuffer));
    r->info.pWaitSemaphores = (const VkSemaphore *)vkd_put(&at, si->pWaitSemaphores, si->waitSemaphoreCount * sizeof(VkSemaphore));
    r->info.pWaitDstStageMask = (const VkPipelineStageFlags *)vkd_put(&at, si->pWaitDstStageMask, si->waitSemaphoreCount * sizeof(VkPipelineStageFlags));
    r->info.pSignalSemaphores = (const VkSemaphore *)vkd_put(&at, si->pSignalSemaphores, si->signalSemaphoreCount * sizeof(VkSemaphore));
    vkd_commit(&r->h);
    uint32_t slot = vkd.submit_next++ % 64;
    vkd.submits[slot].fence = fence;
    vkd.submits[slot].position = vkd.head;
    vkd_kick();
    return VK_SUCCESS;
}

/* The position after the newest recorded submit that signals `fence`, 0 when it was executed. */
static uint64_t vkd_fence_position(VkFence fence)
{
    uint64_t tail = __atomic_load_n(&vkd.tail, __ATOMIC_ACQUIRE);
    for (uint32_t i = 1; i <= 64 && i <= vkd.submit_next; ++i) {
        uint32_t slot = (vkd.submit_next - i) % 64;
        if (vkd.submits[slot].position <= tail) break;
        if (vkd.submits[slot].fence == fence) return vkd.submits[slot].position;
    }
    return 0;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd_vkWaitForFences(VkDevice dev, uint32_t count, const VkFence *fences, VkBool32 all, uint64_t timeout)
{
    for (uint32_t i = 0; i < count; ++i) vkd_wait(vkd_fence_position(fences[i]));
    return vkr.vkWaitForFences(dev, count, fences, all, timeout);
}
static VKAPI_ATTR VkResult VKAPI_CALL vkd_vkGetFenceStatus(VkDevice dev, VkFence fence)
{
    return vkd_fence_position(fence) ? VK_NOT_READY : vkr.vkGetFenceStatus(dev, fence);
}
static VKAPI_ATTR VkResult VKAPI_CALL vkd_vkResetFences(VkDevice dev, uint32_t count, const VkFence *fences)
{
    for (uint32_t i = 0; i < count; ++i) vkd_wait(vkd_fence_position(fences[i]));
    return vkr.vkResetFences(dev, count, fences);
}
static VKAPI_ATTR VkResult VKAPI_CALL vkd_vkQueueWaitIdle(VkQueue q) { vkd_drain(); return vkr.vkQueueWaitIdle(q); }
static VKAPI_ATTR VkResult VKAPI_CALL vkd_vkDeviceWaitIdle(VkDevice dev) { vkd_drain(); return vkr.vkDeviceWaitIdle(dev); }
static VKAPI_ATTR VkResult VKAPI_CALL vkd_vkAllocateCommandBuffers(VkDevice dev, const VkCommandBufferAllocateInfo *ai, VkCommandBuffer *out)
{
    vkd_drain();   /* the pool belongs to the buffers being recorded; only until every slot has its buffers */
    return vkr.vkAllocateCommandBuffers(dev, ai, out);
}
static VKAPI_ATTR VkResult VKAPI_CALL vkd_vkResetCommandPool(VkDevice dev, VkCommandPool pool, VkCommandPoolResetFlags flags)
{
    return vkr.vkResetCommandPool(dev, pool, flags);   /* the callers have waited for the pool's last command */
}
/* The reset in the order of the recorded calls: the pool belongs to the worker, and the driver's clean-up of a frame's
 * command buffers was 2.3 % of the render thread. */
static void vkd_reset_pool(VkDevice dev, VkCommandPool pool)
{
    if (!vkd.on) { vkResetCommandPool(dev, pool, POOL_FLAGS); return; }
    vkd_pool *r = (vkd_pool *)vkd_record(VKD_RESET_POOL, VK_NULL_HANDLE, VKD_ALIGN(sizeof *r));
    r->pool = pool;
    vkd_commit(&r->h);
}
static VKAPI_ATTR void VKAPI_CALL vkd_vkDestroyCommandPool(VkDevice dev, VkCommandPool pool, const VkAllocationCallbacks *a) { vkd_drain(); vkr.vkDestroyCommandPool(dev, pool, a); }
static VKAPI_ATTR void VKAPI_CALL vkd_vkDestroyDevice(VkDevice dev, const VkAllocationCallbacks *a) { vkd_drain(); vkr.vkDestroyDevice(dev, a); }

static VKAPI_ATTR void VKAPI_CALL vkd_vkCmdBindPipeline(VkCommandBuffer cb, VkPipelineBindPoint point, VkPipeline pipeline)
{
    vkd_pipeline *r = (vkd_pipeline *)vkd_record(VKD_PIPELINE, cb, VKD_ALIGN(sizeof *r));
    r->point = point; r->pipeline = pipeline;
    vkd_commit(&r->h);
}
static inline void vkd_put_range(uint32_t op, VkCommandBuffer cb, uint32_t first, uint32_t count, const void *items, size_t bytes)
{
    vkd_range *r = (vkd_range *)vkd_record(op, cb, VKD_ALIGN(sizeof *r) + VKD_ALIGN(bytes));
    uint8_t *at = (uint8_t *)r + VKD_ALIGN(sizeof *r);
    r->first = first; r->count = count;
    vkd_put(&at, items, bytes);
    vkd_commit(&r->h);
}
static VKAPI_ATTR void VKAPI_CALL vkd_vkCmdSetViewport(VkCommandBuffer cb, uint32_t first, uint32_t count, const VkViewport *v)
{ vkd_put_range(VKD_VIEWPORT, cb, first, count, v, count * sizeof *v); }
static VKAPI_ATTR void VKAPI_CALL vkd_vkCmdSetScissor(VkCommandBuffer cb, uint32_t first, uint32_t count, const VkRect2D *v)
{ vkd_put_range(VKD_SCISSOR, cb, first, count, v, count * sizeof *v); }
static VKAPI_ATTR void VKAPI_CALL vkd_vkCmdSetBlendConstants(VkCommandBuffer cb, const float c[4])
{
    vkd_blend *r = (vkd_blend *)vkd_record(VKD_BLEND, cb, VKD_ALIGN(sizeof *r));
    memcpy(r->c, c, sizeof r->c);
    vkd_commit(&r->h);
}
static VKAPI_ATTR void VKAPI_CALL vkd_vkCmdSetStencilReference(VkCommandBuffer cb, VkStencilFaceFlags faces, uint32_t reference)
{
    vkd_stencil *r = (vkd_stencil *)vkd_record(VKD_STENCIL, cb, VKD_ALIGN(sizeof *r));
    r->faces = faces; r->reference = reference;
    vkd_commit(&r->h);
}
static VKAPI_ATTR void VKAPI_CALL vkd_vkCmdBindDescriptorSets(VkCommandBuffer cb, VkPipelineBindPoint point, VkPipelineLayout layout, uint32_t first, uint32_t count, const VkDescriptorSet *sets, uint32_t dynamics, const uint32_t *offsets)
{
    vkd_sets *r = (vkd_sets *)vkd_record(VKD_SETS, cb, VKD_ALIGN(sizeof *r) + VKD_ALIGN(count * sizeof *sets) + VKD_ALIGN(dynamics * sizeof *offsets));
    uint8_t *at = (uint8_t *)r + VKD_ALIGN(sizeof *r);
    r->point = point; r->layout = layout; r->first = first; r->count = count; r->dynamics = dynamics;
    vkd_put(&at, sets, count * sizeof *sets);
    vkd_put(&at, offsets, dynamics * sizeof *offsets);
    vkd_commit(&r->h);
}
static VKAPI_ATTR void VKAPI_CALL vkd_vkCmdBindIndexBuffer(VkCommandBuffer cb, VkBuffer buffer, VkDeviceSize offset, VkIndexType type)
{
    vkd_index *r = (vkd_index *)vkd_record(VKD_INDEX, cb, VKD_ALIGN(sizeof *r));
    r->buffer = buffer; r->offset = offset; r->type = type;
    vkd_commit(&r->h);
}
static VKAPI_ATTR void VKAPI_CALL vkd_vkCmdBindVertexBuffers(VkCommandBuffer cb, uint32_t first, uint32_t count, const VkBuffer *buffers, const VkDeviceSize *offsets)
{
    vkd_range *r = (vkd_range *)vkd_record(VKD_VERTEX, cb, VKD_ALIGN(sizeof *r) + VKD_ALIGN(count * sizeof *buffers) + VKD_ALIGN(count * sizeof *offsets));
    uint8_t *at = (uint8_t *)r + VKD_ALIGN(sizeof *r);
    r->first = first; r->count = count;
    vkd_put(&at, buffers, count * sizeof *buffers);
    vkd_put(&at, offsets, count * sizeof *offsets);
    vkd_commit(&r->h);
}
static inline void vkd_put_draw(uint32_t op, VkCommandBuffer cb, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e)
{
    vkd_draw *r = (vkd_draw *)vkd_record(op, cb, VKD_ALIGN(sizeof *r));
    r->a = a; r->b = b; r->c = c; r->d = d; r->e = e;
    vkd_commit(&r->h);
}
static VKAPI_ATTR void VKAPI_CALL vkd_vkCmdDraw(VkCommandBuffer cb, uint32_t vertices, uint32_t instances, uint32_t first, uint32_t first_instance)
{ vkd_put_draw(VKD_DRAW, cb, vertices, instances, first, first_instance, 0); }
static VKAPI_ATTR void VKAPI_CALL vkd_vkCmdDrawIndexed(VkCommandBuffer cb, uint32_t indices, uint32_t instances, uint32_t first, int32_t base, uint32_t first_instance)
{ vkd_put_draw(VKD_DRAW_INDEXED, cb, indices, instances, first, (uint32_t)base, first_instance); }

static inline void vkd_put_copy(uint32_t op, VkCommandBuffer cb, uint64_t src, VkImageLayout src_layout, uint64_t dst, VkImageLayout dst_layout, uint32_t count, const void *regions, size_t bytes, VkFilter filter)
{
    if (bytes > VKD_LARGEST) void_fatal("[r10] Vulkan: command worker: copy with too many regions");
    vkd_copy *r = (vkd_copy *)vkd_record(op, cb, VKD_ALIGN(sizeof *r) + VKD_ALIGN(bytes));
    uint8_t *at = (uint8_t *)r + VKD_ALIGN(sizeof *r);
    r->src = src; r->dst = dst; r->src_layout = src_layout; r->dst_layout = dst_layout; r->count = count; r->filter = filter;
    vkd_put(&at, regions, bytes);
    vkd_commit(&r->h);
}
static VKAPI_ATTR void VKAPI_CALL vkd_vkCmdCopyBuffer(VkCommandBuffer cb, VkBuffer src, VkBuffer dst, uint32_t n, const VkBufferCopy *p)
{ vkd_put_copy(VKD_COPY_BUFFER, cb, (uint64_t)src, VK_IMAGE_LAYOUT_UNDEFINED, (uint64_t)dst, VK_IMAGE_LAYOUT_UNDEFINED, n, p, n * sizeof *p, VK_FILTER_NEAREST); }
static VKAPI_ATTR void VKAPI_CALL vkd_vkCmdCopyImage(VkCommandBuffer cb, VkImage src, VkImageLayout sl, VkImage dst, VkImageLayout dl, uint32_t n, const VkImageCopy *p)
{ vkd_put_copy(VKD_COPY_IMAGE, cb, (uint64_t)src, sl, (uint64_t)dst, dl, n, p, n * sizeof *p, VK_FILTER_NEAREST); }
static VKAPI_ATTR void VKAPI_CALL vkd_vkCmdBlitImage(VkCommandBuffer cb, VkImage src, VkImageLayout sl, VkImage dst, VkImageLayout dl, uint32_t n, const VkImageBlit *p, VkFilter filter)
{ vkd_put_copy(VKD_BLIT, cb, (uint64_t)src, sl, (uint64_t)dst, dl, n, p, n * sizeof *p, filter); }
static VKAPI_ATTR void VKAPI_CALL vkd_vkCmdCopyBufferToImage(VkCommandBuffer cb, VkBuffer src, VkImage dst, VkImageLayout dl, uint32_t n, const VkBufferImageCopy *p)
{ vkd_put_copy(VKD_COPY_B2I, cb, (uint64_t)src, VK_IMAGE_LAYOUT_UNDEFINED, (uint64_t)dst, dl, n, p, n * sizeof *p, VK_FILTER_NEAREST); }
static VKAPI_ATTR void VKAPI_CALL vkd_vkCmdCopyImageToBuffer(VkCommandBuffer cb, VkImage src, VkImageLayout sl, VkBuffer dst, uint32_t n, const VkBufferImageCopy *p)
{ vkd_put_copy(VKD_COPY_I2B, cb, (uint64_t)src, sl, (uint64_t)dst, VK_IMAGE_LAYOUT_UNDEFINED, n, p, n * sizeof *p, VK_FILTER_NEAREST); }
static VKAPI_ATTR void VKAPI_CALL vkd_vkCmdResolveImage(VkCommandBuffer cb, VkImage src, VkImageLayout sl, VkImage dst, VkImageLayout dl, uint32_t n, const VkImageResolve *p)
{ vkd_put_copy(VKD_RESOLVE, cb, (uint64_t)src, sl, (uint64_t)dst, dl, n, p, n * sizeof *p, VK_FILTER_NEAREST); }

static VKAPI_ATTR void VKAPI_CALL vkd_vkCmdFillBuffer(VkCommandBuffer cb, VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size, uint32_t data)
{
    vkd_fill *r = (vkd_fill *)vkd_record(VKD_FILL, cb, VKD_ALIGN(sizeof *r));
    r->buffer = buffer; r->offset = offset; r->size = size; r->data = data;
    vkd_commit(&r->h);
}
static VKAPI_ATTR void VKAPI_CALL vkd_vkCmdClearColorImage(VkCommandBuffer cb, VkImage image, VkImageLayout layout, const VkClearColorValue *v, uint32_t n, const VkImageSubresourceRange *p)
{
    vkd_clear *r = (vkd_clear *)vkd_record(VKD_CLEAR_COLOR, cb, VKD_ALIGN(sizeof *r) + VKD_ALIGN(n * sizeof *p));
    uint8_t *at = (uint8_t *)r + VKD_ALIGN(sizeof *r);
    r->image = image; r->layout = layout; r->count = n; r->v.color = *v;
    vkd_put(&at, p, n * sizeof *p);
    vkd_commit(&r->h);
}
static VKAPI_ATTR void VKAPI_CALL vkd_vkCmdClearDepthStencilImage(VkCommandBuffer cb, VkImage image, VkImageLayout layout, const VkClearDepthStencilValue *v, uint32_t n, const VkImageSubresourceRange *p)
{
    vkd_clear *r = (vkd_clear *)vkd_record(VKD_CLEAR_DEPTH, cb, VKD_ALIGN(sizeof *r) + VKD_ALIGN(n * sizeof *p));
    uint8_t *at = (uint8_t *)r + VKD_ALIGN(sizeof *r);
    r->image = image; r->layout = layout; r->count = n; r->v.depth = *v;
    vkd_put(&at, p, n * sizeof *p);
    vkd_commit(&r->h);
}
static VKAPI_ATTR void VKAPI_CALL vkd_vkCmdClearAttachments(VkCommandBuffer cb, uint32_t n, const VkClearAttachment *a, uint32_t rects, const VkClearRect *p)
{
    vkd_clear_at *r = (vkd_clear_at *)vkd_record(VKD_CLEAR_ATTACHMENTS, cb, VKD_ALIGN(sizeof *r) + VKD_ALIGN(n * sizeof *a) + VKD_ALIGN(rects * sizeof *p));
    uint8_t *at = (uint8_t *)r + VKD_ALIGN(sizeof *r);
    r->count = n; r->rects = rects;
    vkd_put(&at, a, n * sizeof *a);
    vkd_put(&at, p, rects * sizeof *p);
    vkd_commit(&r->h);
}
static VKAPI_ATTR void VKAPI_CALL vkd_vkCmdPipelineBarrier(VkCommandBuffer cb, VkPipelineStageFlags src, VkPipelineStageFlags dst, VkDependencyFlags flags,
    uint32_t nm, const VkMemoryBarrier *m, uint32_t nb, const VkBufferMemoryBarrier *b, uint32_t ni, const VkImageMemoryBarrier *i)
{
    /* the renderer's barriers carry no pNext */
    vkd_barrier *r = (vkd_barrier *)vkd_record(VKD_BARRIER, cb, VKD_ALIGN(sizeof *r) + VKD_ALIGN(nm * sizeof *m) + VKD_ALIGN(nb * sizeof *b) + VKD_ALIGN(ni * sizeof *i));
    uint8_t *at = (uint8_t *)r + VKD_ALIGN(sizeof *r);
    r->src = src; r->dst = dst; r->flags = flags; r->memory = nm; r->buffer = nb; r->image = ni;
    vkd_put(&at, m, nm * sizeof *m);
    vkd_put(&at, b, nb * sizeof *b);
    vkd_put(&at, i, ni * sizeof *i);
    vkd_commit(&r->h);
}
static inline void vkd_put_query(uint32_t op, VkCommandBuffer cb, VkQueryPool pool, uint32_t query, uint32_t extra)
{
    vkd_query *r = (vkd_query *)vkd_record(op, cb, VKD_ALIGN(sizeof *r));
    r->pool = pool; r->query = query; r->extra = extra;
    vkd_commit(&r->h);
}
static VKAPI_ATTR void VKAPI_CALL vkd_vkCmdBeginQuery(VkCommandBuffer cb, VkQueryPool pool, uint32_t query, VkQueryControlFlags flags) { vkd_put_query(VKD_BEGIN_QUERY, cb, pool, query, flags); }
static VKAPI_ATTR void VKAPI_CALL vkd_vkCmdEndQuery(VkCommandBuffer cb, VkQueryPool pool, uint32_t query) { vkd_put_query(VKD_END_QUERY, cb, pool, query, 0); }
static VKAPI_ATTR void VKAPI_CALL vkd_vkCmdResetQueryPool(VkCommandBuffer cb, VkQueryPool pool, uint32_t first, uint32_t count) { vkd_put_query(VKD_RESET_QUERIES, cb, pool, first, count); }
static VKAPI_ATTR void VKAPI_CALL vkd_vkCmdWriteTimestamp(VkCommandBuffer cb, VkPipelineStageFlagBits stage, VkQueryPool pool, uint32_t query) { vkd_put_query(VKD_TIMESTAMP, cb, pool, query, stage); }
static VKAPI_ATTR void VKAPI_CALL vkd_vkCmdPushConstants(VkCommandBuffer cb, VkPipelineLayout layout, VkShaderStageFlags stages, uint32_t offset, uint32_t size, const void *data)
{
    vkd_push *r = (vkd_push *)vkd_record(VKD_PUSH, cb, VKD_ALIGN(sizeof *r) + VKD_ALIGN(size));
    uint8_t *at = (uint8_t *)r + VKD_ALIGN(sizeof *r);
    r->layout = layout; r->stages = stages; r->offset = offset; r->size = size;
    vkd_put(&at, data, size);
    vkd_commit(&r->h);
}
static VKAPI_ATTR void VKAPI_CALL vkd_vkCmdBeginRenderPass(VkCommandBuffer cb, const VkRenderPassBeginInfo *bi, VkSubpassContents contents)
{
    if (bi->pNext) { ++vkd.direct; vkd_drain(); vkr.vkCmdBeginRenderPass(cb, bi, contents); return; }
    vkd_pass *r = (vkd_pass *)vkd_record(VKD_BEGIN_PASS, cb, VKD_ALIGN(sizeof *r) + VKD_ALIGN(bi->clearValueCount * sizeof(VkClearValue)));
    uint8_t *at = (uint8_t *)r + VKD_ALIGN(sizeof *r);
    r->info = *bi; r->contents = contents;
    r->info.pClearValues = bi->clearValueCount ? (const VkClearValue *)vkd_put(&at, bi->pClearValues, bi->clearValueCount * sizeof(VkClearValue)) : NULL;
    vkd_commit(&r->h);
}
static VKAPI_ATTR void VKAPI_CALL vkd_vkCmdEndRenderPass(VkCommandBuffer cb) { vkd_commit(vkd_record(VKD_END_PASS, cb, sizeof(vkd_head))); }

/* After the device's functions were loaded: their recorders take the names, if the worker is on. */
static void vkd_install(int wanted)
{
    vkd.on = 0;
    if (wanted <= 0) { R10_LOG("Vulkan: command worker off"); return; }
    if (!vkd.ring && posix_memalign((void **)&vkd.ring, 4096, VKD_SIZE)) { vkd.ring = NULL; return; }
#define VKD_TAKE(name) vkr.name = name;
    VKD_FUNCS(VKD_TAKE)
#undef VKD_TAKE
    if (!vkd.started) {
        pthread_t thread;
        void_native_worker_offload_begin();   /* a big core beside the guest core, like the present thread */
        int failed = pthread_create(&thread, NULL, vkd_main, NULL);
        void_native_worker_affinity_end();
        if (failed) { R10_LOG("Vulkan: command worker: no thread (%d)", failed); return; }
        pthread_detach(thread);
        vkd.started = 1;
    }
    vkd.batch = (uint64_t)(wanted == 1 ? 64 : wanted) << 10;
    if (vkd.batch > VKD_SIZE / 4) vkd.batch = VKD_SIZE / 4;
#define VKD_SWAP(name) name = vkd_##name;
    VKD_FUNCS(VKD_SWAP)
#undef VKD_SWAP
    vkd.on = 1;
    R10_LOG("Vulkan: command worker on, batches of %u KiB", (unsigned)(vkd.batch >> 10));
}

/* Once per presented frame: what the worker took over, every 600 frames in the log. */
static void vkd_report(void)
{
    static uint64_t frames_seen, commands, busy, wakes, waits, wait_ns, bytes;
    if (!vkd.on || ++frames_seen % 600) return;
    uint64_t c = __atomic_load_n(&vkd.commands, __ATOMIC_RELAXED), b = __atomic_load_n(&vkd.busy_ns, __ATOMIC_RELAXED),
             k = vkd.wakes, w = __atomic_load_n(&vkd.waits, __ATOMIC_RELAXED), n = __atomic_load_n(&vkd.wait_ns, __ATOMIC_RELAXED);
    R10_LOG("Vulkan: command worker per frame: %.0f commands, %.1f KiB, busy %.2f ms, %.1f wake-ups, %.2f waits of %.2f ms together; ring full %llu, direct %llu",
            (c - commands) / 600.0, (vkd.head - bytes) / 600.0 / 1024.0, (b - busy) / 600.0 / 1e6, (k - wakes) / 600.0,
            (w - waits) / 600.0, (n - wait_ns) / 600.0 / 1e6, (unsigned long long)vkd.full, (unsigned long long)vkd.direct);
    commands = c; busy = b; wakes = k; waits = w; wait_ns = n; bytes = vkd.head;
}
