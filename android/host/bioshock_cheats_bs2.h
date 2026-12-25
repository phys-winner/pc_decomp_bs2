/* The Cheats dialog of BS2 (included by bioshock_touch_bs2.h; runs on guest thread 260 with the machine held).
 * The shipped ShockCheatManager.GiveAll and GiveAllPlasmids start with "return;", IGBigBucks adds nothing above
 * ShockPlayer.MaxCredits (600), and Engine's God only sets PlayerController.bGodMode, which no BS2 script reads for the
 * player. So each entry here calls functions that do work and reports the value it changed, before and after. */
#include <stdatomic.h>
#include <stdio.h>
#define CHEAT_TRACK_PLASMID 1u /* ePlasmidTrack.TRACK_Plasmid */
/* {sequence, entry, status, before, after, before2, after2}; status 1 = ran, 0 = failed, -1 = not in normal gameplay. */
static int cheat_result[7];
static atomic_int cheat_sequence;
int void_bioshock_cheat_result(int out[7])
{
    int sequence = atomic_load_explicit(&cheat_sequence, memory_order_acquire);
    memcpy(out, cheat_result, sizeof cheat_result);
    out[0] = sequence;
    return sequence;
}
/* Calls a script or unindexed native function through UObject::ProcessEvent; size must be the function's own ParmsSize. */
static int cheat_call(uint32_t object, const char *name, void *data, unsigned size)
{
    uint32_t function = touch_typed_field(touch_class(object), name, "Function");
    if (!function || !touch_member(function, 0xA4)) { void_log("[cheat] %s: no such function on %08X", name, object); return 0; }
    if (MEM16(function + 0x9C) || MEM16(function + 0xA2) != size) {
        void_log("[cheat] %s: native=%u size=%u, wanted %u", name, MEM16(function + 0x9C), MEM16(function + 0xA2), size);
        return 0;
    }
    uint32_t process_event = touch_get(touch_get(object, 0), 0x0C);
    if (process_event != 0x10D246D0u && process_event != 0x10977060u) { /* UObject's, AActor's */
        void_log("[cheat] %s: vtable slot +0C of %08X is %08X", name, object, process_event);
        return 0;
    }
    uint32_t params = void_galloc(size + 16);
    if (!params) return 0;
    memset(GPTR(params), 0, size + 16);
    if (size) memcpy(GPTR(params), data, size);
    uint32_t args[3] = {function, params, 0};
    (void)void_call_guest_this(process_event, object, 3, args);
    if (size) memcpy(data, GPTR(params), size);
    void_gfree(params);
    return 1;
}
/* An FString argument {data, count with NUL, max}. The function copies it; the caller frees it. */
static int cheat_string(uint32_t out[3], const char *text)
{
    unsigned n = (unsigned)strlen(text) + 1;
    out[0] = void_galloc(2 * n);
    if (!out[0]) return 0;
    for (unsigned i = 0; i < n; ++i) MEM16(out[0] + 2 * i) = (uint8_t)text[i];
    out[1] = out[2] = n;
    return 1;
}
static uint32_t cheat_name(const char *wanted)
{
    uint32_t count = touch_get(0x119AD36Cu, 0);
    for (uint32_t i = 1; i < count && i < 1000000u; ++i) {
        char *name = touch_name(i);
        int same = name && !strcmp(name, wanted);
        free(name);
        if (same) return i;
    }
    return 0;
}
static uint32_t cheat_field(uint32_t object, const char *name, const char *type)
{
    uint32_t offset = touch_typed_property(touch_class(object), name, type);
    return offset >= 0x28 && !(offset & 3) && touch_member(object, offset) ? object + offset : 0;
}
static int cheat_value(uint32_t object, const char *name, const char *type)
{
    uint32_t at = cheat_field(object, name, type);
    if (!at) return 0;
    return !strcmp(type, "FloatProperty") ? (int)lroundf(MEMF(at)) : (int)MEM32(at);
}
/* Reads a script bool; set >= 0 also writes it. -1 without the property. */
static int cheat_bool(uint32_t object, const char *name, int set)
{
    uint32_t field = touch_typed_field(touch_class(object), name, "BoolProperty");
    uint32_t offset = touch_get(field, 0x6C), mask = touch_get(field, 0x94);
    if (offset < 0x28 || (offset & 3) || !mask || (mask & (mask - 1)) || !touch_member(object, offset)) return -1;
    if (set >= 0) MEM32(object + offset) = set ? MEM32(object + offset) | mask : MEM32(object + offset) & ~mask;
    return (MEM32(object + offset) & mask) != 0;
}
static int cheat_array(uint32_t object, const char *name, uint32_t *data)
{
    uint32_t at = cheat_field(object, name, "ArrayProperty");
    if (data) *data = at ? MEM32(at) : 0;
    return at ? (int)MEM32(at + 4) : 0;
}
static int cheat_track(uint32_t pawn, const char *name) /* int F(ePlasmidTrack): the plasmid track */
{
    uint32_t v[2] = {CHEAT_TRACK_PLASMID, 0};
    return cheat_call(pawn, name, v, 8) ? (int)v[1] : -1;
}
static void cheat_weapons(uint32_t pawn)
{
    /* The last new one stays in the hands. The laser gun and its ammo belong to Minerva's Den. */
    static const char *const weapons[] = {"PlayerDrill", "PlayerRivetGun", "PlayerDistanceHackingTool", "PlayerMachineGun",
        "PlayerSpeargun", "PlayerGrenadeLauncher", "PlayerShotgun"};
    static const char *const items[] = {"ShockGame.Drill_Ammo", "ShockGame.Rivet_Ammo", "ShockGame.Rivet_MagnumAmmo",
        "ShockGame.Rivet_TrapAmmo", "ShockGame.Shotgun_00Buck", "ShockGame.Shotgun_SolidSlug", "ShockGame.Shotgun_PhosphorusBuck",
        "ShockGame.Speargun_Spear", "ShockGame.Speargun_RocketSpearAmmo", "ShockGame.Speargun_TrapSpearAmmo", "ShockGame.Hacking_Ammo",
        "ShockGame.Hacking_AutoHackAmmo", "ShockGame.Hacking_TurretAmmo", "ShockGame.GrenadeLauncher_FragGrenade",
        "ShockGame.GrenadeLauncher_StickyGrenade", "ShockGame.GrenadeLauncher_RPG", "ShockGame.MachineGun_Bullet",
        "ShockGame.MachineGun_AntiPersonnelBullet", "ShockGame.MachineGun_ArmorPiercingBullet", "ShockDesignerClasses.MedHypo",
        "ShockDesignerClasses.BioAmmoHypo"};
    for (unsigned i = 0; i < sizeof weapons / sizeof *weapons; ++i) {
        uint32_t list = 0, text[3];
        int count = cheat_array(pawn, "Holdables", &list), owned = 0;
        for (int k = 0; k < count && k < 32; ++k) owned |= touch_is_a(touch_class(touch_get(list, 4u * (uint32_t)k)), weapons[i]);
        char path[64];
        snprintf(path, sizeof path, "Weapons.%s", weapons[i]);
        if (owned || !cheat_string(text, path)) continue;
        uint32_t data = text[0];
        int ok = cheat_call(pawn, "GiveWeapon", text, 12);
        void_gfree(data);
        void_log("[cheat] GiveWeapon %s call=%d holdables %d -> %d", path, ok, count, cheat_array(pawn, "Holdables", NULL));
    }
    for (unsigned i = 0; i < sizeof items / sizeof *items; ++i) {
        uint32_t v[4] = {999};
        if (!cheat_string(v + 1, items[i])) continue;
        uint32_t data = v[1];
        (void)cheat_call(pawn, "GiveItem", v, 16);
        void_gfree(data);
    }
}
static void cheat_plasmids(uint32_t pawn, uint32_t manager)
{
    static const char *const families[] = {"ElectroBolt", "Telekinesis", "Incineration", "WinterBlast", "Swarm",
        "Hypnotize", "SecurityCommand", "Decoy", "CycloneTrap", "Scout"};
    static const char *const tiers[] = {"Basic", "Advanced", "Master"};
    for (unsigned i = 0; i < sizeof families / sizeof *families; ++i) {
        uint32_t list = 0;
        int count = cheat_array(manager, "AvailablePlasmids", &list), owned = 0;
        char wanted[48];
        for (unsigned t = 0; t < 3; ++t) {
            snprintf(wanted, sizeof wanted, "%s%sPlasmid", families[i], tiers[t]);
            for (int k = 0; k < count && k < 200; ++k) {
                char *name = touch_name(touch_get(list, 8u * (uint32_t)k));
                owned |= name && !strcmp(name, wanted);
                free(name);
            }
        }
        if (owned) continue;
        snprintf(wanted, sizeof wanted, "%sBasicPlasmid", families[i]);
        uint32_t name[4] = {cheat_name(wanted)};
        if (!name[0]) { void_log("[cheat] %s: no such name", wanted); continue; }
        uint32_t add[2] = {name[0], 0};
        if (!cheat_call(pawn, "TestAddAvailablePlasmid", add, 8)) continue;
        int equipped = cheat_track(pawn, "NumEquippedPlasmids"), slots = cheat_track(pawn, "GetNumTrackSlots");
        int most = cheat_track(pawn, "MaxPlasmidsForTrack");
        if (equipped >= 0 && slots == equipped && slots < most) {
            uint32_t track = CHEAT_TRACK_PLASMID;
            (void)cheat_call(pawn, "UnlockTrackSlot", &track, 1);
            slots = cheat_track(pawn, "GetNumTrackSlots");
        }
        if (equipped >= 0 && equipped < slots) { /* without a free slot it waits in the Gene Bank */
            name[2] = (uint32_t)equipped;
            (void)cheat_call(pawn, "EquipPlasmid", name, 16);
        }
        void_log("[cheat] %s: available %d -> %d, equipped %d -> %d, slots %d of %d", wanted, count,
            cheat_array(manager, "AvailablePlasmids", NULL), equipped, cheat_track(pawn, "NumEquippedPlasmids"), slots, most);
    }
}
enum { CHEAT_GOD, CHEAT_HEALTH, CHEAT_EVE, CHEAT_MONEY, CHEAT_WEAPONS, CHEAT_PLASMIDS, CHEAT_GHOST, CHEAT_WALK, CHEAT_ADAM,
    CHEAT_QA_SUICIDE, CHEAT_QA_DIARY, CHEAT_QA_SUMMON };
/* QA file only: a fight on demand. BIOSHOCK_QA_SUMMON = class names of loaded enemies, "A,B,C"; each one goes through the
 * cheat manager's own Summon(string) with its full name, so nothing is created that the level has not loaded. */
static int cheat_summon(uint32_t player, uint32_t manager)
{
    const char *list = getenv("BIOSHOCK_QA_SUMMON");
    uint32_t data = touch_get(0x119A29D4u, 0), count = touch_get(0x119A29D8u, 0);
    int done = 0;
    while (list && *list) {
        char wanted[96], path[200] = "";
        size_t n = strcspn(list, ",");
        snprintf(wanted, sizeof wanted, "%.*s", (int)n, list);
        list += n; list += *list == ',';
        for (uint32_t i = 0; i < count && i < 1000000u && !*path; ++i) {
            uint32_t object = touch_get(data + i * 4u, 0);
            char *name = object ? touch_object_name(object) : NULL, *cls = name && !strcmp(name, wanted) ? touch_class_name(object) : NULL;
            for (uint32_t at = 8; cls && !strcmp(cls, "Class") && at < 0x38 && !*path; at += 4) {
                uint32_t outer = touch_get(object, at);
                char *kind = touch_member(outer, 0x28) ? touch_class_name(outer) : NULL;
                if (kind && !strcmp(kind, "Package")) {
                    char *package = touch_object_name(outer);
                    if (package) snprintf(path, sizeof path, "%s.%s", package, wanted);
                    free(package);
                }
                free(kind);
            }
            free(cls); free(name);
        }
        uint32_t text[3];
        if (!*path || !cheat_string(text, path)) { void_log("[cheat] summon %s: not loaded in this level", wanted); continue; }
        uint32_t memory = text[0];
        int ok = cheat_call(manager, "Summon", text, 12);
        if (!ok) ok = cheat_call(player, "Summon", text, 12);
        void_gfree(memory);
        void_log("[cheat] summon %s call=%d", path, ok);
        done += ok;
    }
    return done;
}
static int cheat_run(int entry, int v[4])
{
    touch_snapshot s;
    if (!touch_snapshot_read(&s) || !s.player || !s.pawn || s.input != 0) {
        void_log("[cheat] %d refused: not in normal gameplay", entry);
        return -1;
    }
    uint32_t manager = touch_object_property(s.player, "CheatManager"), pawn = s.pawn, amount;
    if (!touch_is_a(touch_class(manager), "ShockCheatManager") || !touch_is_a(touch_class(pawn), "ShockPlayer")) {
        void_log("[cheat] %d refused: CheatManager=%08X pawn=%08X", entry, manager, pawn);
        return 0;
    }
    switch (entry) {
    case CHEAT_GOD:
        v[0] = cheat_bool(pawn, "bDoNotTakeAnyDamage", -1);
        if (v[0] < 0 || !cheat_call(manager, "ToggleInvincible", NULL, 0)) return 0;
        v[1] = cheat_bool(pawn, "bDoNotTakeAnyDamage", -1);
        (void)cheat_bool(s.player, "bGodMode", v[1]);
        return v[1] != v[0];
    case CHEAT_HEALTH: case CHEAT_EVE: {
        const char *field = entry == CHEAT_HEALTH ? "Health" : "BioAmmo";
        v[0] = cheat_value(pawn, field, "FloatProperty");
        int ok = cheat_call(manager, entry == CHEAT_HEALTH ? "GiveHealth" : "GiveBioAmmo", NULL, 0);
        v[1] = cheat_value(pawn, field, "FloatProperty");
        return ok;
    }
    case CHEAT_MONEY: {
        uint32_t most = cheat_field(pawn, "MaxCredits", "IntProperty");
        v[0] = cheat_value(pawn, "Credits", "IntProperty");
        if (!most) return 0;
        if ((int)MEM32(most) < v[0] + 1000) MEM32(most) = (uint32_t)(v[0] + 1000 > 9999 ? 9999 : v[0] + 1000);
        amount = 1000;
        int ok = cheat_call(pawn, "AddCredits", &amount, 4);
        v[1] = cheat_value(pawn, "Credits", "IntProperty");
        return ok;
    }
    case CHEAT_ADAM: {
        v[0] = cheat_value(pawn, "ADAM", "IntProperty");
        amount = 200;
        int ok = cheat_call(pawn, "AddADAM", &amount, 4);
        v[1] = cheat_value(pawn, "ADAM", "IntProperty");
        return ok;
    }
    case CHEAT_WEAPONS: case CHEAT_PLASMIDS: {
        uint32_t plasmids = touch_object_property(pawn, "PlasmidManager");
        uint32_t owner = entry == CHEAT_WEAPONS ? pawn : plasmids;
        const char *list = entry == CHEAT_WEAPONS ? "Holdables" : "AvailablePlasmids";
        if (!owner) return 0;
        int quiet = cheat_bool(pawn, "disableInventoryWarnings", -1);
        if (quiet >= 0) (void)cheat_bool(pawn, "disableInventoryWarnings", 1);
        v[0] = cheat_array(owner, list, NULL);
        if (entry == CHEAT_WEAPONS) cheat_weapons(pawn);
        else { v[2] = cheat_track(pawn, "NumEquippedPlasmids"); cheat_plasmids(pawn, plasmids); v[3] = cheat_track(pawn, "NumEquippedPlasmids"); }
        v[1] = cheat_array(owner, list, NULL);
        if (quiet >= 0) (void)cheat_bool(pawn, "disableInventoryWarnings", quiet);
        return 1;
    }
    case CHEAT_GHOST: case CHEAT_WALK: {
        v[0] = cheat_bool(s.player, "bCheatFlying", -1);
        if (!cheat_call(manager, entry == CHEAT_GHOST ? "Ghost" : "Walk", NULL, 0)) return 0;
        v[1] = cheat_bool(s.player, "bCheatFlying", -1);
        return 1;
    }
    case CHEAT_QA_SUICIDE: /* only the QA file asks for it: deadly damage, the proof for CHEAT_GOD */
        v[0] = cheat_value(pawn, "Health", "FloatProperty");
        (void)cheat_call(manager, "Suicide", NULL, 0);
        v[1] = cheat_value(pawn, "Health", "FloatProperty");
        return 1;
    case CHEAT_QA_DIARY: { /* QA file only: take a known diary out of the journal and pick it up again (its hint, the 7 s button) */
        uint32_t at = cheat_field(pawn, "JournalEntries", "ArrayProperty"), unread = cheat_field(pawn, "UnplayedJournalEntryIndex", "IntProperty");
        if (!at || !unread) return 0;
        v[0] = (int)MEM32(unread); v[2] = (int)MEM32(at + 4);
        if (v[0] >= 0 && v[0] == v[2] - 1) MEM32(at + 4) = (uint32_t)--v[2]; /* else the new index equals the old one: no pickup seen */
        for (int i = v[2] - 1; i >= 0 && i >= v[2] - 40; --i) { /* logs that play by themselves do not become "unread" */
            uint32_t data = MEM32(at), cls = MEM32(data + 8u * (uint32_t)i), arg = cls;
            if (!cls) continue;
            char *name = touch_object_name(cls);
            int diary = name && strstr(name, "_L_"); /* all 231 classes so named are of LogType 'Log', a diary; the rest is radio */
            if (diary) void_log("[cheat] diary %s", name);
            free(name);
            if (!diary) continue;
            for (int k = i; k + 1 < v[2]; ++k) { MEM32(data + 8u * (uint32_t)k) = MEM32(data + 8u * (uint32_t)k + 8); MEM32(data + 8u * (uint32_t)k + 4) = MEM32(data + 8u * (uint32_t)k + 12); }
            MEM32(at + 4) = (uint32_t)(v[2] - 1); MEM32(unread) = UINT32_MAX;
            if (!cheat_call(pawn, "AddLogEntry", &arg, 4)) return 0;
            v[1] = (int)MEM32(unread); v[3] = (int)MEM32(at + 4);
            if (v[1] >= 0) return 1;
        }
        return 0;
    }
    case CHEAT_QA_SUMMON: return v[0] = cheat_summon(s.player, manager);
    default: return 0;
    }
}
/* The message pump, where cheats run, may still find the frame's two helper threads at work: the renderer and the Flash
 * movies (UGameEngine::Tick starts them, 0x10ABA41F). The engine waits for them (0x10D11F20) before it touches movies or
 * the level; a death in the middle of a movie advance left a sprite without its movie (crash at 0x10D83467). */
static void cheat_wait_helpers(void)
{
    uint32_t jobs[2] = {MEM32(0x1181F9C8u), touch_get(MEM32(0x11839CB0u), 4)};
    for (int i = 0; i < 2; ++i) if (touch_member(jobs[i], 0x10)) (void)void_call_guest_this(0x10D11F20u, jobs[i], 0, NULL);
}
int void_bioshock_run_cheat(int entry)
{
    int v[4] = {0}, owned = void_machine_is_owned();
    if (owned) cheat_wait_helpers();
    int status = owned ? cheat_run(entry, v) : 0;
    void_log("[cheat] entry %d status %d: %d -> %d, %d -> %d", entry, status, v[0], v[1], v[2], v[3]);
    int next[7] = {0, entry, status, v[0], v[1], v[2], v[3]};
    memcpy(cheat_result, next, sizeof next);
    atomic_fetch_add_explicit(&cheat_sequence, 1, memory_order_release);
    return status;
}
