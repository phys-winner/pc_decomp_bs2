/* The game's own aim assist for the touch look and for a physical pad, each with its switch. Called once per player-input tick by the owner
 * of the machine (void_bs2_touch_move); reads and writes three script flags of the live GamepadPlayerInput, no guest calls.
 *
 * The game always runs GamepadPlayerInput (DefUser.ini InputClass), also without a pad. PostPlayerPawnMovement -> UpdateLookStick
 * (10A97810) runs in every tick: UpdateTargets (10A965E0) finds PlayerController.AimTarget, then
 *   StickyTargetOn  StickyTargeting (10A950B0): slows the stick near the target; with the stick at rest it turns the view against
 *                   the player's own strafing, so that the target stays under the crosshair (10A943F0);
 *   SoftLockOn      SoftLock (10A93980): after a shot at the target (LockOn, 10EC9410) up to 1.5 s of pull towards it.
 * Both also ask AutoAim, the option "Auto Aim" of the game. The PC version ships with SoftLockOn and StickyTargetOn off. The results are
 * added to aTurn / aLookUp, beside the mouse, so the touch look stays a direct displacement; only the slowing has nothing to slow.
 *
 * Touch on: SoftLockOn held in normal play while a finger was the last pointer, StickyTargetOn only while a finger plays: an enemy that
 * pushes the player moves the pawn as well (10A943F0 asks only its velocity), and the view would turn with no finger on the screen. With a pad connected its own switch counts: on, both flags are
 * held in normal play unless the mouse was used last; off, all three flags are held off. The mouse has the game's own values, no assist. */
extern int void_input_pad_present(void);
extern int void_input_hide_menu_cursor(void); /* 1: a finger was used after the last physical pointer */
extern int void_input_touch_busy(void); /* 1: a finger holds the stick or a button, or turned the view a moment ago */
extern int void_input_mouse_last(void); /* 1: the physical mouse was used after the last finger and the last pad input */

enum { AIM_SOFT = 1, AIM_STICKY = 2, AIM_AUTO = 4, AIM_ALL = 7 };
/* Where the code named above reads the flags. Metadata that disagrees with it is not used. */
static const struct { const char *name; uint32_t offset, mask; } aim_flag[3] = {
    {"SoftLockOn", 0x1CC, 4}, {"StickyTargetOn", 0x170, 2}, {"AutoAim", 0x94, 1}};
#define AIM_LOCK_TARGET 0x8D8u /* PlayerController.SoftLockTarget */
static int aim_touch, aim_pad = 1, aim_ready; /* aim_ready: the touch look has its assist */
/* A player's input object: the address alone may belong to a new object after a load, its name number (PlayerInput = new(self) in every new
 * PlayerController) is another one then. saved: the game's values of the held flags. The last few objects are kept, so that one that comes
 * back still has its values: what stands in the flags may be our own. */
typedef struct { uint32_t object, cls, name, number; } aim_id;
typedef struct { aim_id id; uint32_t player; unsigned loads, held, saved, wrote; } aim_known;
static aim_known aim_slots[4], *aim_slot = aim_slots;
static int aim_lost; /* there was no player or no input object since the last write */

static unsigned aim_read(uint32_t object)
{
    unsigned flags = 0;
    for (unsigned i = 0; i < 3; ++i) if (MEM32(object + aim_flag[i].offset) & aim_flag[i].mask) flags |= 1u << i;
    return flags;
}
/* Finds what is known about the object and brings aim_slot->saved up to date. A held flag with the value we wrote says nothing about the
 * game's own value; one with the other value was written by the game:
 *   the same object   AutoAim was toggled (ToggleAutoAim), so the game's own value has changed as well;
 *   maybe a new one   at the address of the old one (load, no player for a while, another player, or a soft lock / sticky flag that no script
 *                     of the game ever changes): the value that is there is the game's. */
static void aim_learn(uint32_t object, uint32_t cls, uint32_t player)
{
    extern unsigned void_bs2_loading_screens(void) __attribute__((weak)); /* bioshock_stream_suspend.c; not in the tests */
    static unsigned next;
    unsigned loads = void_bs2_loading_screens ? void_bs2_loading_screens() : 0, now = aim_read(object);
    aim_id id = {object, cls, touch_get(object, 0x1C), touch_get(object, 0x20)};
    int fresh = aim_lost;
    if (memcmp(&aim_slot->id, &id, sizeof id)) {
        aim_known *found = NULL;
        for (unsigned i = 0; i < 4; ++i) if (!memcmp(&aim_slots[i].id, &id, sizeof id)) found = &aim_slots[i];
        if (!found) { /* a new object; the one that was at its address is gone */
            for (unsigned i = 0; i < 4; ++i) if (aim_slots[i].id.object == object) found = &aim_slots[i];
            if (!found) do found = &aim_slots[next++ % 4]; while (found == aim_slot);
            memset(found, 0, sizeof *found);
            found->id = id;
        }
        aim_slot = found;
        fresh = 1;
    }
    unsigned other = (now ^ aim_slot->wrote) & aim_slot->held;
    fresh |= aim_slot->player != player || aim_slot->loads != loads || other & (AIM_SOFT | AIM_STICKY);
    if (fresh) aim_slot->saved = (aim_slot->saved & ~other) | (now & other);
    else aim_slot->saved ^= other;
    aim_slot->saved = (aim_slot->saved & aim_slot->held) | (now & ~aim_slot->held);
    aim_slot->player = player; aim_slot->loads = loads;
    aim_lost = 0;
}
/* After aim_learn: holds the flags of mask at the bits of value and gives every other one back to the game. */
static void aim_hold(uint32_t object, unsigned mask, unsigned value)
{
    unsigned now = aim_read(object), next = (value & mask) | (aim_slot->saved & ~mask);
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t at = object + aim_flag[i].offset, bit = aim_flag[i].mask;
        if ((now ^ next) >> i & 1) MEM32(at) = next >> i & 1 ? MEM32(at) | bit : MEM32(at) & ~bit;
    }
    aim_slot->held = mask;
    aim_slot->wrote = next;
}
/* The live input object behind the chain of 10B11D47..DD5, 0 unless the three flags are where the code reads them. */
static uint32_t aim_object(uint32_t input, uint32_t *player, uint32_t *cls)
{
    static uint32_t owner_class, input_field, checked, usable;
    uint32_t viewport = touch_get(input, 0x688), owner;
    *player = viewport ? touch_get(viewport, 0x40) : 0;
    if (!(owner = *player ? touch_class(*player) : 0)) return 0;
    if (owner != owner_class) {
        input_field = touch_is_a(owner, "PlayerController") ? touch_typed_property(owner, "PlayerInput", "ObjectProperty") : 0;
        owner_class = owner;
    }
    uint32_t object = input_field ? touch_get(*player, input_field) : 0;
    if (!(*cls = object ? touch_class(object) : 0)) return 0;
    if (*cls != checked) {
        checked = *cls;
        usable = touch_is_a(*cls, "GamepadPlayerInput");
        if (!usable) void_log("[touch] aim assist unavailable: the player's input is no GamepadPlayerInput");
        for (unsigned i = 0; usable && i < 3; ++i) {
            uint32_t field = touch_typed_field(*cls, aim_flag[i].name, "BoolProperty");
            uint32_t offset = touch_get(field, 0x6C), mask = touch_get(field, 0x94);
            if (offset == aim_flag[i].offset && mask == aim_flag[i].mask) continue;
            void_log("[touch] aim assist unavailable: %s at %X/%X, expected %X/%X", aim_flag[i].name, offset, mask,
                aim_flag[i].offset, aim_flag[i].mask);
            usable = 0;
        }
    }
    for (unsigned i = 0; usable && i < 3; ++i)
        if (!touch_member(object, aim_flag[i].offset) || !void_vm_writable(object + aim_flag[i].offset, 4)) return 0;
    return usable ? object : 0;
}
/* Normal play: no menu, no scene that takes the look away, a living pawn. */
static int aim_playing(uint32_t player)
{
    static uint32_t pawn_class, health;
    touch_snapshot s;
    if (!touch_snapshot_read(&s) || s.player != player || !s.pawn || s.input != 0) return 0;
    uint32_t cls = touch_class(s.pawn);
    if (cls != pawn_class) {
        pawn_class = cls;
        health = touch_typed_property(cls, "Health", "FloatProperty");
        if (!health) void_log("[touch] aim assist unavailable: the pawn has no Health");
    }
    return health && touch_member(s.pawn, health) && MEMF(s.pawn + health) > 0;
}
/* SoftLockTarget of the player: its address, 0 when the metadata disagrees with the code. */
static uint32_t aim_lock(uint32_t player)
{
    static uint32_t cls, valid;
    uint32_t now = touch_class(player);
    if (now != cls) {
        cls = now;
        valid = touch_typed_property(cls, "SoftLockTarget", "ObjectProperty") == AIM_LOCK_TARGET;
        if (!valid) void_log("[touch] SoftLockTarget is not at %X", AIM_LOCK_TARGET);
    }
    return valid && touch_member(player, AIM_LOCK_TARGET) && void_vm_writable(player + AIM_LOCK_TARGET, 4) ? player + AIM_LOCK_TARGET : 0;
}
void void_bs2_aim_tick(uint32_t input)
{
    static unsigned logs, pad_logs, lock_logs;
    static uint32_t locked;
    static int pad_state;
    int touch = __atomic_load_n(&aim_touch, __ATOMIC_ACQUIRE), pad = __atomic_load_n(&aim_pad, __ATOMIC_ACQUIRE), ready = 0;
    int physical = void_input_pad_present();
    uint32_t player, cls, object;
    if (!touch && !physical && !(aim_slots[0].held | aim_slots[1].held | aim_slots[2].held | aim_slots[3].held)) return; /* aim_ready is 0: it needs held flags */
    if (!(object = aim_object(input, &player, &cls))) aim_lost = 1; /* nothing is written; the held flags stay known, should the same object come back */
    else {
        aim_learn(object, cls, player);
        unsigned mask = 0, value = 0, before = aim_slot->held;
        int mouse = physical && void_input_mouse_last();
        if (physical && !pad) mask = AIM_ALL;
        else if ((physical ? !mouse : touch && void_input_hide_menu_cursor()) && aim_playing(player)) {
            mask = value = AIM_SOFT | AIM_STICKY;
            if (!physical && !void_input_touch_busy()) value = AIM_SOFT; /* the sticky flag is held off */
        }
        aim_hold(object, mask, value);
        unsigned now = aim_read(object);
        uint32_t lock = aim_lock(player);
        /* A target from before a menu or a scene would pull once more when the flag comes back. */
        if (before & AIM_SOFT && !(now & AIM_SOFT) && lock) MEM32(lock) = 0;
        int state = !physical ? 0 : value ? now & AIM_AUTO ? 1 : 2 : mask ? 3 : mouse ? 4 : pad_state; /* a menu or a scene is no news */
        if (state != pad_state && state && pad_logs++ < 32) {
            static const char *const text[] = {"on", "waits: Auto Aim is off in the game's options", "off", "rests: the mouse was used last"};
            void_log("[pad] aim assist %s (SoftLockOn=%d StickyTargetOn=%d AutoAim=%d)", text[state - 1], (now & AIM_SOFT) != 0,
                (now & AIM_STICKY) != 0, (now & AIM_AUTO) != 0);
        }
        pad_state = state;
        int active = value && now & AIM_AUTO;
        ready = active && !physical;
        if (value && !physical && value != before && !ready && logs++ < 16) void_log("[touch] aim assist waits: Auto Aim is off in the game's options");
        if (ready && !aim_ready && logs++ < 16)
            void_log("[touch] aim assist active (SoftLockOn=%d StickyTargetOn=%d AutoAim=1, PlayerInput %08X number %u)", (now & AIM_SOFT) != 0,
                (now & AIM_STICKY) != 0, object, aim_slot->id.number);
        uint32_t target = active && lock ? MEM32(lock) : 0;
        if (target != locked && target && lock_logs++ < 64) {
            char *name = touch_class_name(target);
            void_log("[%s] soft lock on %s", physical ? "pad" : "touch", name ? name : "?");
            free(name);
        }
        locked = target;
    }
    __atomic_store_n(&aim_ready, ready, __ATOMIC_RELEASE);
}
void void_bioshock_touch_aim(int on) { __atomic_store_n(&aim_touch, on != 0, __ATOMIC_RELEASE); }
void void_bioshock_pad_aim(int on) { __atomic_store_n(&aim_pad, on != 0, __ATOMIC_RELEASE); }
int void_bioshock_touch_aim_active(void) { return __atomic_load_n(&aim_ready, __ATOMIC_ACQUIRE); }
