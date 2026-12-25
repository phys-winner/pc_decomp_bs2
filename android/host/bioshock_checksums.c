#include "host.h"
#include "bioshock_native_ports.h"
#include <zlib.h>

extern void sub_10C73730(void), sub_10C71150(void), sub_10CEA750(void);
extern void sub_10CEB140(void), sub_10CEB1C0(void);

static int ports_mode = -1;
/* A guest thread can release the machine while executing its lifted oracle. */
static _Thread_local unsigned ports_inner;
/* Updated only with guest-machine ownership, including after oracle returns. */
static struct { uint64_t calls, mismatches, last_log; } ports_stats[BS2_PORT_TOTAL];
static const char *const ports_names[BS2_PORT_TOTAL] = {
    "uncompress", "crc32", "adler32", "appMemCrc", "appStrCrc", "appStrCrcCaps",
    "memcpy", "memmove", "memset", "memcmp", "strlen", "crcWriter"
};

/* Guest-machine ownership serializes configuration loading. Environment changes
 * after the first call deliberately do not change the execution contract. */
static int ports_modes[BS2_PORT_TOTAL];
static __attribute__((cold, noinline)) void ports_load_mode(void)
{
    const char *env = getenv("BIOSHOCK_NATIVE_PORTS");
    ports_mode = env && *env ? atoi(env) : 1;
    if (ports_mode != 1 && ports_mode != 2) ports_mode = 0;
    const char *crt = getenv("BIOSHOCK_NATIVE_CRT");
    const char *execution = getenv("BIOSHOCK_EXECUTION_MODE");
    int crt_disabled = (crt && *crt == '0') ||
                       (execution && !strcmp(execution, "exact"));
    for (unsigned id = 0; id < BS2_PORT_TOTAL; ++id)
        ports_modes[id] = id >= BS2_PORT_MEMCPY && id <= BS2_PORT_STRLEN &&
                          crt_disabled ? 0 : ports_mode;
}

int void_bs2_native_port_mode(unsigned id)
{
    if (__builtin_expect(ports_mode < 0, 0)) ports_load_mode();
    int mode = ports_modes[id];
    return mode == 2 && (ports_inner & (1u << id)) ? 0 : mode;
}

/* Native computation has not touched guest memory/registers. In verify mode
 * the lifted call is authoritative, including its flags and scratch registers.
 * Only the documented C ABI is promised for caller-saved ECX/EDX; checksum
 * helpers also publish the lifted return's flags. No x87/MXCSR changes. */
static __attribute__((cold, noinline)) int ports_finish_verify(unsigned id, void_fn lifted, uint32_t result,
                               uint32_t out, uint32_t size, const void *expected,
                               uint32_t length, uint32_t produced, uint32_t pop)
{
    uint32_t stack = g_esp, ecx = g_ecx;
    int bad = 0;
    uint32_t first = size, differences = 0, below = 0, tail = 0;
    uint32_t input_size = 0;
    uint8_t input_head[4] = {0};
    if (ports_mode == 2 && id == BS2_PORT_INFLATE) {
        uint32_t input = MEM32(stack + 12u);
        input_size = MEM32(stack + 16u);
        memcpy(input_head, GPTR(input), input_size < 4u ? input_size : 4u);
    }
    if (ports_mode == 2) {
        uint32_t ebx = g_ebx, esi = g_esi, edi = g_edi, ebp = g_ebp, mxcsr = g_mxcsr;
        ports_inner |= 1u << id;
        lifted();
        ports_inner &= ~(1u << id);
        bad = g_eax != result || g_esp != stack + pop || g_ebx != ebx ||
              g_esi != esi || g_edi != edi || g_ebp != ebp || g_mxcsr != mxcsr ||
              (id == BS2_PORT_CRC_WRITER && g_ecx != ecx);
        if (size && memcmp(GPTR(out), expected, size)) {
            bad = 1;
            const uint8_t *guest_bytes = GPTR(out), *native = expected;
            for (uint32_t i = 0; i < size; ++i) if (guest_bytes[i] != native[i]) {
                if (!differences) first = i;
                ++differences;
                if (i < produced) ++below; else ++tail;
            }
        }
        if (length && MEM32(length) != produced) bad = 1;
        if (bad && ports_stats[id].mismatches < 20u) {
            void_log("[native-ports] %s mismatch eax=%08X expected=%08X esp=%08X expected=%08X",
                     ports_names[id], g_eax, result, g_esp, stack + pop);
            void_log("[native-ports-detail] saved old/new ebx=%08X/%08X esi=%08X/%08X edi=%08X/%08X ebp=%08X/%08X mxcsr=%08X/%08X failed=%u/%u/%u/%u/%u",
                     ebx, g_ebx, esi, g_esi, edi, g_edi, ebp, g_ebp, mxcsr, g_mxcsr,
                     ebx != g_ebx, esi != g_esi, edi != g_edi, ebp != g_ebp, mxcsr != g_mxcsr);
            void_log("[native-ports-detail] len guest=%u produced=%u capacity=%u failed=%u buffer first=%u differences=%u below=%u tail=%u input=%u head=%02X%02X%02X%02X",
                     length ? MEM32(length) : 0, produced, size, length && MEM32(length) != produced,
                     first, differences, below, tail, input_size,
                     input_head[0], input_head[1], input_head[2], input_head[3]);
            if (differences) {
                uint32_t start = first > 8u ? first - 8u : 0;
                uint32_t count = size - start < 16u ? size - start : 16u;
                char guest_hex[33], native_hex[33];
                for (uint32_t i = 0; i < count; ++i) {
                    snprintf(guest_hex + i * 2u, 3, "%02X", MEM8(out + start + i));
                    snprintf(native_hex + i * 2u, 3, "%02X", ((const uint8_t *)expected)[start + i]);
                }
                void_log("[native-ports-detail] buffer offset=%u bytes=%u guest=%s native=%s",
                         start, count, guest_hex, native_hex);
            }
        }
    } else {
        if (size) memcpy(GPTR(out), expected, size);
        if (length) MEM32(length) = produced;
        g_eax = result;
        g_esp = stack + pop;
    }
    ++ports_stats[id].calls;
    if (bad) ++ports_stats[id].mismatches;
    uint64_t now = void_perf_now_ns();
    if (ports_stats[id].calls == 1u || (bad && ports_stats[id].mismatches == 1u) ||
        now - ports_stats[id].last_log >= 30000000000ull) {
        ports_stats[id].last_log = now;
        void_log("[native-ports] %s calls=%llu mismatches=%llu", ports_names[id],
                 (unsigned long long)ports_stats[id].calls,
                 (unsigned long long)ports_stats[id].mismatches);
    }
    return 1;
}

int void_bs2_native_port_finish_abi(unsigned id, void_fn lifted, uint32_t result,
                               uint32_t out, uint32_t size, const void *expected,
                               uint32_t length, uint32_t produced, uint32_t pop)
{
    /* The default path publishes the ABI result without diagnostic work. */
    if (__builtin_expect(ports_modes[id] == 1, 1)) {
        if (size) memcpy(GPTR(out), expected, size);
        if (length) MEM32(length) = produced;
        g_eax = result;
        g_esp += pop;
        return 1;
    }
    return ports_finish_verify(id, lifted, result, out, size, expected,
                               length, produced, pop);
}

int void_bs2_native_port_finish(unsigned id, void_fn lifted, uint32_t result,
    uint32_t out, uint32_t size, const void *expected, uint32_t length, uint32_t produced)
{
    return void_bs2_native_port_finish_abi(id, lifted, result, out, size, expected,
                                         length, produced, 4u);
}

/* memory.c range_access walks all covered pages. Native mode deliberately
 * follows lifted MEM8/MEM32 fault semantics for unmapped/protected pointers;
 * checking metadata cannot protect against a concurrent decommit anyway.
 * Wrap/size and frame-alias guards preserve lifted stack-write semantics. */
static int checksum_range(uint32_t address, uint32_t size, uint32_t stack, int mode)
{
    /* Lifted pushes must not overwrite data before it is read. */
    return size <= 64u * 1024u * 1024u && (uint64_t)address + size <= 0x100000000ull &&
           (!size || ((mode == 1 || void_vm_readable(address, size)) &&
            ((uint64_t)address + size <= stack - 64u || (uint64_t)stack + 16u <= address)));
}

static uint32_t ue_crc_byte(uint32_t crc, uint32_t byte)
{
    /* GCRCTable may be uninitialised or changed: use its runtime contents. */
    return (crc << 8) ^ MEM32(0x11854298u + 4u * ((crc >> 24) ^ byte));
}

int void_bs2_checksum_leaf(uint32_t va)
{
    unsigned id;
    void_fn lifted;
    switch (va) {
    case 0x10C73730u: id = BS2_PORT_CRC32; lifted = sub_10C73730; break;
    case 0x10C71150u: id = BS2_PORT_ADLER32; lifted = sub_10C71150; break;
    case 0x10CEA750u: id = BS2_PORT_MEMCRC; lifted = sub_10CEA750; break;
    case 0x10CEB140u: id = BS2_PORT_STRCRC; lifted = sub_10CEB140; break;
    case 0x10CEB1C0u: id = BS2_PORT_STRCRC_CAPS; lifted = sub_10CEB1C0; break;
    default: return 0;
    }
    int mode = void_bs2_native_port_mode(id);
    uint32_t stack = g_esp;
    if (!mode || stack < 64u || stack > UINT32_MAX - 16u || (mode == 2 && !void_vm_readable(stack, 16u))) return 0;
    uint32_t result, flag_k = FK_TEST, flag_a = 0, flag_b = 0;
    uint32_t scratch_ecx = g_ecx, scratch_edx = g_edx;
    if (id == BS2_PORT_CRC32 || id == BS2_PORT_ADLER32) {
        uint32_t seed = ARG(0), data = ARG(1), size = ARG(2);
        /* 1.2.3's Adler len==1 path dereferences buf BEFORE its NULL check.
         * Noncanonical seeds stay lifted rather than assume modern reductions. */
        if (id == BS2_PORT_ADLER32 && ((!data && size == 1u) ||
            (data && ((seed & 0xFFFFu) >= 65521u || (seed >> 16) >= 65521u)))) return 0;
        if (data && !checksum_range(data, size, stack, mode)) return 0;
        const Bytef *buffer = data ? (const Bytef *)GPTR(data) : NULL;
        result = id == BS2_PORT_CRC32 ? (uint32_t)crc32(seed, buffer, size) :
                                       (uint32_t)adler32(seed, buffer, size);
        if (id == BS2_PORT_ADLER32) flag_a = flag_b = data ? result : 0;
        else if (data) {
            uint32_t prefix = (4u - (data & 3u)) & 3u;
            if (prefix > size) prefix = size;
            if ((size - prefix) & 3u) {
                flag_k = FK_CMP; flag_a = flag_b = 1;
            }
            scratch_ecx = data + size;
        } else scratch_ecx = 0;
    } else {
        if (!checksum_range(0x11854298u, 1024u, stack, mode)) return 0;
        uint32_t data = ARG(0), size = 0, crc = UINT32_MAX;
        if (id == BS2_PORT_MEMCRC) {
            uint32_t len = ARG(1);
            size = (int32_t)len > 0 ? len : 0;
            if (!checksum_range(data, size, stack, mode)) return 0;
            crc = ~ARG(2);
            for (uint32_t i = 0; i < size; ++i) crc = ue_crc_byte(crc, MEM8(data + i));
            scratch_ecx = size; scratch_edx = len;
            if (size) { flag_k = FK_CMP; flag_a = flag_b = size; }
            else flag_a = flag_b = len;
        } else {
            /* Check each page once, including a possible unaligned UTF16 word
             * spanning pages. Bound scans; unusual/aliased strings stay lifted. */
            uint32_t checked = 0, last = 0;
            for (;;) {
                if (size >= 32u * 1024u * 1024u || (uint64_t)data + size + 2u > UINT32_MAX) return 0;
                if (mode == 2 && size + 2u > checked) {
                    uint32_t end = ((data + size) | 4095u) + 1u;
                    uint32_t span = end - data;
                    if (span < size + 2u) span += 4096u;
                    if (!checksum_range(data, span, stack, mode)) return 0;
                    checked = span;
                }
                uint32_t ch = MEM16(data + size);
                if (!ch) break;
                if (id == BS2_PORT_STRCRC_CAPS && ch >= 'a' && ch <= 'z') ch -= 32u;
                crc = ue_crc_byte(crc, ch & 255u);
                crc = ue_crc_byte(crc, ch >> 8);
                last = ch; size += 2u;
            }
            uint32_t count = size / 2u;
            if (count) { flag_k = FK_CMP; flag_a = flag_b = count; }
            scratch_ecx = id == BS2_PORT_STRCRC ? count : (count ? last : g_ecx & 0xFFFF0000u);
            scratch_edx = id == BS2_PORT_STRCRC ? (count ? last : data + 2u) : count;
        }
        result = ~crc;
    }
    int handled = void_bs2_native_port_finish(id, lifted, result, 0, 0, NULL, 0, 0);
    if (mode == 1) {
        g_ecx = scratch_ecx; g_edx = scratch_edx;
        g_flag_k = flag_k; g_flag_a = flag_a; g_flag_b = flag_b; g_flag_cf = 0;
    }
    return handled;
}
