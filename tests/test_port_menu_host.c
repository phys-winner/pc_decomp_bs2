/* Hit test, drag capture and request bridge of the port's settings page. test_port_menu.py generates menu_capture.inc (from
 * input.c), settings.inc (from bioshock_settings.c) and expected.inc (from the constants of patch_native_settings.py). */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "touch_menu_state.h"
static float menu_min_raw_height = 48;
#include "menu_capture.inc"

static uint8_t memory[1 << 20];
static uint32_t heap = 0x40000, g_esp, g_eax;
#define GPTR(a) (memory + (a))
#define MEM8(a) memory[a]
#define MEM32(a) (*(uint32_t *)(memory + (a)))
typedef void (*void_fn)(void);
typedef struct { uint32_t eax, esp; } void_regs;
static void void_regs_save(void_regs *r) { r->eax = g_eax; r->esp = g_esp; }
static void void_regs_load(const void_regs *r) { g_eax = r->eax; g_esp = r->esp; }
static int void_vm_readable(uint32_t a, uint32_t n) { return a >= 0x10000 && a + n <= sizeof memory; }
static int live;
static uint32_t void_gstrdup(const char *s) { uint32_t a = heap; strcpy((char *)GPTR(a), s); heap += (uint32_t)strlen(s) + 1; ++live; return a; }
static void void_gfree(uint32_t a) { (void)a; --live; }
static char calls[4096];
static uint32_t void_call_guest(uint32_t va, int n, const uint32_t *a, int pops)
{
    assert(va == 0x10D857A0u && n == 5 && !pops && a[0] == 0x20000 && !strcmp((char *)GPTR(a[1]), "PortSet") && !strcmp((char *)GPTR(a[2]), "%s,%s"));
    snprintf(calls + strlen(calls), sizeof calls - strlen(calls), "%s=%s;", (char *)GPTR(a[3]), (char *)GPTR(a[4]));
    g_eax = 77; g_esp = 3;
    return 0;
}
static int originals, registered;
static void original(void) { ++originals; g_esp += 4; }
static void_fn hook;
static void_fn void_dispatch_find(uint32_t va) { return va == 0x10A1E7A0u ? original : NULL; }
static void void_dispatch_add(uint32_t va, void_fn fn) { assert(va == 0x10A1E7A0u); hook = fn; ++registered; }
#define void_log(...) ((void)0)
int void_machine_is_owned(void) { return 1; }
#define syscall(x) 1L
#include "settings.inc"
static const char *reply; static char asked[256];
int void_android_port_setting(const char *key, const char *value, char *out, size_t cap)
{
    assert(!strcmp(key, "portMenu")); strcpy(asked, value);
    if (!reply) return EINVAL;
    assert(strlen(reply) < cap); strcpy(out, reply);
    return 0;
}
static void command(const char *name, const char *args)
{
    calls[0] = asked[0] = 0;
    g_esp = 0x30000; g_eax = 5;
    MEM32(0x20000) = 0x114EC82Cu;
    MEM32(g_esp + 4) = 0x20000; MEM32(g_esp + 8) = 0x31000; MEM32(g_esp + 12) = 0x32000;
    strcpy((char *)GPTR(0x31000), name); strcpy((char *)GPTR(0x32000), args);
    hook();
    assert(g_esp == 0x30004 && !live);
}

static const struct { int count, target; float x, y, w, h; } expected[] = {
#include "expected.inc"
};
#ifdef NDEBUG
#error the asserts are the test
#endif
int main(void)
{
    /* geometry of the movie = geometry of the touch code */
    for (unsigned i = 0; i < sizeof expected / sizeof *expected; ++i) {
        float r[4];
        assert(port_menu_target(PORT_MENU_LAYOUT(expected[i].count, 0), expected[i].target, r) == 1);
        assert(fabsf((r[0] + r[2]) / 2 - expected[i].x) < .01f && fabsf((r[1] + r[3]) / 2 - expected[i].y) < .01f);
        assert(fabsf(r[2] - r[0] - expected[i].w) < .01f && fabsf(r[3] - r[1] - expected[i].h) < .01f);
    }
    float r[4];
    assert(!port_menu_target(PORT_MENU_LAYOUT(7, 0), 7, r) && !port_menu_target(0, 0, r) && !port_menu_target(PORT_MENU_LAYOUT(13, 0), 0, r));

    /* a 2400x1080 screen: stage 1280x720 on the whole surface */
    void_tap_sample tap = {.movie = 9, .width = 2400, .height = 1080, .stage_scale = {1280.f / 2400, 720.f / 1080}};
    void_menu_sample menu = {.movie = 9, .frame = 25, .pause = 1, .clear = 1, .port_layout = PORT_MENU_LAYOUT(11, 0x003)};
#define RAWX(s) ((int)((s) * 2400 / 1280))
#define RAWY(s) ((int)((s) * 1080 / 720))
    assert(void_menu_hit(&tap, &menu, RAWX(412), RAWY(212), 48) == -1);       /* row 0: slider */
    assert(void_menu_hit(&tap, &menu, RAWX(412), RAWY(212 + 122), 48) == 0);  /* row 2: switch */
    assert(void_menu_hit(&tap, &menu, RAWX(633), RAWY(676), 48) == 0);        /* Back: an ordinary tap, no Escape key */
    menu_capture(&tap, &menu, RAWX(500), RAWY(273));
    assert(menu_contact.active && menu_contact.slider == 1 && menu_contact.target_x == RAWX(500));
    assert(menu_contact.left >= RAWX(190) && menu_contact.right <= RAWX(634) + 1 && menu_contact.left < menu_contact.right);
    menu_capture(&tap, &menu, RAWX(870), RAWY(212));                          /* row 6: switch, no capture */
    assert(menu_contact.slider == -1 && menu_contact.target_x == RAWX(870));
    menu_capture(&tap, &menu, RAWX(641), RAWY(176));                          /* just below tab 2 */
    assert(menu_contact.slider == -1 && menu_contact.target_y < RAWY(174) + 1);
    menu_capture(&tap, &menu, RAWX(633), RAWY(698));                          /* just below Back */
    assert(menu_contact.slider == -1 && menu_contact.target_y < RAWY(693));
    menu_capture(&tap, &menu, RAWX(1200), RAWY(450));                         /* far from everything */
    assert(menu_contact.slider == -1 && menu_contact.target_x == RAWX(1200) && menu_contact.target_y == RAWY(450));
    menu.frame = 9;                                                           /* the original page keeps its tables */
    menu_capture(&tap, &menu, RAWX(800), RAWY(310));
    assert(menu_contact.slider >= 0 && void_menu_hit(&tap, &menu, RAWX(800), RAWY(310), 48) == -1);
    assert(void_menu_hit(&tap, &menu, RAWX(412), RAWY(212), 48) == 0);

    void_bioshock_settings_register();
    assert(registered == 1);
    reply = "language\trus\nactionName1\tEVE-\xD0\xB3\nempty\t\n";
    command("PortSettings", "open=1");
    assert(!strcmp(asked, "open=1") && !strcmp(calls, "language=rus;actionName1=EVE-\xD0\xB3;empty=;") && !g_eax && !originals);
    command("PortSettings", "layout=11|1029");
    assert(void_port_menu_layout == PORT_MENU_LAYOUT(11, 1029) && !asked[0] && !calls[0]);
    command("PortSettings", "layout=99|1"); assert(!void_port_menu_layout);
    command("PortSettings", "layout=3|x"); assert(!void_port_menu_layout);
    command("PortSettings", "layout=0|0"); assert(!void_port_menu_layout);
    reply = NULL; command("PortSettings", "bad=1"); assert(!calls[0] && !originals);
    reply = ""; command("PortSettings", "resetLayout=1"); assert(!calls[0] && !strcmp(asked, "resetLayout=1"));
    command("PortSettings", "x=\xD0\xB3"); assert(!asked[0]);
    command("ResumeSelected", ""); assert(originals == 1 && !asked[0]);
    command("RunConsoleCommandWithAVeryLongName", "a"); assert(originals == 2);
    puts("port menu touch and request bridge: ok");
    return 0;
}
