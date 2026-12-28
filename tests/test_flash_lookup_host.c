/* Synthetic guest memory. Stub the two callees so we can force full hash collisions. */
#undef NDEBUG
#include <assert.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { OWNER = 0x100, KEY = 0x200, BASE = 0x1000, HEAD = BASE + 8 + 28 * 3,
       LAST = BASE + 8 + 28 * 15, STACK = 0x3000, HASH = 0x123 };
static uint32_t memory[4096], hole, fault;
static jmp_buf bad_read;
static int swap_table, reports, hops;
static char log_line[256];
static int void_vm_readable(uint32_t p, uint32_t n)
{
    return p && (uint64_t)p + n <= sizeof memory && !(p <= hole && p + n > hole);
}
uint32_t void_vm_user_top(void) { return 0x7ffe0000; }
static void void_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(log_line, sizeof log_line, fmt, ap);
    va_end(ap);
    ++reports;
}
static uint32_t *word(uint32_t p)
{
    if (!void_vm_readable(p, 4)) {
        fault = p;
        longjmp(bad_read, 1);
    }
    assert(!(p & 3));
    return memory + p / 4;
}
#define MEM32(p) (*word(p))
#define MEM8(p) (((unsigned char *)memory)[p])
#define VOID_HOST_H
#include "../android/host/bioshock_flash_lookup.c"

static uint32_t eax, ebx, ecx, edx, esi, edi, esp, ebp;
#define RECOMP_REGS_LOCALS
#define RECOMP_ENTER(pc)
#define RECOMP_REGS_OUT()
#define RECOMP_FLAGS_OUT()
#define RECOMP_FLAGS_IN()
#define PUSH32(s, v) do { (s) -= 4; MEM32(s) = (v); } while (0)
#define POP32_VAL(s) (MEM32(((s) += 4) - 4))
#define LO8(x) ((uint8_t)(x))
#define SET_LO8(x, v) ((x) = ((x) & ~255u) | (v))
#define FK_NARROW(k, n) (k)
enum { FK_NONE, FK_CMP, FK_TEST, FK_ADD };
#define CMP_B(a, b) ((a) < (b))
#define CMP_EQ(a, b) ((a) == (b))
#define CMP_NE(a, b) ((a) != (b))
#define TEST_Z(a, b) (!((a) & (b)))
#define RECOMP_CALL(fn) fn()
#define RECOMP_BACKEDGE() do { assert(++hops <= 16); if (swap_table) MEM32(OWNER) = 0x2000; } while (0)
static void sub_10D70AA0(void) { eax = HASH; }
static void sub_10DA5900(void) { eax = MEM8(MEM32(esp)) != MEM8(MEM32(esp + 4)); }
#include "lookup.inc"

static unsigned inserts, updates;
static void sub_10D7E090(void) { ++inserts; esp += 8; }
static void sub_10D727C0(void) { ++updates; esp += 4; }
static void write_result(uint32_t result)
{
    uint32_t _flag_a, _flag_b, _flag_k, _cf;
    esp = STACK;
    edi = OWNER;
    ebp = STACK - 128;
    eax = result;
#include "writer.inc"
L_10D80536:
    assert(esp == STACK);
}


static void setup(void)
{
    memset(memory, 0, sizeof memory);
    hole = swap_table = 0;
    MEM32(OWNER) = BASE;
    MEM32(BASE) = 2;
    MEM32(BASE + 4) = 15;
    MEM32(HEAD) = 15;
    MEM32(HEAD + 4) = HASH;
    MEM32(LAST) = UINT32_MAX;
    MEM32(LAST + 4) = HASH;
    MEM8(KEY) = MEM8(HEAD + 8) = MEM8(LAST + 8) = 2;
    MEM8(KEY + 1) = MEM8(LAST + 9) = 'a';
    MEM8(HEAD + 9) = 'b';
}
static void check(void (*lookup)(void), uint32_t expected, const char *why)
{
    esp = STACK;
    ecx = OWNER;
    ebx = esi = edi = ebp = 42;
    MEM32(esp + 4) = KEY;
    hops = 0;
    log_line[0] = 0;
    lookup();
    assert(eax == expected && esp == STACK + 8);
    assert(ebx == 42 && esi == 42 && edi == 42 && ebp == 42);
    assert(why ? strstr(log_line, why) != NULL : !log_line[0]);
}
int main(void)
{
    void (*versions[])(void) = {baseline, sub_10D7C850};
    for (unsigned i = 0; i < 2; ++i) {
        setup();
        check(versions[i], 15, NULL);
        MEM32(HEAD + 4) += 16;
        check(versions[i], 15, NULL);
        MEM8(KEY + 1) = 'c';
        check(versions[i], UINT32_MAX, NULL);
        MEM32(HEAD + 4) = HASH;
        MEM8(KEY + 1) = 'b';
        check(versions[i], 3, NULL);
        MEM32(HEAD + 4)++;
        check(versions[i], UINT32_MAX, NULL);
        MEM32(HEAD) = UINT32_MAX - 1;
        check(versions[i], UINT32_MAX, NULL);
        MEM32(OWNER) = 0;
        check(versions[i], UINT32_MAX, NULL);
    }
    setup();
    MEM32(HEAD) = 0x2099ada7u; /* Synthetic index chosen to reproduce the fault VA. */
    if (!setjmp(bad_read)) {
        check(baseline, UINT32_MAX, NULL);
        assert(0);
    }
    assert(fault == 0x90cf0e50u);
    check(sub_10D7C850, UINT32_MAX - 1, "index out of range");
    MEM32(HEAD) = 0x4000000fu; /* Wraps to a readable, matching slot. */
    check(sub_10D7C850, UINT32_MAX - 1, "index out of range");
    setup();
    swap_table = 1;
    check(sub_10D7C850, UINT32_MAX - 1, "table replaced");
    setup();
    hole = LAST + 4;
    check(sub_10D7C850, UINT32_MAX - 1, "slot unreadable");
    setup();
    MEM32(LAST) = UINT32_MAX - 1;
    check(sub_10D7C850, UINT32_MAX - 1, "empty link");
    setup();
    MEM32(LAST + 4)++;
    check(sub_10D7C850, UINT32_MAX - 1, "wrong bucket");
    setup();
    MEM32(LAST) = 3;
    MEM8(KEY + 1) = 'c';
    check(sub_10D7C850, UINT32_MAX - 1, "cycle");
    setup();
    MEM32(BASE + 4) = 0x8000000fu;
    check(sub_10D7C850, UINT32_MAX - 1, NULL);
    setup();
    hole = HEAD + 4;
    check(sub_10D7C850, UINT32_MAX - 1, NULL);
    hole = OWNER;
    check(sub_10D7C850, UINT32_MAX - 1, NULL);
    hole = BASE + 4;
    check(sub_10D7C850, UINT32_MAX - 1, NULL);
    setup();
    MEM32(HEAD) = 19;
    check(sub_10D7C850, UINT32_MAX - 1, "index out of range");
    check(sub_10D7C850, UINT32_MAX - 1, NULL);
    assert(reports == 8);
    write_result(eax);
    assert(!updates && !inserts);
    write_result(UINT32_MAX);
    assert(!updates && inserts == 1);
    write_result(3);
    assert(updates == 1 && inserts == 1);
    puts("PASS: baseline VA 90cf0e50, valid chains, corrupt links, handoff, bounded diagnostics");
}
