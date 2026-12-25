/* The aim assist switches of the touch look and of the pad (android/host/bioshock_aim_bs2.h) in the made-up guest of test_bs2_touch_observe.c: when the game's
 * flags are held, that they go back to the game's own values, and that nothing is written to an object that is not the one it knows. */
#define main observe_main
#include "test_bs2_touch_observe.c"
#undef main
static int pad_present, finger = 1, mouse_last, busy = 1;
int void_input_touch_busy(void) { return busy; }
int void_input_pad_present(void) { return pad_present; }
int void_input_hide_menu_cursor(void) { return finger; }
int void_input_mouse_last(void) { return mouse_last; }
static unsigned loads;
unsigned void_bs2_loading_screens(void) { return loads; }
#include "bioshock_aim_bs2.h"

enum { INPUT_FIELD = 0x878, SOFT_AT = 0x1CC, STICKY_AT = 0x170, AUTO_AT = 0x94, LOCK_AT = 0x8D8 };
static uint32_t cls_input, field_soft, hero, controls;
static int failed, checks;
static void expect(int line, const char *what, int soft, int sticky, int autoaim, int active)
{
    void_bs2_aim_tick(input[0]);
    int got[4] = {(MEM32(controls + SOFT_AT) & 4) != 0, (MEM32(controls + STICKY_AT) & 2) != 0, (MEM32(controls + AUTO_AT) & 1) != 0, void_bioshock_touch_aim_active()};
    ++checks;
    if (got[0] != soft || got[1] != sticky || got[2] != autoaim || got[3] != active) {
        printf("line %d, %s: soft %d sticky %d auto %d active %d, expected %d %d %d %d\n", line, what, got[0], got[1], got[2], got[3], soft, sticky, autoaim, active);
        ++failed;
    }
    /* the neighbours in the same words belong to the game */
    if ((MEM32(controls + SOFT_AT) & ~4u) != 3 || (MEM32(controls + STICKY_AT) & ~2u) != 4 || (MEM32(controls + AUTO_AT) & ~1u) != 2) {
        printf("line %d, %s: another flag changed\n", line, what);
        ++failed;
    }
}
#define EXPECT(...) expect(__LINE__, __VA_ARGS__)
static void truth(int line, const char *what, int value) { ++checks; if (!value) { printf("line %d: %s\n", line, what); ++failed; } }
#define TRUE(what, value) truth(__LINE__, what, value)
static uint32_t new_controls(void)
{
    uint32_t at = object(cls_input, "GamepadPlayerInput0", 0x260, 1);
    MEM32(at + SOFT_AT) = 3; MEM32(at + STICKY_AT) = 4; MEM32(at + AUTO_AT) = 3;
    return at;
}
/* The game made a new object at the address of the old one: the flags of its class, and AutoAim as the player's options have it. */
static void reborn(int soft, int sticky, int number)
{
    MEM32(controls + SOFT_AT) = 3 | (soft ? 4 : 0); MEM32(controls + STICKY_AT) = 4 | (sticky ? 2 : 0); MEM32(controls + AUTO_AT) = 3;
    MEM32(controls + 0x20) += number;
}
int main(void)
{
    seed_state = 0x9E3779B97F4A7C15ull;
    trace = fopen("NUL", "wb");
    world();
    uint32_t pc = MEM32(cls_player + 0x38);
    add_field(pc, "PlayerInput", "ObjectProperty", INPUT_FIELD, 0); add_field(pc, "SoftLockTarget", "ObjectProperty", LOCK_AT, 0);
    uint32_t base = new_class("PlayerInput", 0, 0);
    cls_input = new_class("GamepadPlayerInput", base, 0);
    field_soft = add_field(cls_input, "SoftLockOn", "BoolProperty", SOFT_AT, 4);
    add_field(cls_input, "StickyTargetOn", "BoolProperty", STICKY_AT, 2); add_field(cls_input, "AutoAim", "BoolProperty", AUTO_AT, 1);
    hero = object(cls_player, "Player", 0x900, 1);
    MEM32(hero + PAWN) = pawn[0]; MEM32(view[0] + ACTOR) = MEM32(view[0] + 0x40) = hero; MEM32(input[0] + 0x688) = view[0];
    MEM32(hero + INPUT_FIELD) = controls = new_controls();

    EXPECT("before the first settings", 0, 0, 1, 0);

    /* A pad alone, with a profile that says nothing about it: the default. The touch switch is off and no finger was used. */
    finger = 0; pad_present = 1; EXPECT("a pad: soft lock by default", 1, 1, 1, 0);
    MEM32(hero + LOCK_AT) = held[0]; EXPECT("a target", 1, 1, 1, 0);
    TRUE("the target of the pad stays", MEM32(hero + LOCK_AT) == held[0]);
    mouse_last = 1; EXPECT("the mouse beside the pad: no assist", 0, 0, 1, 0);
    TRUE("the target is dropped for the mouse", MEM32(hero + LOCK_AT) == 0);
    mouse_last = 0; EXPECT("the pad again", 1, 1, 1, 0);
    void_bioshock_pad_aim(0); EXPECT("the switch off", 0, 0, 0, 0);
    mouse_last = 1; EXPECT("off with the mouse", 0, 0, 0, 0);
    mouse_last = 0; void_bioshock_pad_aim(1); EXPECT("the switch on again", 1, 1, 1, 0);
    MEM32(controls + AUTO_AT) ^= 1; EXPECT("Auto Aim off in the game: it stays off", 1, 1, 0, 0);
    MEM32(controls + AUTO_AT) ^= 1; EXPECT("Auto Aim on", 1, 1, 1, 0);
    MEM32(stacks[0]) = name("PauseUIActive"); EXPECT("a menu", 0, 0, 1, 0);
    MEM32(stacks[0]) = name("Default"); EXPECT("play", 1, 1, 1, 0);
    MEMF(pawn[0] + HEALTH) = 0; EXPECT("dead", 0, 0, 1, 0);
    MEMF(pawn[0] + HEALTH) = 50; EXPECT("alive", 1, 1, 1, 0);
    pad_present = 0; EXPECT("unplugged, the touch switch is off", 0, 0, 1, 0);
    mouse_last = 1; EXPECT("the mouse alone", 0, 0, 1, 0);
    mouse_last = 0; finger = 1;

    void_bioshock_touch_aim(1);
    EXPECT("touch on", 1, 1, 1, 1);
    EXPECT("again", 1, 1, 1, 1);
    MEM32(hero + LOCK_AT) = held[0];
    busy = 0; EXPECT("no finger on the screen: no sticky target", 1, 0, 1, 1);
    TRUE("the lock of the last shot stays", MEM32(hero + LOCK_AT) == held[0]);
    pad_present = 1; EXPECT("a pad at rest keeps it", 1, 1, 1, 0);
    pad_present = 0; busy = 1; EXPECT("a finger again", 1, 1, 1, 1);
    MEM32(hero + LOCK_AT) = 0;
    void_bioshock_touch_aim(0);
    EXPECT("touch off", 0, 0, 1, 0);
    void_bioshock_touch_aim(1);
    EXPECT("on again", 1, 1, 1, 1);
    finger = 0; MEM32(hero + LOCK_AT) = held[0];
    EXPECT("the mouse moved", 0, 0, 1, 0);
    TRUE("the old lock is dropped", MEM32(hero + LOCK_AT) == 0);
    finger = 1;
    EXPECT("the finger is back", 1, 1, 1, 1);
    static const char *const blocked[] = {"PauseUIActive", "NullInput", "MovementOnly", "HackingUIActive"}; /* ContainerUIActive is play: the look works beside the loot window */
    for (int i = 0; i < 4; ++i) {
        MEM32(stacks[0]) = name(blocked[i]); EXPECT(blocked[i], 0, 0, 1, 0);
        MEM32(stacks[0]) = name("Default"); EXPECT("play", 1, 1, 1, 1);
    }
    MEMF(pawn[0] + HEALTH) = 0; EXPECT("dead", 0, 0, 1, 0);
    MEMF(pawn[0] + HEALTH) = 50; EXPECT("alive", 1, 1, 1, 1);
    MEM32(hero + PAWN) = 0; EXPECT("no pawn", 0, 0, 1, 0);
    MEM32(hero + PAWN) = pawn[0]; EXPECT("a pawn", 1, 1, 1, 1);

    pad_present = 1; EXPECT("a pad: its own switch, on by default", 1, 1, 1, 0);
    void_bioshock_pad_aim(0); EXPECT("pad switched off", 0, 0, 0, 0);
    pad_present = 0; EXPECT("back to touch", 1, 1, 1, 1);
    pad_present = 1; EXPECT("and to the pad", 0, 0, 0, 0);
    MEM32(controls + AUTO_AT) ^= 1; EXPECT("ToggleAutoAim in the game's menu", 0, 0, 0, 0);
    void_bioshock_pad_aim(1); EXPECT("the player's new choice comes back", 1, 1, 0, 0);
    pad_present = 0; EXPECT("Auto Aim off in the game: flags held, not active", 1, 1, 0, 0);
    MEM32(controls + AUTO_AT) ^= 1; EXPECT("Auto Aim on", 1, 1, 1, 1);

    /* The game's own values are on (a pad configuration): they stay. */
    void_bioshock_touch_aim(0); EXPECT("off", 0, 0, 1, 0);
    MEM32(controls + SOFT_AT) |= 4; MEM32(controls + STICKY_AT) |= 2; MEM32(hero + LOCK_AT) = held[0];
    void_bioshock_touch_aim(1); EXPECT("on over on", 1, 1, 1, 1);
    pad_present = 1; EXPECT("the pad keeps them", 1, 1, 1, 0);
    TRUE("a lock of the pad stays", MEM32(hero + LOCK_AT) == held[0]);
    pad_present = 0; EXPECT("touch", 1, 1, 1, 1);

    /* Loading: no player for a while, then a new object. The old one is not written any more. */
    uint32_t old = controls;
    MEM32(view[0] + 0x40) = 0; void_bs2_aim_tick(input[0]);
    TRUE("no player: not active", !void_bioshock_touch_aim_active());
    MEM32(old + SOFT_AT) = 0xAAAAAAAAu;
    MEM32(view[0] + 0x40) = hero; MEM32(hero + INPUT_FIELD) = controls = new_controls();
    EXPECT("a new input object", 1, 1, 1, 1);
    void_bioshock_touch_aim(0); EXPECT("its own values", 0, 0, 1, 0);
    TRUE("the old object is not touched", MEM32(old + SOFT_AT) == 0xAAAAAAAAu);

    /* A new object at the address of the old one. Its flags are the game's, whatever we had written there; how it shows: the number of its name, the
     * loading screen, a tick without a player, another player, or nothing but the flags. */
    for (int sign = 0; sign < 5; ++sign) {
        static const char *const text[] = {"new number", "loading screen", "no player", "another player", "only the flags"};
        uint32_t hero2 = sign == 3 ? object(cls_player, "Player", 0x900, 1) : hero;
        void_bioshock_touch_aim(1); EXPECT(text[sign], 1, 1, 1, 1);
        for (int pad_off = 0; pad_off < 2; ++pad_off) {
            if (pad_off && sign == 4) break; /* AutoAim alone looks like ToggleAutoAim, see above */
            if (pad_off) { pad_present = 1; void_bioshock_pad_aim(0); EXPECT("the pad switched off", 0, 0, 0, 0); }
            if (sign == 1) ++loads;
            if (sign == 2) { MEM32(view[0] + 0x40) = 0; void_bs2_aim_tick(input[0]); MEM32(view[0] + 0x40) = hero; }
            if (sign == 3) {
                uint32_t now = pad_off ? hero : hero2;
                MEM32(now + PAWN) = pawn[0]; MEM32(now + INPUT_FIELD) = controls; MEM32(view[0] + ACTOR) = MEM32(view[0] + 0x40) = now;
            }
            reborn(0, 0, sign == 0);
            if (pad_off) EXPECT("still off", 0, 0, 0, 0); else EXPECT("held again", 1, 1, 1, 1);
            void_bioshock_touch_aim(0); void_bioshock_pad_aim(1); EXPECT(text[sign], pad_off, pad_off, 1, 0);
            pad_present = 0; void_bioshock_touch_aim(1); EXPECT(text[sign], 1, 1, 1, 1);
        }
    }
    reborn(1, 1, 1); EXPECT("a new object that has them on", 1, 1, 1, 1);
    void_bioshock_touch_aim(0); EXPECT("keeps them", 1, 1, 1, 0);
    reborn(0, 0, 1); EXPECT("off again", 0, 0, 1, 0);

    /* The same object after each of these: what stands in its flags is our own and is never taken for the game's. */
    void_bioshock_touch_aim(1); EXPECT("held", 1, 1, 1, 1);
    MEM32(view[0] + 0x40) = 0; void_bs2_aim_tick(input[0]); MEM32(view[0] + 0x40) = hero; ++loads;
    void_bioshock_touch_aim(0); EXPECT("back after a while without a player and a saving screen", 0, 0, 1, 0);
    void_bioshock_touch_aim(1); EXPECT("held", 1, 1, 1, 1);
    uint32_t first = controls;
    for (int i = 0; i < 3; ++i) { /* others in between: the first one still has our values in it */
        MEM32(hero + INPUT_FIELD) = controls = new_controls(); EXPECT("another object", 1, 1, 1, 1);
    }
    MEM32(hero + INPUT_FIELD) = controls = first; EXPECT("the first one again", 1, 1, 1, 1);
    void_bioshock_touch_aim(0); EXPECT("its own values", 0, 0, 1, 0);
    pad_present = 1; void_bioshock_pad_aim(0); EXPECT("pad off", 0, 0, 0, 0);
    ++loads; EXPECT("a saving screen", 0, 0, 0, 0);
    void_bioshock_pad_aim(1); EXPECT("AutoAim is on as before", 1, 1, 1, 0);
    pad_present = 0; EXPECT("the game's own values", 0, 0, 1, 0);

    /* Metadata that disagrees with the code, and another class. */
    void_bioshock_touch_aim(1);
    uint32_t other = new_class("GamepadPlayerInputPS3", cls_input, 0), foreign = new_class("PlayerInputX", base, 0);
    add_field(other, "SoftLockOn", "BoolProperty", SOFT_AT, 8);
    MEM32(controls + 0x24) = other; EXPECT("another mask", 0, 0, 1, 0);
    MEM32(controls + 0x24) = foreign; EXPECT("another class", 0, 0, 1, 0);
    MEM32(controls + 0x24) = cls_input; EXPECT("the right one", 1, 1, 1, 1);
    page_of[controls >> 12] = 1; MEM32(controls + SOFT_AT) &= ~4u; void_bs2_aim_tick(input[0]);
    TRUE("a read-only page is not written", !(MEM32(controls + SOFT_AT) & 4) && !void_bioshock_touch_aim_active());
    printf("touch aim: %s (%d checks)\n", failed ? "FAILED" : "ok", checks);
    return failed != 0;
}
