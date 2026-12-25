/* The actual BS2 adapter with a bounded guest-memory stand-in. */
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "host.h"
#include "bioshock_flash_aspect.c"

uint8_t guest[0x100000];
static char line[1024];
static int trace_enabled, trace_begins, trace_marks;
int void_bs2_pause_trace_enabled(void) { return trace_enabled; }
void void_bs2_pause_trace_begin(void) { ++trace_begins; }
void void_bs2_pause_trace_mark(unsigned event) { if (event == 1) ++trace_marks; }
int void_vm_readable(uint32_t address, uint32_t size)
{ return address >= 0x10000u && (uint64_t)address + size <= sizeof guest; }
void void_log(const char *fmt, ...)
{
    va_list args; va_start(args, fmt); vsnprintf(line, sizeof line, fmt, args); va_end(args);
}
static void path(uint32_t address, const char *text)
{
    size_t n = strlen(text);
    for (size_t i = 0; i <= n; ++i) MEM16(address + (uint32_t)i * 2) = (unsigned char)text[i];
}
int main(void)
{
    unsetenv("BIOSHOCK_FLASH_FILL"); assert(void_bs2_flash_fill_enabled());
    setenv("BIOSHOCK_FLASH_FILL", "0", 1); assert(!void_bs2_flash_fill_enabled());
    setenv("BIOSHOCK_FLASH_FILL", "1", 1); assert(void_bs2_flash_fill_enabled());
    setenv("BIOSHOCK_FLASH_FILL", "00", 1); assert(void_bs2_flash_fill_enabled());
    const uint32_t movie = 0x11000, root = 0x12000, def = 0x13000, name = 0x14000;
    MEM32(movie + 0x44) = name; MEM32(movie + 0x48) = 10;
    path(name, "HUDPC.swf"); MEM32(movie + 288) = root; MEM32(root + 8) = def;
    MEM8(movie + 116) = 1; MEM32(movie + 104) = 1600; MEM32(movie + 108) = 1000;
    MEMF(def + 116) = 1; MEMF(def + 120) = 1.129f; MEMF(def + 124) = 0; MEMF(def + 128) = -776;
    void_bs2_flash_setup_log(movie, 1600, 1000, 1);
    assert(strstr(line, "name=\"HUDPC.swf\" flag=1 viewport=1600x1000"));
    assert(strstr(line, "scale=(1,1.129) offset=(0,-38.8) SetRes=(1600,1000) branch=wide-special"));
    MEM16(name + 2) = '\n';
    void_bs2_flash_setup_log(movie, 1600, 1000, 2);
    assert(strstr(line, "name=\"H?DPC.swf\"")); assert(strstr(line, "branch=wide-fill"));
    MEM32(movie + 0x48) = 0xFFFFFFFFu;
    void_bs2_flash_setup_log(movie, 1600, 1000, 0);
    assert(strstr(line, "name=\"<unknown>\""));
    trace_enabled = 1; MEM32(movie + 0x48) = 12; path(name, "PausePC.swf");
    void_bs2_pause_trace_flash_begin(movie); assert(trace_begins == 1);
    void_bs2_flash_setup_log(movie, 1600, 1000, 0); assert(trace_marks == 1);
    trace_enabled = 0; void_bs2_pause_trace_flash_begin(movie); assert(trace_begins == 1);
    MEM32(root + 8) = 0xFFFFFFF0u;
    void_bs2_flash_setup_log(movie, 1600, 1000, 3);
    assert(strstr(line, "scale=(nan,nan)"));
    puts("BS2 Flash adapter host tests passed");
    return 0;
}
