/* _vsnwprintf of the game's C library (msvcr80 10048C25) in native code. The engine reaches it only through its import slot 11446440
 * (10D0D080, 10D0D520, 10D0F540, 11119880). A level load builds the source text of its shaders with it, about 36 million characters, and the
 * original puts every one of them through three calls (10010485, 1000F0EB, 100123B6).
 * BIOSHOCK_WIDE_FORMAT: 0 = the original, 1 = native (default), 2 = both, compared; the original's result counts.
 * Native are %s %c %d %i %u %x %X %% with the flags - and 0, width, precision and l. Everything else goes to the original: other conversions
 * and sizes, *, null strings, a buffer that overlaps a text, the format, the arguments or the original's own frame, and the character FFFF
 * (its writer takes that for an error). What native code has written by then does not matter: nothing the original reads is in the buffer. */
#include "host.h"
#include <stdlib.h>
#include <string.h>

extern void sub_10048C25(void), sub_1000434C(void);

#define FRAME 0x1000u           /* more than the original uses below its caller's stack pointer */
#define GUEST_ERANGE 0x22u

typedef struct { uint32_t next; int left, zero, width, precision; uint32_t kind; } spec;

/* The conversion after a '%' at `at`. 0 = not one of ours. */
static int spec_read(uint32_t at, spec *s)
{
    memset(s, 0, sizeof *s);
    s->precision = -1;
    uint32_t c = MEM16(at);
    if (c == '%') { s->kind = c; s->next = at + 2; return 1; }
    for (;; c = MEM16(at += 2)) {
        if (c == '-') s->left = 1;
        else if (c == '0') s->zero = 1;
        else break;
    }
    for (; c >= '0' && c <= '9'; c = MEM16(at += 2))
        if ((s->width = s->width * 10 + (int)(c - '0')) > 4096) return 0;
    if (c == '.')
        for (s->precision = 0, c = MEM16(at += 2); c >= '0' && c <= '9'; c = MEM16(at += 2))
            if ((s->precision = s->precision * 10 + (int)(c - '0')) > 0x100000) return 0;
    if (c == 'l') c = MEM16(at += 2);
    s->kind = c;
    s->next = at + 2;
    return c == 's' || c == 'c' || c == 'd' || c == 'i' || c == 'u' || c == 'x' || c == 'X';
}

static int apart(uint32_t a, uint64_t a_size, uint32_t b, uint64_t b_size)
{
    return (uint64_t)a + a_size <= b || (uint64_t)b + b_size <= a;
}

/* Reads the whole format and the argument words, no strings. */
static int format_known(uint32_t stack, uint32_t out, uint32_t count, uint32_t format, uint32_t args)
{
    if (!out || !format || ((out | format) & 1) || count > 0x3FFFFFFFu || (uint64_t)out + count * 2ull > 0x100000000ull ||
        stack < FRAME || stack > UINT32_MAX - 64u || !apart(out, count * 2ull, stack - FRAME, FRAME + 20u)) return 0;
    uint32_t at = format, arg = args;
    for (uint32_t c; (c = MEM16(at)); ) {
        at += 2;
        if (c == 0xFFFFu) return 0;
        if (c != '%') continue;
        spec s;
        if (!spec_read(at, &s)) return 0;
        at = s.next;
        if (s.kind == '%') continue;
        const uint32_t value = MEM32(arg);
        arg += 4;
        if (s.kind == 'c' && (uint16_t)value == 0xFFFFu) return 0;
        if (s.kind == 's' && (!value || (value & 1) || (value < stack && value >= stack - FRAME))) return 0;
    }
    return apart(out, count * 2ull, format, (uint64_t)at + 2 - format) && apart(out, count * 2ull, args, (uint64_t)arg - args);
}

/* Characters before the terminator, at most `most`. Aligned reads of 8 bytes stay in the page of the character asked for. */
#define ANY_ZERO(v) (((v) - 0x0001000100010001ull) & ~(v) & 0x8000800080008000ull)
static uint32_t text_length(uint32_t at, uint32_t most, int *strange)
{
    uint32_t n = 0;
    while (n < most) {
        const uint32_t p = at + n * 2u;
        if (!(p & 7u) && most - n >= 4u) {
            uint64_t v;
            memcpy(&v, GPTR(p), 8);
            if (!ANY_ZERO(v) && !ANY_ZERO(~v)) { n += 4; continue; }
        }
        const uint16_t c = MEM16(p);
        if (!c) break;
        if (c == 0xFFFFu) *strange = 1;
        ++n;
    }
    return n;
}

typedef struct { uint8_t *to; uint32_t guest, count, n; int full, leave; } sink;
static uint32_t sink_room(sink *o, uint32_t n)
{
    if (o->full) return 0;
    if (n > o->count - o->n) { o->full = 1; n = o->count - o->n; }
    return n;
}
static void sink_text(sink *o, uint32_t from, uint32_t n)
{
    n = sink_room(o, n);
    uint8_t *to = o->to + (size_t)o->n * 2u;
    memcpy(to, GPTR(from), (size_t)n * 2u);
    o->n += n;
}
static void sink_fill(sink *o, uint16_t c, int n)
{
    if (n <= 0) return;
    const uint32_t room = sink_room(o, (uint32_t)n);
    for (uint32_t i = 0; i < room; ++i) memcpy(o->to + ((size_t)o->n + i) * 2u, &c, 2);
    o->n += room;
}
static void sink_ascii(sink *o, const char *text, uint32_t n)
{
    n = sink_room(o, n);
    for (uint32_t i = 0; i < n; ++i) { const uint16_t c = (uint8_t)text[i]; memcpy(o->to + ((size_t)o->n + i) * 2u, &c, 2); }
    o->n += n;
}

/* As the original, nothing is read any more once the buffer is full. */
static void format_run(sink *o, uint32_t at, uint32_t arg)
{
    while (!o->full) {
        uint32_t plain = at, c;
        while ((c = MEM16(at)) && c != '%') at += 2;
        if (at != plain) sink_text(o, plain, (at - plain) / 2u);
        if (!c || o->full) return;
        spec s;
        spec_read(at + 2, &s);
        at = s.next;
        if (s.kind == '%') { sink_fill(o, '%', 1); continue; }
        const uint32_t value = MEM32(arg);
        arg += 4;
        char digits[600];
        uint32_t n, start = sizeof digits;
        int minus = 0;
        if (s.kind == 's') n = text_length(value, s.precision < 0 ? 0x7FFFFFFFu : (uint32_t)s.precision, &o->leave);
        else if (s.kind == 'c') n = 1;
        else {
            uint32_t v = value;
            const uint32_t base = s.kind == 'x' || s.kind == 'X' ? 16u : 10u;
            if ((s.kind == 'd' || s.kind == 'i') && (int32_t)v < 0) { minus = 1; v = 0u - v; }
            int least = 1;
            if (s.precision >= 0) { s.zero = 0; least = s.precision > 512 ? 512 : s.precision; }
            for (; least > 0 || v; v /= base, --least) digits[--start] = (s.kind == 'X' ? "0123456789ABCDEF" : "0123456789abcdef")[v % base];
            n = sizeof digits - start;
        }
        if (s.kind == 's' && !apart(o->guest, o->count * 2ull, value, n * 2ull + 2u)) o->leave = 1;
        if (o->leave) return;
        const int pad = s.width - (int)n - minus;
        if (!s.left && !s.zero) sink_fill(o, ' ', pad);
        if (minus) sink_fill(o, '-', 1);
        if (!s.left && s.zero) sink_fill(o, '0', pad);
        if (s.kind == 's') sink_text(o, value, n);
        else if (s.kind == 'c') sink_fill(o, (uint16_t)value, 1);
        else sink_ascii(o, digits + start, n);
        if (s.left) sink_fill(o, ' ', pad);
    }
}

static int format_mode = -1, format_inner;
static struct { unsigned long long calls, left, different, uncompared, characters; } format_sum;

static uint32_t guest_errno(void)       /* _errno() of the game's C library: where this thread's errno is */
{
    g_esp -= 4;
    MEM32(g_esp) = 0;
    sub_1000434C();
    return g_eax;
}

static void format_line(void)
{
    void_log("[wide-format] mode %d: %llu calls, %llu characters, left to the original %llu, different %llu, not compared %llu", format_mode,
             format_sum.calls, format_sum.characters, format_sum.left, format_sum.different, format_sum.uncompared);
}

static int format_left(uint32_t format, uint32_t out, uint32_t count)
{
    if (++format_sum.left <= 20) void_log("[wide-format] left to the original: format %08X, buffer %08X, %u characters", format, out, count);
    return 0;
}

static int format_native(void)
{
    if (format_mode < 0) {
        const char *value = getenv("BIOSHOCK_WIDE_FORMAT");
        format_mode = value && *value >= '0' && *value <= '2' ? *value - '0' : 1;
    }
    if (!format_mode || format_inner) return 0;
    const uint32_t stack = g_esp, out = MEM32(stack + 4), count = MEM32(stack + 8), format = MEM32(stack + 12), args = MEM32(stack + 16);
    if (!(++format_sum.calls & (format_mode == 2 ? 0x3FFFu : 0x3FFFFu))) format_line();
    if (!format_known(stack, out, count, format, args)) return format_left(format, out, count);
    sink o = { GPTR(out), out, count, 0, 0, 0 };
    if (format_mode == 1) {
        format_run(&o, format, args);
        if (o.leave) return format_left(format, out, count);
        format_sum.characters += o.n;
        if (o.n < count) MEM16(out + o.n * 2u) = 0;
        else MEM32(guest_errno()) = GUEST_ERANGE;       /* no room for the terminator, or for more */
        g_eax = o.full ? UINT32_MAX : o.n;
        g_esp = stack + 4u;
        return 1;
    }
    /* Compared: into a copy of the buffer, then the original on the untouched one. */
    uint8_t *copy = count && count <= 0x100000u && void_vm_readable(out, count * 2u) ? malloc((size_t)count * 2u) : NULL;
    if (!copy) { ++format_sum.uncompared; return 0; }
    memcpy(copy, GPTR(out), (size_t)count * 2u);
    o.to = copy;
    format_run(&o, format, args);
    if (o.leave) { free(copy); return format_left(format, out, count); }
    format_sum.characters += o.n;
    if (o.n < count) memset(copy + (size_t)o.n * 2u, 0, 2);
    const uint32_t error_at = guest_errno(), want_error = o.n < count ? MEM32(error_at) : GUEST_ERANGE;
    g_esp = stack;
    format_inner = 1;
    sub_10048C25();
    format_inner = 0;
    const uint32_t want = o.full ? UINT32_MAX : o.n;
    if (g_eax != want || g_esp != stack + 4u || MEM32(error_at) != want_error || memcmp(copy, GPTR(out), (size_t)count * 2u)) {
        if (++format_sum.different <= 32)
            void_log("[wide-format] DIFFERENT: format %08X, %u characters of room: native %d, original %d, errno %u, original %u", format, count, (int)want, (int)g_eax, want_error, MEM32(error_at));
    }
    free(copy);
    return 1;
}

static void format_entry(void) { if (!format_native()) sub_10048C25(); }
void void_wide_format_init(void) { void_dispatch_add(0x10048C25u, format_entry); }
