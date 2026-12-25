/* The parts of the host that threads.c calls, as small as the waits allow. */
#include <stdarg.h>
VOID_HIDDEN ptrdiff_t g_mem_base;
VOID_HIDDEN uint32_t g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi, g_fs_base, g_cur_func, g_backedges;
VOID_HIDDEN uint32_t g_icall_trace[ICALL_TRACE_SIZE], g_icall_from[ICALL_TRACE_SIZE], g_icall_trace_idx, g_icall_count;
VOID_HIDDEN void (*recomp_yield_hook)(void);
VOID_HIDDEN void (*recomp_spin_hook)(void);
static int t_verbose;
int void_verbose;
void void_log(const char *format, ...) { if (!t_verbose) return; va_list a; va_start(a, format); vfprintf(stderr, format, a); va_end(a); fputc('\n', stderr); }
_Noreturn void void_fatal(const char *format, ...) { va_list a; va_start(a, format); vfprintf(stderr, format, a); va_end(a); fputc('\n', stderr); fflush(stderr); _exit(3); }
void void_lift_trap(uint32_t va, const char *why) { void_fatal("trap %08X %s", va, why); }
void void_regs_save(void_regs *r)
{
    r->eax = g_eax; r->ecx = g_ecx; r->edx = g_edx; r->ebx = g_ebx; r->esp = g_esp; r->ebp = g_ebp; r->esi = g_esi; r->edi = g_edi;
    r->fs = g_fs_base; r->cur = g_cur_func;
}
void void_regs_load(const void_regs *r)
{
    g_eax = r->eax; g_ecx = r->ecx; g_edx = r->edx; g_ebx = r->ebx; g_esp = r->esp; g_ebp = r->ebp; g_esi = r->esi; g_edi = r->edi;
    g_fs_base = r->fs; g_cur_func = r->cur;
}
const char *void_thunk_name(uint32_t va) { (void)va; return NULL; }
void void_eh_reset_thread(void) {}
uint32_t void_errno_to_win32(int e) { return (uint32_t)e; }
uint32_t void_module_exe_base(void) { return 0x400000u; }
uint32_t void_process_heap(void) { return 0x500000u; }
int void_vm_readable(uint32_t at, uint32_t n) { (void)at; (void)n; return 1; }
int void_vm_writable(uint32_t at, uint32_t n) { (void)at; (void)n; return 1; }
char *void_astr_utf8(uint32_t at) { (void)at; return NULL; }       /* no names in this test */
char *void_wstr_utf8(uint32_t at) { (void)at; return NULL; }
/* 256 MiB of guest memory, 16 KiB a stack; it is enough for the threads of one run */
static uint32_t guest_next = 0x100000u;
uint32_t void_galloc(uint32_t n)
{
    uint32_t at = __atomic_fetch_add(&guest_next, (n + 0xFFFu) & ~0xFFFu, __ATOMIC_SEQ_CST);
    if (at + n > (1u << 28)) void_fatal("the test has no guest memory left");
    return at;
}
uint32_t void_vm_alloc(uint32_t at, uint32_t n, uint32_t type, uint32_t protect)
{
    (void)at; (void)type; (void)protect;
    if (n <= 0x4000u) return void_galloc(n);
    return void_galloc(0x4000u) + 0x4000u - n;                      /* a stack: only its top is there */
}
static void host_init(void) { }
