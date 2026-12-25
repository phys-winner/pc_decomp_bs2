/* BS2 imports resolve to the byte-identical msvcr80 exports below. Entry seams
 * also cover direct calls. The C ABI preserves saved registers and returns EAX;
 * volatile registers/flags/XMM scratch are not part of this replacement ABI. */
#include "host.h"
#include "bioshock_native_ports.h"

extern void sub_10014FB0(void), sub_10015320(void), sub_10014A20(void);
extern void sub_100158E6(void), sub_100144D0(void);

/* Native pointers have the same fault contract as lifted memory accesses.
 * Frame exclusion preserves aliases that lifted stack writes could modify. */
static int crt_span(uint32_t address, uint32_t count, uint32_t stack, int write, int mode)
{
    return count <= 64u * 1024u * 1024u &&
        (uint64_t)address + count <= 0x100000000ull &&
        (!count || (((uint64_t)address + count <= stack - 64u ||
                     (uint64_t)stack + 16u <= address) &&
                    (mode == 1 || (write ? void_vm_writable(address, count) :
                             void_vm_readable(address, count)))));
}

int void_bs2_crt_leaf(uint32_t va)
{
    unsigned id;
    void_fn lifted;
    switch (va) {
    case 0x10014FB0u: id = BS2_PORT_MEMCPY; lifted = sub_10014FB0; break;
    case 0x10015320u: id = BS2_PORT_MEMMOVE; lifted = sub_10015320; break;
    case 0x10014A20u: id = BS2_PORT_MEMSET; lifted = sub_10014A20; break;
    case 0x100158E6u: id = BS2_PORT_MEMCMP; lifted = sub_100158E6; break;
    case 0x100144D0u: id = BS2_PORT_STRLEN; lifted = sub_100144D0; break;
    default: return 0;
    }
    int mode = void_bs2_native_port_mode(id);
    if (!mode) return 0;
    uint32_t stack = g_esp;
    if (stack < 64u || stack > UINT32_MAX - 16u ||
        (mode == 2 && !void_vm_readable(stack, 16u))) return 0;
    uint32_t dst = ARG(0), result;
    if (id == BS2_PORT_STRLEN) {
        if (mode == 1) {
            /* Like the lifted original, an invalid pointer faults. Bound the
             * scan at the guest-window end so it cannot wrap into host memory. */
            uint64_t available = 0x100000000ull - dst;
            const uint8_t *start = GPTR(dst);
            const uint8_t *end = memchr(start, 0, (size_t)available);
            if (!end) return 0;
            g_eax = (uint32_t)(end - start);
            g_esp = stack + 4u;
            return 1;
        }
        /* Validate one guest page at a time; never use host strlen over an
         * unchecked guest range. Strings near the lifted frame stay original. */
        uint32_t size = 0;
        for (;;) {
            if ((uint64_t)dst + size >= 0x100000000ull || size >= 64u * 1024u * 1024u) return 0;
            uint32_t chunk = 4096u - ((dst + size) & 4095u);
            if (!crt_span(dst + size, chunk, stack, 0, mode)) return 0;
            const uint8_t *start = GPTR(dst + size);
            const uint8_t *end = memchr(start, 0, chunk);
            if (end) { result = size + (uint32_t)(end - start); break; }
            size += chunk;
        }
        return void_bs2_native_port_finish(id, lifted, result, 0, 0, NULL, 0, 0);
    }
    uint32_t src = ARG(1), count = ARG(2);
    if (!crt_span(dst, count, stack, id != BS2_PORT_MEMCMP, mode) ||
        (id != BS2_PORT_MEMSET && !crt_span(src, count, stack, 0, mode))) return 0;
    if (id == BS2_PORT_MEMCMP) {
        int cmp = count ? memcmp(GPTR(dst), GPTR(src), count) : 0;
        /* msvcr80 normalizes every mismatch, including its 1-3 byte paths. */
        result = (uint32_t)((cmp > 0) - (cmp < 0));
        return void_bs2_native_port_finish(id, lifted, result, 0, 0, NULL, 0, 0);
    }
    if (mode == 1) {
        if (count) {
            if (id == BS2_PORT_MEMSET) memset(GPTR(dst), (uint8_t)src, count);
            else memmove(GPTR(dst), GPTR(src), count);
        }
        g_eax = dst;
        g_esp = stack + 4u;
        return 1;
    }
    /* Snapshot the expected destination before the authoritative lifted call.
     * This handles src/dst overlap without restoring or replaying guest writes. */
    uint8_t *expected = count ? malloc(count) : NULL;
    if (count && !expected) return 0;
    if (count) {
        if (id == BS2_PORT_MEMSET) memset(expected, (uint8_t)src, count);
        else memcpy(expected, GPTR(src), count);
    }
    int handled = void_bs2_native_port_finish(id, lifted, dst, dst, count, expected, 0, 0);
    free(expected);
    return handled;
}

/* Register imports independently of the BS1 engine hooks. Originals are the
 * concrete lifted symbols, so init can be repeated without recursive dispatch. */
static void crt_memcpy(void) { if (!void_bs2_crt_leaf(0x10014FB0u)) sub_10014FB0(); }
static void crt_memmove(void) { if (!void_bs2_crt_leaf(0x10015320u)) sub_10015320(); }
static void crt_memset(void) { if (!void_bs2_crt_leaf(0x10014A20u)) sub_10014A20(); }
static void crt_memcmp(void) { if (!void_bs2_crt_leaf(0x100158E6u)) sub_100158E6(); }
static void crt_strlen(void) { if (!void_bs2_crt_leaf(0x100144D0u)) sub_100144D0(); }

void void_crt_native_init(void)
{
    void_dispatch_add(0x10014FB0u, crt_memcpy);
    void_dispatch_add(0x10015320u, crt_memmove);
    void_dispatch_add(0x10014A20u, crt_memset);
    void_dispatch_add(0x100158E6u, crt_memcmp);
    void_dispatch_add(0x100144D0u, crt_strlen);
}
