/* Minimal offline interfaces for BS2's shipped common.dll ABI.
 * Evidence: work/study/w10-engine-abi.md sections 4-5. These are guest objects,
 * not native pointers. Flat exports are cdecl; vtable entries are MSVC thiscall
 * (ECX=this; only explicit stack arguments are callee-popped).
 * TODO: optional methods/callback completion need a further slot census.
 * Unsupported slots trap explicitly rather than guessing stack cleanup.
 */
#include "host.h"

#define STEAM_SLOTS 128u
static uint32_t steam_apps, steam_friends, steam_user, steam_stats, steam_utils;
static uint32_t steam_language, steam_player, steam_empty;

#define STEAM_METHOD(name, nargs) \
    static uint32_t name##_impl(void); \
    static void name(void) { g_eax = name##_impl(); g_esp += 4u + 4u * (nargs); } \
    static uint32_t name##_impl(void)

static void steam_unknown(void)
{
    void_lift_trap(g_cur_func, "unimplemented BS2 offline Steam interface method");
}
static void zero_out(uint32_t p, uint32_t size)
{
    if (p && void_vm_writable(p, size)) memset(GPTR(p), 0, size);
}
STEAM_METHOD(steam_true0, 0) { return 1; }
STEAM_METHOD(steam_false0, 0) { return 0; }
STEAM_METHOD(steam_false1, 1) { return 0; }
STEAM_METHOD(steam_false2, 2) { return 0; }
STEAM_METHOD(steam_false4, 4) { return 0; }
STEAM_METHOD(steam_app_id, 0) { return 8850u; }
/* Same policy as the shipped GOG common adapter, including DLC IDs. */
STEAM_METHOD(steam_subscribed_app, 1) { return 1; }
STEAM_METHOD(steam_game_language, 0) { return steam_language; }
STEAM_METHOD(steam_persona_name, 0) { return steam_player; }
STEAM_METHOD(steam_friend_name, 2) { return steam_player; }
STEAM_METHOD(steam_overlay_store, 2) { return 0; }
STEAM_METHOD(steam_id, 1)
{
    uint32_t out = ARG(0);
    if (!out || !void_vm_writable(out, 8)) return 0;
    MEM32(out) = 1u;
    MEM32(out + 4) = 0x01100001u; /* Offline ID 0x0110000100000001, not authenticated. */
    return out; /* MSVC CSteamID hidden output buffer, ret 4. */
}
STEAM_METHOD(steam_get_stat, 2) { zero_out(ARG(1), 4); return 0; }
STEAM_METHOD(steam_get_achievement, 2) { zero_out(ARG(1), 1); return 0; }
STEAM_METHOD(steam_get_achievement_time, 3) { zero_out(ARG(1), 1); zero_out(ARG(2), 4); return 0; }
STEAM_METHOD(steam_achievement_attribute, 2) { return steam_empty; }

static uint32_t steam_string(const char *text)
{
    size_t size = strlen(text) + 1;
    uint32_t p = void_galloc((uint32_t)size);
    if (!p) void_fatal("BS2 Steam string allocation failed");
    memcpy(GPTR(p), text, size);
    return p;
}
static uint32_t steam_object(const char *label)
{
    uint32_t object = void_galloc(4u + 4u * STEAM_SLOTS);
    if (!object) void_fatal("BS2 Steam object allocation failed");
    uint32_t table = object + 4;
    MEM32(object) = table;
    uint32_t unknown = void_thunk(steam_unknown, "BS2SteamUnknown");
    for (uint32_t i = 0; i < STEAM_SLOTS; ++i) MEM32(table + 4u * i) = unknown;
    void_log("[bs2-steam] offline %s object %08X", label, object);
    return object;
}
static void steam_slot(uint32_t object, uint32_t offset, void_fn method, const char *label)
{
    MEM32(MEM32(object) + offset) = void_thunk(method, label);
}
/* The program asks Steam for its language once at the start (10D0F740) and then loads the text bundle of that language
 * (Localized<code>.lbf, 109209C0). Language.ini is read later and loads no bundle: with "english" here the German,
 * French, Spanish and Italian texts were never read. Russian lies in the English slot ("int"). */
static const char *steam_language_name(void)
{
    const char *code = getenv("PORT_OPTION_GAME_LANGUAGE");
    if (code && !strcmp(code, "deu")) return "german";
    if (code && !strcmp(code, "fra")) return "french";
    if (code && !strcmp(code, "esp")) return "spanish";
    if (code && !strcmp(code, "ita")) return "italian";
    return "english";
}
static void steam_initialize(void)
{
    /* Lifted callers own the serialized guest machine; objects live until process exit. */
    if (steam_utils) return;
    steam_language = steam_string(steam_language_name());
    steam_player = steam_string("Player");
    steam_empty = steam_string("");
    steam_apps = steam_object("Apps");
    steam_friends = steam_object("Friends");
    steam_user = steam_object("User");
    steam_stats = steam_object("UserStats");
    steam_utils = steam_object("Utils");
    steam_slot(steam_utils, 0x24, steam_app_id, "SteamUtils::GetAppID");
    steam_slot(steam_apps, 0x00, steam_true0, "SteamApps::BIsSubscribed");
    steam_slot(steam_apps, 0x04, steam_false0, "SteamApps::BLowViolence");
    steam_slot(steam_apps, 0x08, steam_false0, "SteamApps::BCybercafe");
    steam_slot(steam_apps, 0x0C, steam_false0, "SteamApps::BVACBanned");
    steam_slot(steam_apps, 0x10, steam_game_language, "SteamApps::GetCurrentGameLanguage");
    steam_slot(steam_apps, 0x18, steam_subscribed_app, "SteamApps::BIsSubscribedApp");
    steam_slot(steam_user, 0x00, steam_true0, "SteamUser::GetHSteamUser");
    steam_slot(steam_user, 0x04, steam_false0, "SteamUser::BLoggedOn");
    steam_slot(steam_user, 0x08, steam_id, "SteamUser::GetSteamID");
    steam_slot(steam_friends, 0x00, steam_persona_name, "SteamFriends::GetPersonaName");
    steam_slot(steam_friends, 0x1C, steam_friend_name, "SteamFriends::GetFriendPersonaName");
    steam_slot(steam_friends, 0x60, steam_overlay_store, "SteamFriends::ActivateGameOverlayToStore");
    steam_slot(steam_stats, 0x00, steam_false0, "SteamUserStats::RequestCurrentStats");
    steam_slot(steam_stats, 0x04, steam_get_stat, "SteamUserStats::GetStatInt");
    steam_slot(steam_stats, 0x08, steam_get_stat, "SteamUserStats::GetStatFloat");
    steam_slot(steam_stats, 0x0C, steam_false2, "SteamUserStats::SetStatInt");
    steam_slot(steam_stats, 0x10, steam_false2, "SteamUserStats::SetStatFloat");
    steam_slot(steam_stats, 0x14, steam_false4, "SteamUserStats::UpdateAvgRateStat");
    steam_slot(steam_stats, 0x18, steam_get_achievement, "SteamUserStats::GetAchievement");
    steam_slot(steam_stats, 0x1C, steam_false1, "SteamUserStats::SetAchievement");
    steam_slot(steam_stats, 0x20, steam_false1, "SteamUserStats::ClearAchievement");
    steam_slot(steam_stats, 0x24, steam_get_achievement_time, "SteamUserStats::GetAchievementAndUnlockTime");
    steam_slot(steam_stats, 0x28, steam_false0, "SteamUserStats::StoreStats");
    steam_slot(steam_stats, 0x2C, steam_false1, "SteamUserStats::GetAchievementIcon");
    steam_slot(steam_stats, 0x30, steam_achievement_attribute, "SteamUserStats::GetAchievementDisplayAttribute");
}

CDECL_EXPORT("common.dll", SteamAPI_Init) { steam_initialize(); return 1; }
CDECL_EXPORT("common.dll", SteamAPI_Shutdown) { return 0; }
CDECL_EXPORT("common.dll", SteamAPI_RegisterCallback) { return 0; }
CDECL_EXPORT("common.dll", SteamAPI_UnregisterCallback) { return 0; }
CDECL_EXPORT("common.dll", SteamAPI_RunCallbacks) { return 0; }
CDECL_EXPORT("common.dll", SteamAPI_SetMiniDumpComment) { return 0; }
CDECL_EXPORT("common.dll", SteamAPI_WriteMiniDump) { return 0; }
CDECL_EXPORT("common.dll", SteamApps) { steam_initialize(); return steam_apps; }
CDECL_EXPORT("common.dll", SteamFriends) { steam_initialize(); return steam_friends; }
CDECL_EXPORT("common.dll", SteamUser) { steam_initialize(); return steam_user; }
CDECL_EXPORT("common.dll", SteamUserStats) { steam_initialize(); return steam_stats; }
CDECL_EXPORT("common.dll", SteamUtils) { steam_initialize(); return steam_utils; }
