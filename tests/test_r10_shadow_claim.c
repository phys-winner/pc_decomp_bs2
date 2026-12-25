/* r10_claim.c: parts of a dynamic buffer whose bytes a worker writes later. Random maps with and without a known range, claimed and plain writes,
 * UpdateSubresource, reads, draws from the ring and releases through the real r10_objects.c, r10_device.c and r10_claim.c. The worker here writes only
 * when it is waited for, so a reader without a wait sees 0xDB. A map of another part must leave the running jobs alone: the engine puts all moving
 * meshes into one buffer, and a wait at every map would make them run one after the other.
 * Built for ARM64: tests/test_r10_shadow_claim.sh [rounds] */
#include "r10.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

void void_bs2_lock_range(uint32_t guest, uint32_t offset, uint32_t bytes);

enum { BUFFERS = 6, HOMES = 1, WIDTH = 4096, POOL = 0x100000 };
static uint32_t state = 1;
static uint32_t rnd(uint32_t n) { state ^= state << 13; state ^= state >> 17; state ^= state << 5; return state % n; }
#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s (step %u)\n", __LINE__, #x, step); exit(1); } } while (0)
static uint32_t step;
static struct job { uint32_t va, bytes, ticket, lo; int buffer, open; uint8_t *ring; uint8_t data[WIDTH]; } job[R10_CLAIMS];
static uint8_t ring[R10_CLAIMS][WIDTH];
static uint32_t ticket_next, epoch = 1, waited;
static void wait_for(uint32_t t)
{
    struct job *j = &job[t % R10_CLAIMS];
    CHECK(ticket_next - t < R10_CLAIMS && j->ticket == t);
    if (!j->open) return;
    j->open = 0; ++waited;
    memcpy(GPTR(j->va), j->data, j->bytes);
    if (j->ring) memcpy(j->ring, j->data, j->bytes);
}

/* the guest heap: a freed block is given out again at once */
static uint32_t blocks[BUFFERS + 1]; static int used[BUFFERS + 1];
uint32_t void_heap_create(uint32_t a, uint32_t b) { return 1; }
uint32_t void_process_heap(void) { return 1; }
uint32_t void_heap_alloc(uint32_t heap, uint32_t bytes, int zero)
{
    for (int i = 0; i <= BUFFERS; ++i) if (!used[i]) { used[i] = 1; blocks[i] = POOL + (uint32_t)i * 2 * WIDTH; memset(GPTR(blocks[i]), 0, bytes); return blocks[i]; }
    abort();
}
int void_heap_free(uint32_t heap, uint32_t va)
{
    for (int i = 0; i < R10_CLAIMS; ++i) CHECK(!job[i].open || job[i].va + job[i].bytes <= va || job[i].va >= va + WIDTH);      /* nobody writes there any more */
    for (int i = 0; i <= BUFFERS; ++i) if (used[i] && blocks[i] == va) { used[i] = 0; return 1; }
    abort();
}
void void_log(const char *format, ...) { }

static r10_device device;
static r10_resource buffer[BUFFERS];
static uint8_t model[BUFFERS][WIDTH];
static uint64_t claims, refusals, kept, drawn;
static void update(r10_device *d, r10_resource *r, uint32_t sub, uint32_t x, uint32_t y, uint32_t z, uint32_t w, uint32_t h, uint32_t depth, const void *data, uint32_t row, uint32_t slice) { }
r10_backend r10_vulkan_backend, r10_gles_backend;
int r10_vk_claim(r10_resource *r, r10_claim *c, uint32_t bytes)
{
    if (r >= buffer + BUFFERS - HOMES) return 0;
    if (rnd(5)) { c->map = ring[c - r10_claims]; c->epoch = epoch; c->buffer = 1; }
    return 1;
}
static int open_jobs(int i, uint32_t lo, uint32_t hi, int inside)
{
    int n = 0;
    for (int k = 0; k < R10_CLAIMS; ++k) if (job[k].open && job[k].buffer == i && (job[k].lo < hi && lo < job[k].lo + job[k].bytes) == inside) ++n;
    return n;
}

int main(int argc, char **argv)
{
    const uint32_t steps = argc > 1 ? (uint32_t)atoi(argv[1]) : 200000; state = argc > 2 ? (uint32_t)atoi(argv[2]) * 40503u + 1u : 1u;
    if (mmap((void *)VOID_GUEST_BASE, 16u << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED) return 2;
    r10_vulkan_backend.resource_update = update; device.be = &r10_vulkan_backend; device.stream_fix = 1; r10_dev = &device;
    for (int i = 0; i < BUFFERS; ++i) {
        buffer[i].obj.com.guest = 0x9000u + 16u * (uint32_t)i;
        buffer[i].desc = (r10_resource_desc){ R10_DIM_BUFFER, WIDTH, 1, 1, 1, 1, 0, 1, 0, D3D10_USAGE_DYNAMIC, D3D10_BIND_VERTEX_BUFFER, 0, 0 };
        buffer[i].subresources = 1;
    }
    for (step = 0; step < steps; ++step) {
        const uint32_t i = rnd(BUFFERS); r10_resource *r = &buffer[i];
        const int home = i >= BUFFERS - HOMES;
        uint8_t data[WIDTH]; uint32_t pitch, slice;
        for (uint32_t k = 0; k < WIDTH; k += 4) { const uint32_t v = rnd(0xFFFFFFFFu); memcpy(data + k, &v, 4); }
        const uint32_t what = rnd(40), lo = rnd(WIDTH), n = 1 + rnd(rnd(3) ? (WIDTH - lo < 300 ? WIDTH - lo : 300) : WIDTH - lo), hi = lo + n;
        if (what < 20) {                                                            /* the lock of a part, 112AA580 */
            const int discard = i == 0 && !rnd(6), known = rnd(8) != 0, other = !rnd(30);
            const int outside = open_jobs((int)i, lo, hi, 0);
            if (known) void_bs2_lock_range(r->obj.com.guest + (other ? 4u : 0u), lo, n);
            const uint32_t va = r10_resource_map(&device, r, 0, discard ? D3D10_MAP_WRITE_DISCARD : D3D10_MAP_WRITE_NO_OVERWRITE, 0, &pitch, &slice);
            CHECK(va && !open_jobs((int)i, lo, hi, 1));
            if (known && !other && !discard) { CHECK(open_jobs((int)i, lo, hi, 0) == outside); kept += (uint64_t)outside; }
            else CHECK(!open_jobs((int)i, 0, WIDTH, 1));
            if (!rnd(8)) { const uint32_t o = (i + 1) % BUFFERS; CHECK(r10_resource_map(&device, &buffer[o], 0, D3D10_MAP_WRITE_NO_OVERWRITE, 0, &pitch, &slice)); r10_resource_unmap(&device, &buffer[o], 0);
                CHECK(!r10_shadow_claim(va + lo, n, ticket_next + 1u, wait_for, &(uint8_t *){ NULL })); goto plain; }        /* the last mapped buffer is another one */
            if (!rnd(40)) { device.be = &r10_gles_backend; CHECK(!r10_shadow_claim(va + lo, n, ticket_next + 1u, wait_for, &(uint8_t *){ NULL })); device.be = &r10_vulkan_backend; }     /* GLES reads the shadow */
            const uint32_t cut = rnd(3) ? n : rnd(n);                               /* one or two writes that do not overlap */
            for (int part = 0; part < 2; ++part) {
                const uint32_t x = part ? lo + cut : lo, m = part ? n - cut : cut;
                if (!m) continue;
                memcpy(model[i] + x, data + x, m);
                const uint32_t t = ticket_next + 1u, slot = t % R10_CLAIMS;
                if (job[slot].open) wait_for(job[slot].ticket);                     /* the worker gives a slot out again when its job is done */
                uint8_t *to = NULL;
                const int wanted = rnd(4) != 0, far = !rnd(60), ok = wanted && r10_shadow_claim(va + x + (far ? 2 * WIDTH : 0), m, t, wait_for, &to);
                if (!ok) { CHECK(!wanted || home || far); refusals += (uint64_t)wanted; memcpy(GPTR(va + x), data + x, m); continue; }
                CHECK(!home && !far && r->pending == t);
                ticket_next = t; ++claims;
                job[slot].va = va + x; job[slot].bytes = m; job[slot].ticket = t; job[slot].lo = x; job[slot].buffer = (int)i; job[slot].ring = to; job[slot].open = 1;
                memcpy(job[slot].data, data + x, m);
                memset(GPTR(va + x), 0xDB, m);
                if (to) memset(to, 0xDB, m);
            }
            if (0) { plain: memcpy(model[i] + lo, data + lo, n); if (r->pending) r10_shadow_finish(r, lo, hi, 1); memcpy(GPTR(va + lo), data + lo, n); }
            r10_resource_unmap(&device, r, 0);
            uint8_t *to;
            CHECK(!r10_shadow_claim(va, 16, ticket_next + 1u, wait_for, &to));      /* unmapped */
        } else if (what < 24) {
            const uint8_t *p = r10_buffer_shadow(r);
            if (p) CHECK(!memcmp(p, model[i], WIDTH));
        } else if (what < 30) {                                                     /* a draw that copies: only its part has to be there */
            const int outside = open_jobs((int)i, lo, hi, 0);
            if (r->pending) r10_shadow_finish(r, lo, hi, 0);
            if (r->shadow) CHECK(!memcmp(GPTR(r->shadow + lo), model[i] + lo, n));
            CHECK(open_jobs((int)i, lo, hi, 0) == outside);
        } else if (what < 35) {                                                     /* draws of claimed parts, then a submit */
            if (!rnd(3)) r10_claims_wait();
            for (int k = 0; k < R10_CLAIMS; ++k) {
                const r10_claim *c = &r10_claims[k];
                if (!c->r || !c->map || c->epoch != epoch) continue;
                if (c->running) wait_for(c->ticket);
                CHECK(!memcmp(c->map, model[c->r - buffer] + c->lo, c->hi - c->lo)); ++drawn;
            }
        } else if (what < 37 && r->shadow) {
            memcpy(model[i] + lo, data + lo, n);
            r10_buffer_write(&device, r, lo, n, data + lo);
        } else if (what == 37) {
            r10_shadow_free(r);
            CHECK(!r->shadow && !r->pending);
            memset(model[i], 0, WIDTH);
        } else if (what == 38 && !rnd(4)) {                                         /* the end of the scene */
            r10_claims_end();
            for (int k = 0; k < R10_CLAIMS; ++k) CHECK(!job[k].open && !r10_claims[k].r);
            ++epoch;
        }
        if (rnd(3000) == 0) { uint8_t *to; device.be = &r10_gles_backend; CHECK(!r10_shadow_claim(POOL, 16, 5, wait_for, &to)); device.be = &r10_vulkan_backend; }
    }
    CHECK(kept > steps / 20 && drawn > steps / 20);
    printf("%u steps, %llu late writes, %llu refused, %llu running jobs left alone by a map of another part, %llu parts read from the ring: every reader saw complete bytes\n", steps,
           (unsigned long long)claims, (unsigned long long)refusals, (unsigned long long)kept, (unsigned long long)drawn);
    return 0;
}
