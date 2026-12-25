/*
 * Late writes into a mapped dynamic vertex buffer: a host worker computes the bytes while the render thread goes on
 * (android/host/bioshock_skin_async.c).
 *
 * The engine puts all moving meshes of a frame into shared 2 MiB buffers (10CC7D40, 10CC5E60) and maps them with NO_OVERWRITE only,
 * once per mesh. So a claim is a range of a buffer: the other parts are mapped, written and drawn meanwhile. Whoever reads, writes or
 * frees bytes of the range waits for the worker first. On Vulkan the worker also writes the bytes into the upload ring; the draws of the
 * range bind that memory as it is, without a copy and without a wait: only the next submit needs the bytes to be there.
 */
#include "r10.h"
#include <string.h>

r10_claim r10_claims[R10_CLAIMS];
static r10_resource *mapped_buffer;         /* the last mapped buffer, until its Unmap */
static void (*claim_wait)(uint32_t ticket);
static struct { uint32_t guest, lo, hi; } lock_range;

/* 112AA580, before its Map(NO_OVERWRITE): the part of the buffer that the caller writes */
void void_bs2_lock_range(uint32_t guest, uint32_t offset, uint32_t bytes)
{
    lock_range.guest = guest;
    lock_range.lo = offset;
    lock_range.hi = offset + bytes < offset ? ~0u : offset + bytes;
}

/* Waits for the claims of [lo, hi). drop: the bytes are about to change, the worker's copy in the ring is no longer the buffer. */
void r10_shadow_finish(r10_resource *r, uint32_t lo, uint32_t hi, int drop)
{
    int left = 0;
    for (uint32_t i = 0; i < R10_CLAIMS; ++i) {
        r10_claim *c = &r10_claims[i];
        if (c->r != r) continue;
        if (c->lo < hi && lo < c->hi) {
            if (c->running) { c->running = 0; claim_wait(c->ticket); }
            if (drop) { c->r = NULL; continue; }
        }
        left = 1;
    }
    if (!left) r->pending = 0;
}

void r10_claims_map(r10_resource *r, uint32_t type)
{
    const int known = type == D3D10_MAP_WRITE_NO_OVERWRITE && lock_range.guest && lock_range.guest == r->obj.com.guest;
    if (__builtin_expect(r->pending != 0, 0)) r10_shadow_finish(r, known ? lock_range.lo : 0, known ? lock_range.hi : ~0u, 1);
    r->lock_lo = known ? lock_range.lo : 0;
    r->lock_hi = known ? lock_range.hi : 0;
    lock_range.guest = 0;
    mapped_buffer = r;
}
void r10_claims_unmap(const r10_resource *r) { if (mapped_buffer == r) mapped_buffer = NULL; }

/* The worker's slots are used in turn: when a ticket comes, the job that had its slot before is finished. */
int r10_shadow_claim(uint32_t va, uint32_t bytes, uint32_t ticket, void (*wait)(uint32_t ticket), uint8_t **ring)
{
    r10_resource *r = mapped_buffer;
    *ring = NULL;
    if (!r || !ticket || !bytes || !r->mapped || !r->shadow || r10_dev->be != &r10_vulkan_backend || r10_dev->verify_stream) return 0;
    if (r->desc.usage != D3D10_USAGE_DYNAMIC || r->desc.bind != D3D10_BIND_VERTEX_BUFFER) return 0;
    if (r->map_type != D3D10_MAP_WRITE_DISCARD && r->map_type != D3D10_MAP_WRITE_NO_OVERWRITE) return 0;
    if (va < r->shadow || va - r->shadow > r->desc.width || bytes > r->desc.width - (va - r->shadow)) return 0;
    const uint32_t lo = va - r->shadow;
    if (r->pending) r10_shadow_finish(r, lo, lo + bytes, 1);
    r10_claim *c = &r10_claims[ticket % R10_CLAIMS];
    memset(c, 0, sizeof *c);
    if (!r10_vk_claim(r, c, bytes)) return 0;                       /* its draws do not read the shadow */
    claim_wait = wait;
    c->r = r; c->lo = lo; c->hi = lo + bytes; c->ticket = ticket; c->running = 1;
    r->pending = ticket;
    *ring = c->map;
    return 1;
}

void r10_claims_wait(void)
{
    for (uint32_t i = 0; i < R10_CLAIMS; ++i) if (r10_claims[i].r && r10_claims[i].running) { r10_claims[i].running = 0; claim_wait(r10_claims[i].ticket); }
}

/* The end of the scene: the worker has finished everything. */
void r10_claims_end(void)
{
    r10_claims_wait();
    for (uint32_t i = 0; i < R10_CLAIMS; ++i) if (r10_claims[i].r) { r10_claims[i].r->pending = 0; r10_claims[i].r = NULL; }
}
