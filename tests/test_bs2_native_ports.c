/* Host harness for the actual adapters, copied next to a minimal host.h by
 * test_bs2_native_ports.py. No game/device runtime is required. */
#include <assert.h>
#include <stdarg.h>
#include "host.h"
#include "bioshock_checksums.c"
/* Model Android zlib's vector stores beyond total_out within avail_out. */
static int inflate_with_tail_store(z_streamp stream, int flush);
#define inflate inflate_with_tail_store
#include "bioshock_inflate.c"
#undef inflate
static int inflate_with_tail_store(z_streamp stream, int flush)
{
    int result = inflate(stream, flush);
    if (result == Z_STREAM_END && stream->avail_out) {
        uint32_t count = stream->avail_out < 8u ? stream->avail_out : 8u;
        memset(stream->next_out, 0x5A, count);
    }
    return result;
}

uint8_t guest[0x12000000u];
uint32_t g_eax, g_ecx, g_edx, g_esp, g_ebx, g_esi, g_edi, g_ebp, g_mxcsr;
uint32_t g_flag_k, g_flag_a, g_flag_b, g_flag_cf;
static uint64_t ticks = 1;
static unsigned corrupt, details, summaries, loans;
static uint32_t random_state = 0xC0FFEEu;
enum { STACK = 0x800000, DATA = 0x10000, OUT = 0x400000, LENGTH = 0x700000 };

static uint32_t random_word(void)
{
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state;
}

int void_vm_readable(uint32_t address, uint32_t size)
{
    return address >= 4096u && (uint64_t)address + size <= sizeof guest;
}
int void_vm_writable(uint32_t address, uint32_t size) { return void_vm_readable(address, size); }
uint64_t void_perf_now_ns(void) { return ticks; }
void void_blocking_begin(void) { ++loans; }
void void_blocking_end(void) { assert(loans); --loans; }
void void_log(const char *fmt, ...)
{
    char line[256];
    va_list ap;
    va_start(ap, fmt); vsnprintf(line, sizeof line, fmt, ap); va_end(ap);
    if (strstr(line, " mismatch ")) ++details;
    if (strstr(line, " calls=")) {
        unsigned long long calls, mismatches;
        char name[32];
        assert(sscanf(line, "[native-ports] %31s calls=%llu mismatches=%llu",
                      name, &calls, &mismatches) == 3);
        ++summaries;
    }
}

static uint32_t ref_crc(uint32_t seed, uint32_t data, uint32_t size)
{
    if (!data) return 0;
    uint32_t crc = ~seed;
    for (uint32_t i = 0; i < size; ++i) {
        crc ^= MEM8(data + i);
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xEDB88320u : 0u);
    }
    return ~crc;
}

static uint32_t ref_adler(uint32_t seed, uint32_t data, uint32_t size)
{
    if (!data) return 1;
    uint32_t a = seed & 65535u, b = seed >> 16;
    for (uint32_t i = 0; i < size; ++i) {
        a = (a + MEM8(data + i)) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}

static uint32_t ref_ue(uint32_t seed, uint32_t data, uint32_t size, int string, int caps)
{
    uint32_t crc = ~seed;
    for (uint32_t i = 0; i < size; i += string ? 2u : 1u) {
        uint32_t ch = string ? MEM16(data + i) : MEM8(data + i);
        if (caps && ch >= 97u && ch <= 122u) ch -= 32u;
        for (unsigned j = 0; j < (string ? 2u : 1u); ++j) {
            uint32_t index = ((crc >> 24) ^ (ch & 255u)) & 255u;
            crc = (crc << 8) ^ MEM32(0x11854298u + index * 4u);
            ch >>= 8;
        }
    }
    return ~crc;
}

static void damage(void)
{
    switch (corrupt) {
    case 1: g_eax ^= 1u; break;
    case 2: MEM8(OUT) ^= 1u; break;
    case 3: MEM32(LENGTH) ^= 1u; break;
    case 4: g_esp += 4u; break;
    case 5: g_ebx ^= 1u; break;
    case 6: g_esi ^= 1u; break;
    case 7: g_edi ^= 1u; break;
    case 8: g_ebp ^= 1u; break;
    case 9: g_mxcsr ^= 1u; break;
    case 10: MEM8(OUT + 20000u) ^= 1u; break;
    }
}

void sub_10C73730(void)
{
    assert(!void_bs2_checksum_leaf(0x10C73730u));
    g_eax = ref_crc(ARG(0), ARG(1), ARG(2)); g_esp += 4u; damage();
}
void sub_10C71150(void)
{
    assert(!void_bs2_checksum_leaf(0x10C71150u));
    g_eax = ref_adler(ARG(0), ARG(1), ARG(2)); g_esp += 4u; damage();
}
void sub_10CEA750(void)
{
    assert(!void_bs2_checksum_leaf(0x10CEA750u));
    uint32_t size = (int32_t)ARG(1) > 0 ? ARG(1) : 0;
    g_eax = ref_ue(ARG(2), ARG(0), size, 0, 0); g_esp += 4u; damage();
}
static void lifted_string(uint32_t va)
{
    assert(!void_bs2_checksum_leaf(va));
    uint32_t size = 0;
    while (MEM16(ARG(0) + size)) size += 2u;
    g_eax = ref_ue(0, ARG(0), size, 1, va == 0x10CEB1C0u); g_esp += 4u; damage();
}
void sub_10CEB140(void) { lifted_string(0x10CEB140u); }
void sub_10CEB1C0(void) { lifted_string(0x10CEB1C0u); }
void sub_10C6D500(void)
{
    assert(!void_bioshock_uncompress());
    uLongf size = MEM32(ARG(1));
    g_eax = (uint32_t)uncompress(GPTR(ARG(0)), &size, GPTR(ARG(2)), ARG(3));
    if (!g_eax) MEM32(ARG(1)) = (uint32_t)size;
    g_esp += 4u; damage();
}

static void setup(uint32_t a, uint32_t b, uint32_t c)
{
    g_esp = STACK;
    g_eax = 0xAAAAAAAAu; g_ecx = 0xBBBBBBBBu; g_edx = 0xCCCCCCCCu;
    g_ebx = 0x11111111u; g_esi = 0x22222222u; g_edi = 0x33333333u; g_ebp = 0x44444444u;
    g_mxcsr = 0x1F80u;
    MEM32(STACK) = 0x12345678u;
    ARG(0) = a; ARG(1) = b; ARG(2) = c;
}
static void saved(void)
{
    assert(g_esp == STACK + 4u && g_ebx == 0x11111111u && g_esi == 0x22222222u &&
           g_edi == 0x33333333u && g_ebp == 0x44444444u && g_mxcsr == 0x1F80u);
}
static void set_mode(int mode)
{
    char env[4]; snprintf(env, sizeof env, "%d", mode);
    setenv("BIOSHOCK_NATIVE_PORTS", env, 1); ports_mode = -1;
}
static void test_checksums(void)
{
    for (unsigned i = 0; i < 400; ++i) {
        uint32_t size = i < 40u ? i : random_word() % 16000u;
        uint32_t data = DATA + (i & 15u), seed = random_word();
        for (uint32_t j = 0; j < size; ++j) MEM8(data + j) = (uint8_t)random_word();
        setup(seed, data, size);
        assert(void_bs2_checksum_leaf(0x10C73730u));
        assert(g_eax == ref_crc(seed, data, size)); saved();
        seed = (random_word() % 65521u) << 16 | (random_word() % 65521u);
        setup(seed, data, size);
        assert(void_bs2_checksum_leaf(0x10C71150u));
        assert(g_eax == ref_adler(seed, data, size)); saved();
        seed = random_word();
        setup(data, size, seed);
        assert(void_bs2_checksum_leaf(0x10CEA750u));
        assert(g_eax == ref_ue(seed, data, size, 0, 0)); saved();
    }
    for (uint32_t size = 0; size < 4u; ++size) {
        setup(0xFFFFFFFFu, 0, size);
        assert(void_bs2_checksum_leaf(0x10C73730u) && g_eax == 0); saved();
        setup(0xFFFFFFFFu, 0, size);
        if (size == 1u) assert(!void_bs2_checksum_leaf(0x10C71150u) && g_esp == STACK);
        else { assert(void_bs2_checksum_leaf(0x10C71150u) && g_eax == 1); saved(); }
    }
    setup(0xFFFFFFFFu, DATA, 0);
    assert(!void_bs2_checksum_leaf(0x10C71150u));
    setup(STACK - 8u, 16u, 0); assert(!void_bs2_checksum_leaf(0x10CEA750u));
    setup(0xFFFFFF00u, 512u, 0); assert(!void_bs2_checksum_leaf(0x10CEA750u));
    for (unsigned i = 0; i < 2; ++i) {
        setup(0xFFFFFFFFu, i ? 0x80000000u : 0u, 0xFEDCBA98u);
        assert(void_bs2_checksum_leaf(0x10CEA750u) && g_eax == 0xFEDCBA98u); saved();
    }
    /* Incremental zlib results, including Adler's 5552-byte block boundary. */
    setup(0, DATA, 5552); assert(void_bs2_checksum_leaf(0x10C73730u)); uint32_t crc = g_eax;
    setup(crc, DATA + 5552, 1000); assert(void_bs2_checksum_leaf(0x10C73730u));
    assert(g_eax == ref_crc(0, DATA, 6552));
    setup(1, DATA, 5552); assert(void_bs2_checksum_leaf(0x10C71150u)); uint32_t adler = g_eax;
    setup(adler, DATA + 5552, 1000); assert(void_bs2_checksum_leaf(0x10C71150u));
    assert(g_eax == ref_adler(1, DATA, 6552));
}

static void test_strings(void)
{
    for (unsigned i = 0; i < 120; ++i) {
        uint32_t data = DATA + (i & 1u), size = (i ? random_word() % 512u : 0) * 2u;
        for (uint32_t j = 0; j < size; j += 2u)
            MEM16(data + j) = (uint16_t)(1u + random_word() % 65535u);
        if (size >= 10u) {
            MEM16(data) = 'a'; MEM16(data + 2) = 'z'; MEM16(data + 4) = 0xD800u;
            MEM16(data + 6) = 0xDC00u; MEM16(data + 8) = 0x00E9u;
        }
        MEM16(data + size) = 0;
        for (unsigned caps = 0; caps < 2; ++caps) {
            setup(data, 0, 0);
            assert(void_bs2_checksum_leaf(caps ? 0x10CEB1C0u : 0x10CEB140u));
            assert(g_eax == ref_ue(0, data, size, 1, caps)); saved();
        }
    }
}

static void inflate_setup(void)
{
    uLongf packed = 65536u;
    for (uint32_t i = 0; i < 20000; ++i) MEM8(DATA + i) = (uint8_t)(i * i);
    assert(compress2(GPTR(DATA + 65536u), &packed, GPTR(DATA), 20000u, 6) == Z_OK);
    memset(GPTR(OUT), 0xA5, 21000u);
    MEM32(LENGTH) = 21000u; MEM32(0x1183F5F0u) = DATA;
    setup(OUT, LENGTH, DATA + 65536u);
    ARG(3) = (uint32_t)packed; ARG(4) = 0x10CEC400u; ARG(5) = 0x10CEC430u;
}
static void test_inflate(void)
{
    inflate_setup(); assert(void_bioshock_uncompress()); saved();
    assert(!memcmp(GPTR(OUT), GPTR(DATA), 20000u) && MEM32(LENGTH) == 20000u);
    for (unsigned i = 20000; i < 21000; ++i) assert(MEM8(OUT + i) == 0xA5);
    inflate_setup(); ARG(4) = ARG(5) = 0; assert(void_bioshock_uncompress()); saved();
    inflate_setup(); MEM32(0x1183F5F0u) = 0; assert(!void_bioshock_uncompress());
    assert(g_esp == STACK && MEM32(LENGTH) == 21000u && MEM8(OUT) == 0xA5);
    inflate_setup(); ARG(4) = 0x1092A1D0u; assert(!void_bioshock_uncompress());
    inflate_setup(); ARG(5) = 0; assert(!void_bioshock_uncompress());
    inflate_setup(); ARG(0) = ARG(2); assert(!void_bioshock_uncompress());
    inflate_setup(); ARG(0) = STACK - 64u; assert(!void_bioshock_uncompress());
    inflate_setup(); MEM32(LENGTH) = 1; assert(!void_bioshock_uncompress());
    assert(g_esp == STACK && MEM32(LENGTH) == 1 && MEM8(OUT) == 0xA5);
    inflate_setup(); MEM8(ARG(2) + ARG(3) - 1u) ^= 1; assert(!void_bioshock_uncompress());
    assert(g_esp == STACK && MEM32(LENGTH) == 21000u && MEM8(OUT) == 0xA5 && !loans);
}

int main(void)
{
    /* Exercise arbitrary runtime table contents, including the zero table. */
    set_mode(1);
    for (unsigned pass = 0; pass < 3; ++pass) {
        for (unsigned i = 0; i < 256; ++i) {
            uint32_t entry = i << 24;
            for (unsigned j = 0; j < 8; ++j)
                entry = entry << 1 ^ ((entry & 0x80000000u) ? 0x04C11DB7u : 0u);
            MEM32(0x11854298u + i * 4u) = pass == 0 ? 0 : pass == 1 ? entry : random_word();
        }
        test_checksums(); test_strings();
    }
    test_inflate();
    set_mode(2); test_checksums(); test_strings(); test_inflate();
    for (unsigned i = 0; i < BS2_PORT_COUNT; ++i) assert(!ports_stats[i].mismatches);
    assert(summaries == BS2_PORT_COUNT); /* First call of every port is visible. */
    /* Each requested verify field independently triggers a mismatch. */
    for (corrupt = 1; corrupt <= 10; ++corrupt) {
        inflate_setup(); assert(void_bioshock_uncompress());
    }
    assert(ports_stats[BS2_PORT_INFLATE].mismatches == 10);
    for (corrupt = 1; corrupt < 31; ++corrupt) {
        setup(123u, DATA, 13u); assert(void_bs2_checksum_leaf(0x10C73730u));
    }
    /* Only EAX/ESP/saved-state corruption applies to the read-only leaf. */
    assert(ports_stats[BS2_PORT_CRC32].mismatches == 7);
    corrupt = 1;
    for (unsigned i = 0; i < 30; ++i) {
        setup(123u, DATA, 13u); assert(void_bs2_checksum_leaf(0x10C73730u));
    }
    assert(details == 30); /* 10 inflate + first 20 CRC mismatches */
    assert(summaries == BS2_PORT_COUNT + 2u); /* First mismatch of inflate/CRC. */
    unsigned previous_summaries = summaries;
    corrupt = 0; ticks += 31000000000ull;
    setup(1, DATA, 13); assert(void_bs2_checksum_leaf(0x10C73730u)); assert(summaries == previous_summaries + 1u);
    set_mode(0); setup(0, DATA, 3); assert(!void_bs2_checksum_leaf(0x10C73730u));
    assert(g_esp == STACK && g_eax == 0xAAAAAAAAu);
    inflate_setup(); assert(!void_bioshock_uncompress() && g_esp == STACK);
    unsetenv("BIOSHOCK_NATIVE_PORTS"); ports_mode = -1;
    setup(0, DATA, 3); assert(void_bs2_checksum_leaf(0x10C73730u)); saved();
    puts("PASS: native/verify/lifted/default modes, random checksums, runtime UE tables, UTF16, inflate guards, verify fields and logging");
    return 0;
}
