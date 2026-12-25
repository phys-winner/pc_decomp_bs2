/* The machine lock of host/threads.c (compiled in unchanged): guest threads that enter, leave, yield and block, an urgent audio producer, and a
 * lender. Checked: one owner at a time, the guest registers survive every hand-over, turns are served in ticket order, unsynchronised guest data
 * is never torn, nobody sleeps for ever (the runner reports a deadlock), and nothing is left behind.
 * BIOSHOCK_MACHINE_HANDOVER=0 / 1.  Usage: test_machine_handover seed rounds */
#include "../android/host/threads.c"
#include <stdio.h>
#include <stdlib.h>

void void_log(const char *format, ...) { (void)format; }
_Noreturn void void_fatal(const char *format, ...) { va_list a; va_start(a, format); vfprintf(stderr, format, a); va_end(a); fputc('\n', stderr); exit(3); }
void void_regs_save(void_regs *r) { r->eax = g_eax; r->ecx = g_ecx; r->esp = g_esp; r->esi = g_esi; }
void void_regs_load(const void_regs *r) { g_eax = r->eax; g_ecx = r->ecx; g_esp = r->esp; g_esi = r->esi; }
const char *void_thunk_name(uint32_t va) { (void)va; return NULL; }

enum { WORKERS = 6 };
static uint32_t owner, counter, shadow, rounds, loans_seen, turns, yields_done;
static uint64_t last_serving;
static uint32_t seed0;
#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "thread %u: ", t_self ? t_self->id : 0); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); exit(1); } } while (0)
static uint32_t rnd(uint32_t *s) { *s = *s * 1664525u + 1013904223u; return *s >> 8; }

static void pattern(uint32_t *s) { g_eax = rnd(s); g_ecx = g_eax * 3u; g_esp = t_self->id * 0x10001u; g_esi = g_eax ^ g_esp; }
static void took(const char *where, int borrowed)
{
    CHECK(owner == 0 || borrowed, "%s: thread %u is inside too", where, owner);
    CHECK(t_machine_owned && machine_holder == t_self->id, "%s: not the holder (%u)", where, machine_holder);
    CHECK(g_esp == t_self->id * 0x10001u && g_ecx == g_eax * 3u && g_esi == (g_eax ^ g_esp), "%s: registers of another thread", where);
    if (!borrowed) {
        CHECK(ticket_serving >= last_serving, "%s: turn %llu after %llu", where, (unsigned long long)ticket_serving, (unsigned long long)last_serving);
        last_serving = ticket_serving;
        owner = t_self->id;
    }
    ++turns;
}
static void leaves(int borrowed) { if (!borrowed) owner = 0; }
static void work(uint32_t *s)
{
    CHECK(counter == shadow, "torn data %u %u", counter, shadow);
    ++counter;
    for (uint32_t k = rnd(s) % 4u; k; --k) __asm__ volatile("yield");      /* the runner may switch here */
    ++shadow;
}
static void short_nap(uint32_t *s) { struct timespec d = { 0, (long)(rnd(s) % 300u) * 1000L }; nanosleep(&d, NULL); }

static void become(uint32_t id)
{
    t_self = calloc(1, sizeof *t_self);
    cond_init_monotonic(&t_self->machine_cond);          /* the clock of its timed wait */
    t_self->id = id;
}
static void *worker(void *arg)
{
    const uint32_t me = (uint32_t)(uintptr_t)arg;
    uint32_t s = seed0 * 7919u + me;
    become(0x100u + 4u * me);
    t_self->regs.esp = t_self->id * 0x10001u; t_self->regs.esi = t_self->regs.esp;       /* eax = ecx = 0 */
    const int urgent = me == 0 || me == 2, lender = me == 1;   /* two, as the feeder and the mixer of FMOD */
    void_machine_urgent(urgent);
    for (uint32_t r = 0; r < rounds; ++r) {
        void_machine_enter();
        took("enter", t_borrowing);
        pattern(&s);
        for (uint32_t k = rnd(&s) % 6u; k; --k) {
            work(&s);
            switch (rnd(&s) % (lender ? 4u : 3u)) {
            case 0: {
                leaves(t_borrowing);
                const uint32_t before = owner;
                if (yield_reason(MACHINE_BACKEDGE)) { took("yield", t_borrowing); ++yields_done; } else if (!t_borrowing) { CHECK(owner == before, "ran beside"); owner = t_self->id; }
                break;
            }
            case 1:
                leaves(t_borrowing);
                void_blocking_begin();
                if (rnd(&s) & 1u) short_nap(&s);
                void_blocking_end();
                took("block", t_borrowing);
                break;
            case 3: {
                const uint32_t loans = machine_loans;
                void_machine_lend_begin();
                short_nap(&s);
                void_machine_lend_end();
                CHECK(owner == t_self->id && machine_holder == t_self->id, "the loan did not come back");
                CHECK(g_esp == t_self->id * 0x10001u && g_ecx == g_eax * 3u && g_esi == (g_eax ^ g_esp), "registers after a loan");
                loans_seen += machine_loans - loans;
                break;
            }
            default: break;
            }
        }
        leaves(t_borrowing);
        void_machine_leave();
        if (rnd(&s) % 3u == 0) short_nap(&s);
    }
    return NULL;
}

int main(int argc, char **argv)
{
    seed0 = argc > 1 ? (uint32_t)atoi(argv[1]) : 1; rounds = argc > 2 ? (uint32_t)atoi(argv[2]) : 200;
    pthread_t t[WORKERS];
    for (uintptr_t i = 0; i < WORKERS; ++i) pthread_create(&t[i], NULL, worker, (void *)i);
    for (int i = 0; i < WORKERS; ++i) pthread_join(t[i], NULL);
    if (machine_waiters || ticket_next != ticket_serving || loan_state != LOAN_NONE || parked_ticket || machine_wake || owner || audio_waiting) {
        fprintf(stderr, "left behind: waiters %p, tickets %llu / %llu, loan %d, parked %llu\n", (void *)machine_waiters, (unsigned long long)ticket_next, (unsigned long long)ticket_serving, loan_state, (unsigned long long)parked_ticket);
        return 1;
    }
    printf("mode %d: %u turns, %u by a yield, %u loans, %u works, all served in order\n", handover_direct(), turns, yields_done, loans_seen, counter);
    return counter != shadow;
}
