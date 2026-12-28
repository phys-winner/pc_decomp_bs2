/* Execute the original and patched lifted loop. Model only its guest callees. */
#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { FS_BASE = 0x100, MANAGER = 0x200, FILES = 0x300, READER = 0x400, ALLOC = 0x500,
       CONFIG = 0x600, RESULT = 0x700, OUTPUT = 0x800, NAMES = 0x1000, TEXT = 0x1800,
       TAG = 0x2000, TITLE = 0x2004, HEAP = 0x3000, STACK = 0xf000, MAX_SLOTS = 48 };
enum { LIST = 1, OPEN, CLOSE, DELETE_READER, ALLOCATE };
static uint32_t mem[0x10000 / 4];
static uint32_t *word(uint32_t p) {
    if (p == 0x1183F604) p = 0x104;
    if (p == 0x1183F5F0) p = 0x108;
    assert(p && !(p & 3) && p < sizeof mem);
    return &mem[p / 4];
}
#define MEM32(p) (*word(p))
#define MEM16(p) (((uint16_t *)mem)[(p) / 2])
#define MEM8(p) (((uint8_t *)mem)[p])
static uint32_t eax, ebx, ecx, edx, esi, edi, esp, ebp;
#define RECOMP_REGS_LOCALS
#define RECOMP_ENTER(pc)
#define RECOMP_REGS_OUT()
#define RECOMP_FLAGS_OUT()
#define RECOMP_FLAGS_IN()
#define RECOMP_BACKEDGE()
#define PUSH32(s,v) do { (s) -= 4; MEM32(s) = (v); } while (0)
#define POP32_VAL(s) (MEM32(((s) += 4) - 4))
#define LO16(x) ((uint16_t)(x))
#define FK_NARROW(k,n) (k)
enum { FK_NONE, FK_CMP, FK_TEST, FK_ADD };
#define CMP_B(a,b) ((a) < (b))
#define CMP_EQ(a,b) ((a) == (b))
#define CMP_NE(a,b) ((a) != (b))
#define CMP_L(a,b) ((int32_t)(a) < (int32_t)(b))
#define CMP_LE(a,b) ((int32_t)(a) <= (int32_t)(b))
#define RECOMP_CALL(fn) fn()
#define RECOMP_ICALL(fn) dispatch(fn)

static unsigned slots, slot, attempts[MAX_SLOTS], opened, closed, destroyed, strings, arrays, logs;
static uint64_t unavailable, temporary;
void void_log(const char *fmt, ...) { assert(strstr(fmt, "[save-list]")); ++logs; }
static void sub_11119000(void) { esp -= eax; }
static void sub_10925BD0(void) { assert(0); }
static void sub_1092DCD0(void) { assert(0); }
static void sub_10D11BB0(void) {
    if (MEM32(esp + 4) == 0x1145D96C) MEM32(MEM32(esp)) = MEM32(esp + 12);
}
static void sub_1092FCF0(void) {
    assert(MEM32(esp) == READER && opened == closed + 1);
    uint32_t out = MEM32(esp + 4);
    MEM32(out) = out == ebp - 0x38 ? TAG : TITLE;
    MEM32(out + 4) = 2;
}
static void sub_10912180(void) {
    assert(ecx == RESULT && MEM32(esp) == 1 && MEM32(esp + 4) == 4);
    eax = MEM32(RESULT + 4)++;
    esp += 8;
}
static void sub_109143C0(void) {
    assert(opened == destroyed && MEM32(ecx) == (strings % 2 ? TAG : TITLE));
    ++strings;
}
static void sub_1092AFB0(void) { assert(MEM32(ecx) == NAMES); ++arrays; }
static void dispatch(uint32_t call) {
    switch (call) {
    case LIST:
        assert(ecx == FILES);
        MEM32(MEM32(esp)) = NAMES;
        MEM32(MEM32(esp) + 4) = slots;
        esp += 20;
        break;
    case OPEN:
        assert(ecx == FILES && !MEM32(esp + 4) && !MEM32(esp + 8));
        slot = (MEM32(MEM32(esp)) - TEXT) / 4;
        assert(slot < slots && slot == MEM32(ebp - 0x20));
        assert(++attempts[slot] <= 2 && opened == destroyed);
        eax = READER;
        if (((unavailable | (attempts[slot] == 1 ? temporary : 0)) >> slot) & 1) eax = 0;
        else { ++opened; MEM32(TAG) = slot + 1; MEM32(TITLE) = slot + 101; }
        esp += 12;
        break;
    case ALLOCATE:
        assert(ecx == ALLOC && MEM32(esp) == 514 && MEM32(esp + 4) == 8);
        eax = HEAP + slot * 520;
        esp += 8;
        break;
    case CLOSE:
        assert(ecx == READER && ++closed == opened);
        break;
    case DELETE_READER:
        assert(ecx == READER && MEM32(esp) == 1 && ++destroyed == closed);
        esp += 4;
        break;
    default: assert(0);
    }
}
#include "save_list.inc"

static void run(void (*enumerate)(void), unsigned count, uint64_t failed, uint64_t retry) {
    memset(mem, 0, sizeof mem);
    memset(attempts, 0, sizeof attempts);
    opened = closed = destroyed = strings = arrays = logs = 0;
    slots = count; unavailable = failed; temporary = retry;
    MEM32(FS_BASE) = 19;
    MEM32(0x1183F604) = CONFIG;
    MEM32(0x1183F5F0) = ALLOC;
    MEM32(MANAGER + 0x58) = FILES;
    MEM32(FILES) = FILES + 4;
    MEM32(FILES + 4 + 56) = LIST;
    MEM32(FILES + 4 + 12) = OPEN;
    MEM32(READER) = READER + 4;
    MEM32(READER + 4 + 100) = CLOSE;
    MEM32(READER + 4) = DELETE_READER;
    MEM32(ALLOC) = ALLOC + 4;
    MEM32(ALLOC + 4 + 8) = ALLOCATE;
    for (unsigned i = 0; i < slots; ++i) {
        MEM32(NAMES + 12 * i) = TEXT + 4 * i;
        MEM32(NAMES + 12 * i + 4) = 2;
    }
    MEM32(RESULT) = OUTPUT;
    esp = STACK; MEM32(esp + 4) = RESULT;
    ecx = MANAGER; ebp = 10; esi = 20; edi = 30; ebx = 40;
    enumerate();
    assert(esp == STACK + 8 && ebp == 10 && esi == 20 && edi == 30 && ebx == 40 && MEM32(FS_BASE) == 19);
    assert(arrays == 1 && opened == closed && closed == destroyed && strings == opened * 2);
    if (enumerate == baseline) {
        assert(eax == 1627 && opened == 1 && attempts[1] == 1 && attempts[2] == 0);
        return;
    }
    unsigned valid = 0;
    for (unsigned i = 0; i < count; ++i) {
        assert(attempts[i] == 1 + (((failed | retry) >> i) & 1));
        if ((failed >> i) & 1) continue;
        uint32_t record = MEM32(OUTPUT + valid++ * 4);
        assert(MEM16(record) == i + 1 && MEM16(record + 256) == i + 101);
    }
    assert(valid == opened && valid == MEM32(RESULT + 4));
    assert(eax == (count && !valid ? 1627 : 0));
    assert((logs != 0) == (failed != 0));
}
int main(void) {
    run(baseline, 3, 2, 0);
    run(sub_10933700, 0, 0, 0);
    run(sub_10933700, 1, 0, 1);
    run(sub_10933700, 3, 7, 0);
    run(sub_10933700, 3, 2, 0);
    run(sub_10933700, 4, 9, 6);
    run(sub_10933700, MAX_SLOTS, 0, 0);
    run(sub_10933700, MAX_SLOTS, 0x800000000003ULL, 0x10010);
    puts("PASS BS2 save list: original 1627, retries, partial/all failures, ordering, stack and destructors");
}
