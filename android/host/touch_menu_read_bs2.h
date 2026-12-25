/* BS2 1.5 gameswf ABI, read-only. Evidence: work/w81/10D*.asm and .c.
 * movie+120 -> movie_root+0C -> sprite_instance; +A8 is the zero-based
 * current frame (10D75D00/10D82420/10D82B00). No guest call or cursor write. */
static int touch_menu_name(uint32_t character, const char *expected)
{
    if (!touch_member(character, 40)) return 0;
    uint32_t text = MEM8(character + 28) == 0xFF ? touch_get(character, 40) : character + 29;
    size_t size = strlen(expected) + 1;
    if (MEM8(character + 28) != 0xFF && size > 12) return 0;
    return size <= 64 && text >= 0x10000 && text <= UINT32_MAX - size &&
        void_vm_readable(text, size) && !memcmp(GPTR(text), expected, size);
}
static int touch_menu_sprite(uint32_t sprite)
{ return touch_get(sprite, 0) == 0x114ED834u && touch_member(sprite, 0xA8); }
static uint32_t touch_menu_child(uint32_t sprite, const char *name)
{
    if (!touch_menu_sprite(sprite)) return 0;
    uint32_t data = touch_get(sprite, 140), count = touch_get(sprite, 144);
    if (!data || count > 4096 || data > UINT32_MAX - count * 8u ||
        !void_vm_readable(data, count * 8u)) return 0;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t character = touch_get(data + i * 8, 4);
        /* Inactive entries await removal by 10D9A140. */
        if (MEM8(data + i * 8) && touch_menu_name(character, name)) return character;
    }
    return 0;
}
static int touch_menu_visible(uint32_t character)
{
    /* character::_visible at +6E; cxform alpha multiplier at +48.
     * 10D79DB0 / 10D79DA0 / 10D956B0. */
    return touch_member(character, 110) && MEM8(character + 110) == 1 &&
        isfinite(MEMF(character + 72)) && MEMF(character + 72) > 0;
}
static int touch_menu_hidden_clip(uint32_t sprite, const char *name)
{
    uint32_t clip = touch_menu_child(sprite, name);
    return touch_menu_sprite(clip) && touch_get(clip, 168) == 0;
}
static int touch_menu_pause_file(uint32_t movie)
{
    /* 10A1FCD0 chooses FileName (+44) or object PathName (+38).
     * Match an entire basename, never a substring of an unrelated asset. */
    for (unsigned field = 0x38; field <= 0x44; field += 12) {
        uint32_t data = touch_get(movie, field), count = touch_get(movie, field + 4);
        if (count < 2 || count > 512 || data < 0x10000 || data > UINT32_MAX - count * 2u ||
            !void_vm_readable(data, count * 2u) || MEM16(data + (count - 1) * 2u)) continue;
        char path[512]; unsigned base = 0; int valid = 1;
        for (unsigned i = 0; i < count; ++i) {
            unsigned c = MEM16(data + i * 2u);
            if (c > 127) { valid = 0; break; }
            if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
            path[i] = (char)c;
            if (c == '/' || c == '\\' || c == '.') base = i + 1;
        }
        if (!valid) continue;
        /* A .swf suffix belongs to the basename, while Unreal paths use '.'. */
        if (count > 5 && !strcmp(path + count - 5, ".swf")) {
            path[count - 5] = 0; base = 0;
            for (unsigned i = 0; path[i]; ++i)
                if (path[i] == '/' || path[i] == '\\' || path[i] == '.') base = i + 1;
        }
        if (!strcmp(path + base, "pausepc")) return 1;
    }
    return 0;
}
static void touch_menu_save_rows(uint32_t sprite, void_menu_sample *out)
{
    /* character local matrix starts at +50 (10D79AA0 / 10D95BE0).
     * The six floats are [a,c,tx,b,d,ty], with translations in twips.
     * Stock SelectSaveSlot copies SlotN._y to SaveLoadHighlight._y.
     * Read that result; never write selectorPos or call a guest handler. */
    out->save_snapshot = 1;
    uint32_t holder = touch_menu_child(sprite, "SlotHolder");
    uint32_t highlight = touch_menu_child(sprite, "SaveLoadHighlight");
    if (!touch_menu_sprite(holder) || !touch_menu_visible(holder) ||
        !touch_menu_visible(sprite) || !touch_member(highlight, 100)) return;
    float selected_y = MEMF(highlight + 100) / 20;
    uint32_t data = touch_get(holder, 140), count = touch_get(holder, 144);
    if (!data || count > 4096 || data > UINT32_MAX - count * 8u ||
        !void_vm_readable(data, count * 8u)) return;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t slot = touch_get(data + i * 8, 4);
        if (!MEM8(data + i * 8) || !touch_menu_sprite(slot) || !touch_menu_visible(slot) ||
            !touch_member(slot, 100) || !touch_member(slot, 40)) continue;
        uint32_t name = MEM8(slot + 28) == 0xFF ? touch_get(slot, 40) : slot + 29;
        char text[12];
        if (!void_vm_readable(name, sizeof text)) continue;
        memcpy(text, GPTR(name), sizeof text); text[11] = 0;
        if (strncmp(text, "Slot", 4) || text[4] < '0' || text[4] > '9') continue;
        unsigned id = 0, j = 4;
        for (; j < 11 && text[j] >= '0' && text[j] <= '9'; ++j)
            id = id * 10 + (unsigned)(text[j] - '0');
        if (text[j] || id > 4095) continue;
        float y = MEMF(slot + 100) / 20;
        if (!isfinite(y) || y < 150 || y > 570) continue;
        int row = (int)lroundf((y - 164) / 22.75f);
        if (row < 0 || row >= 18 || fabsf(y - (164 + row * 22.75f)) > .3f) continue;
        out->save_rows[row] = (int)id + 1;
        out->save_slots[row] = slot;
        if (isfinite(selected_y) && fabsf(selected_y - y) < .3f)
            out->save_selected = (int)id + 1;
    }
}
/* Published by the VM owner; JNI must never inspect guest memory itself. */
static int touch_menu_page;
int void_bioshock_menu_page(void) { return __atomic_load_n(&touch_menu_page, __ATOMIC_ACQUIRE); }
extern int void_port_menu_layout; /* bioshock_settings.c */
#ifdef UT3_ANDROID_APP
JNIEXPORT jint JNICALL Java_org_bioshock2_port_GameActivity_nativeUiMenuPage(JNIEnv *env, jclass cls)
{
    (void)env; (void)cls;
    return __atomic_load_n(&touch_menu_page, __ATOMIC_ACQUIRE);
}
JNIEXPORT void JNICALL Java_org_bioshock2_port_GameActivity_nativeUiMenuLog(JNIEnv *env, jclass cls, jstring message)
{
    (void)cls;
    if (!message) return;
    const char *text = (*env)->GetStringUTFChars(env, message, NULL);
    if (!text) return;
    void_log("%s", text);
    (*env)->ReleaseStringUTFChars(env, message, text);
}
#endif
static int touch_menu_sample_read(uint32_t movie, void_menu_sample *out)
{
    memset(out, 0, sizeof *out);
    if (!void_machine_is_owned() || !movie) return 0;
    uint32_t engine = touch_get(0x1183F600u, 0), client = touch_get(engine, 0x44);
    uint32_t data = touch_get(client, 0x3C), count = touch_get(client, 0x40);
    if (!count || count > 64) return 0;
    uint32_t viewport = touch_get(data, 0), input = touch_get(viewport, 0x7C);
    data = touch_get(input, 0x7C0); count = touch_get(input, 0x7C4);
    if (!count || count > 4096 || !data || data > UINT32_MAX - count * 8u ||
        !touch_member(data, (count - 1) * 8u + 4)) return 0;
    char *context = touch_name(touch_get(data + (count - 1) * 8u, 0));
    int pause = context && !strcmp(context, "PauseUIActive"); free(context);
    /* Recheck the top movie; never reinterpret an inactive lower pause movie. */
    uint32_t gui = touch_object_property(viewport, "GUIController");
    uint32_t offset = touch_typed_property(touch_class(gui), "PlayingMovies", "ArrayProperty");
    data = offset ? touch_get(gui, offset) : 0; count = offset ? touch_get(gui, offset + 4) : 0;
    if (!pause || !count || count > 64 || !touch_member(data, (count - 1) * 4u) ||
        touch_get(data, (count - 1) * 4u) != movie || !touch_menu_pause_file(movie)) return 0;
    uint32_t root = touch_get(movie, 0x120), sprite = touch_get(root, 12);
    if (touch_get(root, 0) != 0x114EC82Cu || !touch_menu_sprite(sprite)) return 0;
    uint32_t frame = touch_get(sprite, 168);
    if (frame >= PORT_MENU_FRAME) return 0;
    out->movie = movie; out->frame = (int)frame + 1; out->pause = 1;
    out->clear = touch_menu_hidden_clip(sprite, "ConfirmBox");
    if (out->frame == PORT_MENU_FRAME) { /* the port's page has no dialog of its own */
        out->clear = out->clear || !touch_menu_child(sprite, "ConfirmBox");
        out->port_layout = __atomic_load_n(&void_port_menu_layout, __ATOMIC_ACQUIRE);
    }
    if (out->frame == 3)
        out->clear = out->clear && touch_menu_hidden_clip(sprite, "ConfirmDeleteSaveScreen") &&
            touch_menu_hidden_clip(sprite, "ConfirmSaveScreen");
    if (out->frame == 7)
        out->clear = out->clear && touch_menu_hidden_clip(sprite, "GraphicsChangePopup");
    uint32_t hint = touch_menu_child(sprite, "DeleteASave");
    uint32_t text = touch_menu_child(hint, "DeleteASaveLabel");
    out->delete_visible = touch_menu_visible(sprite) && touch_menu_visible(hint) && touch_menu_visible(text);
    if (out->frame == 3 && out->clear) touch_menu_save_rows(sprite, out);
    return 1;
}
int void_bioshock_menu_sample(uint32_t movie, void_menu_sample *out)
{
    int valid = touch_menu_sample_read(movie, out);
    __atomic_store_n(&touch_menu_page, valid ? out->frame : 0, __ATOMIC_RELEASE);
    return valid;
}
