#include "host.h"
#include "bioshock_native_ports.h"
#include <zlib.h>

/* BS2 six-argument cdecl one-shot wrapper. Streaming inflaters stay lifted. */
extern void sub_10C6D500(void);

static int inflate_overlap(uint32_t a, uint32_t n, uint32_t b, uint32_t m)
{
    return (uint64_t)a < (uint64_t)b + m && (uint64_t)b < (uint64_t)a + n;
}

int void_bioshock_uncompress(void)
{
    int mode = void_bs2_native_port_mode(BS2_PORT_INFLATE);
    uint32_t stack = g_esp;
    if (!mode || stack < 128 || stack > UINT32_MAX - 28 || !void_vm_readable(stack,28)) return 0;
    uint32_t out = MEM32(stack+4), length = MEM32(stack+8), in = MEM32(stack+12), size = MEM32(stack+16);
    uint32_t alloc = MEM32(stack+20), release = MEM32(stack+24);
    /* Accepted one-shot contract: transient zlib state may use host allocation
     * only with these wrappers (or NULL pair), and an initialized GAllocator.
     * Never bypass guest allocator initialization or custom callback effects. */
    if (!void_vm_readable(0x1183F5F0u,4) || !MEM32(0x1183F5F0u) ||
        !((alloc == 0x10CEC400u && release == 0x10CEC430u) || (!alloc && !release)) ||
        !void_vm_readable(length,4) || !void_vm_writable(length,4)) return 0;
    uint32_t capacity = MEM32(length);
    /* shortcut: oversized/aliased buffers and custom allocators use the original wrapper. */
    if (!size || !capacity || size > 64u*1024u*1024u || capacity > 64u*1024u*1024u ||
        !void_vm_readable(in,size) || !void_vm_writable(out,capacity) ||
        inflate_overlap(in,size,out,capacity) || inflate_overlap(length,4,out,capacity) ||
        inflate_overlap(length,4,in,size) || inflate_overlap(stack-128,156,in,size) ||
        inflate_overlap(stack-128,156,out,capacity) || inflate_overlap(stack-128,156,length,4)) return 0;
    uint8_t *temporary = malloc((size_t)size + capacity * (mode == 2 ? 2u : 1u));
    if (!temporary) return 0;
    memcpy(temporary,GPTR(in),size);
    uint8_t *before = temporary + size + capacity;
    if (mode == 2) {
        memcpy(before,GPTR(out),capacity);
        memcpy(temporary + size,before,capacity);
    }
    z_stream stream = {0};
    stream.next_in = temporary;
    stream.avail_in = size;
    stream.next_out = temporary + size;
    stream.avail_out = capacity;
    /* Work only on host buffers while the guest mixer can keep feeding audio. */
    void_blocking_begin();
    int result = inflateInit(&stream);
    if (result == Z_OK) {
        result = inflate(&stream,Z_FINISH);
        int ended = inflateEnd(&stream);
        if (result == Z_STREAM_END && ended != Z_OK) result = ended;
    }
    void_blocking_end();
    if (result != Z_STREAM_END) { free(temporary); return 0; }
    uint32_t produced = (uint32_t)stream.total_out;
    if (mode == 2 && produced < capacity) {
        /* Android's optimized zlib can overwrite scratch bytes after total_out.
         * Native mode publishes only total_out bytes. Build the verify image of
         * that same write: retain the pre-call guest tail, and still compare the
         * WHOLE capacity against the lifted oracle to catch any guest tail write. */
        static unsigned tail_logs;
        uint32_t changed = 0, first = capacity;
        for (uint32_t i = produced; i < capacity; ++i)
            if (temporary[size + i] != before[i]) {
                if (!changed) first = i;
                ++changed;
            }
        if (changed && tail_logs++ < 20u)
            void_log("[native-ports-tail] host scratch changed=%u first=%u produced=%u capacity=%u before=%02X after=%02X; publish only produced bytes",
                     changed, first, produced, capacity, before[first], temporary[size + first]);
        memcpy(temporary + size + produced,before + produced,capacity - produced);
    }
    int handled = void_bs2_native_port_finish(BS2_PORT_INFLATE,sub_10C6D500,0,
                                              out,mode == 2 ? capacity : produced,
                                              temporary + size,length,produced);
    free(temporary);
    if (mode == 1) {
        g_flag_k = FK_ADD; g_flag_a = stack - 0x38u; g_flag_b = 0x38u; g_flag_cf = 0;
    }
    return handled;
}
