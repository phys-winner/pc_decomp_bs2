/* Input state: what Android touch controls (or a test script) produce, kept
 * as Win32 virtual keys, DirectInput scan codes, a relative mouse and an
 * absolute cursor. Host threads record events; guest message APIs and
 * DirectInput read them under the machine lock. */
#include "host.h"
#include "input.h"
#include "bs2_config.h"
#include "touch_tap.h"
#include "touch_menu_state.h"
#include <math.h>
#include <stdio.h>
#ifdef UT3_ANDROID_APP
#include <jni.h>
#endif

static pthread_mutex_t input_lock = PTHREAD_MUTEX_INITIALIZER;
static int pad_present;
static int screen_w = 1280, screen_h = 720;
static int cursor_x = 640, cursor_y = 360;
static int cursor_clip_active;
static int32_t cursor_clip[4];
static int pointer_seen;
static uint64_t pointer_moved_ns;
static uint8_t vk_down[256], vk_toggle[256];
static uint8_t dik_down[256];
static uint8_t physical_keys[256], touch_keys[256], touch_key_ledger[256];
/* A short Android FORWARD_DEL can arrive entirely between guest ticks.
 * BS2 reads VK_DELETE in 10941353 after SetKeyboardState(zeros). Keep a
 * released menu press until two real reads, with a bounded no-reader exit. */
static uint64_t delete_started, delete_context, delete_binding;
static unsigned delete_polls;
static int delete_released;
static uint8_t physical_buttons[8], touch_buttons[8], touch_button_ledger[8];
/* UI intent may be released before its ordered DOWN reaches the guest. */
static uint8_t ui_mouse_buttons[8];
static uint8_t touch_key_latched[256], touch_mouse_latched[8];
static int touch_dispatch;
static float touch_remainder_x, touch_remainder_y;
/* DirectInput mouse X/Y records carry 1/MOUSE_SUBCOUNTS counts. The lifted
 * consumer scales its per-axis gains by the same exact power of two (seam
 * 0x10D9EEAD in tools/lift_game.py), so a whole count yields the original
 * float, while touch look keeps the fraction of a count that used to wait for
 * the next whole step (one count turns the camera 0.34 degrees). Touch look
 * reaches the game as one X and one Y record per read; the cursor and window
 * messages keep whole counts. */
#if BS2_BS1_HOOKS
#define MOUSE_SUBCOUNTS 16
#else
/* BS2 has no BS1 lift seam that divides the consumer gain by sixteen. */
#define MOUSE_SUBCOUNTS 1
#endif
#define TOUCH_LOOK_LIMIT (1 << 24)
static int32_t touch_look_x, touch_look_y, touch_whole_x, touch_whole_y;
float void_input_mouse_record_unit(void) { return 1.0f / MOUSE_SUBCOUNTS; }
static int32_t touch_mouse_dx, touch_mouse_dy;
static int16_t touch_stick_x, touch_stick_y;
/* Held action bits from Java; bit 27 is BioShock's PC weapon-selection Shift. */
#define TOUCH_ACTION_BITS 32u
#define TOUCH_PICKER (1u << 27)
static uint16_t touch_pad_buttons;
/* The HUD radial pauses the game. The shoulder stays down until the VM pump
 * closes the movie, so a lost release cannot leave ForcePause stuck. */
static int radial_commit, radial_close_pending, radial_reopen;
static int radial_mode = -1, radial_mode_request = -1;
extern void void_bioshock_radial_close(int commit) __attribute__((weak));
extern void void_bioshock_radial_drive(int mode) __attribute__((weak));
static int16_t touch_right_x, touch_right_y;
static int32_t touch_gyro_x, touch_gyro_y;
/* The stick as Java sent it, before the axis dead-zone compensation, and the
 * left stick the pad last reported (look steering recomputes it per read). */
static float touch_move_x, touch_move_y;
#if !BS2_BS1_HOOKS
static uint64_t touch_move_release_serial;
#endif
/* Called under input_lock, including reset: retain a neutral edge even when
 * Android releases and resumes the stick entirely between two VM polls. */
static void touch_move_store_locked(float x, float y)
{
#if !BS2_BS1_HOOKS
    if ((touch_move_x != 0 || touch_move_y != 0) && x == 0 && y == 0)
        ++touch_move_release_serial;
#endif
    touch_move_x = x; touch_move_y = y;
}
static int16_t touch_pad_x, touch_pad_y;
static int16_t touch_pad_rx, touch_pad_ry;
/* Script details which never reset input: weapon bar slots, vehicle flags. */
static uint32_t touch_weapon_slots, touch_vehicle_flags, touch_ios_choices[2];
extern void void_touch_ios_choices(uint32_t out[2]) __attribute__((weak));
extern unsigned void_touch_inventory(uint32_t out[TOUCH_INVENTORY_WORDS], uint32_t flags) __attribute__((weak));
extern int void_touch_inventory_request(uint32_t request, uint32_t expected_class) __attribute__((weak));
static struct {
    uint32_t words[TOUCH_INVENTORY_WORDS];
    unsigned size;
    uint64_t context;
} touch_inventory;
static uint32_t weapon_item_class;
static uint64_t weapon_item_context, weapon_item_serial;
/* Weapon mailbox request waiting for the VM-owned pump; a preview is shown. */
static uint32_t weapon_pending;
static int weapon_previewing;
extern int void_touch_game_details(uint32_t out[2]) __attribute__((weak));
extern int void_bioshock_touch_enabled(void) __attribute__((weak));
/* Overlay visibility. Turning it off releases a gesture that was holding a
 * now-hidden button. Later touches still look, move, and drive the virtual pad. */
static int touch_overlay_shown(void)
{
    return !void_bioshock_touch_enabled || void_bioshock_touch_enabled();
}
extern int void_touch_weapon_request(uint32_t request) __attribute__((weak));
extern int void_touch_steer(float out[3], uint32_t *flags) __attribute__((weak));
static uint32_t touch_packet, touch_held;
/* Last touch input (input.c pad section compares it with the physical pad's). */
static uint64_t touch_active_ns;
/* WM_KEYDOWN delivered to the guest queue without a later WM_KEYUP, by the
 * posted wParam. Original WndProc 00A1139C sends InputKey(IE_Released) for
 * every WM_KEYUP, so a release ledger UP for a key the guest already saw
 * released reaches whichever original scene opened in between: the
 * MidGameMenu opened by Escape's own release closes on that second release. */
static uint8_t guest_key_down[256];
static int touch_connected;
static int touch_pad_announced;
static uint32_t touch_epoch = 1;
static int touch_blocked;
static int32_t touch_wheel;
static int32_t touch_wheel_pending;
static uint64_t touch_wheel_ready_ns;
static uint64_t touch_cursor_context;
static int touch_game_active, touch_game_seen, touch_game_logged;
static int touch_vehicle = -1;
static uint32_t touch_game_snapshot[4];
extern int void_touch_game_read(uint32_t out[4]) __attribute__((weak));
extern int void_touch_shader_menu(void) __attribute__((weak));
extern int r10_shader_warm_progress(uint32_t *done, uint32_t *total) __attribute__((weak));
extern int void_touch_gamepad_present(void) __attribute__((weak));
extern int void_touch_ui_mouse(uint32_t out[2]) __attribute__((weak));
extern int void_touch_ui_position(int x, int y) __attribute__((weak));
extern int void_touch_ui_button_state(void) __attribute__((weak));
extern void void_bioshock_settings_poll(void) __attribute__((weak));
extern int void_touch_ui_control(void) __attribute__((weak));
extern int void_touch_ui_scroll(int steps) __attribute__((weak));
extern int void_machine_is_owned(void) __attribute__((weak));
extern int void_bioshock_movie_skip(void) __attribute__((weak));
extern int void_bioshock_menu_input_flags(void) __attribute__((weak));
extern uint64_t void_bioshock_menu_input_context(void) __attribute__((weak));
static void touch_observe_game(void);
static void touch_reset_locked(void);
static void touch_key_locked(uint32_t vk, int down);
static int touch_releasing;
static int ui_logical_x, ui_logical_y, ui_waiting, ui_wait_x, ui_wait_y;
static int ui_wait_physical, ui_button_physical;
static uint32_t ui_wait_epoch;
static uint64_t ui_logical_context, ui_wait_context, ui_wait_started;
static int ui_probe_status=-1,ui_scroll_pending;
static uint64_t ui_probe_context;
static uint32_t ui_probe_epoch;
static int ui_target_clear;
static uint32_t ui_ack_x, ui_ack_y;
static uint64_t ui_ack_context;
static int ui_ack_valid;
static int ui_button_waiting, ui_button_expected, ui_button_x, ui_button_y;
static uint32_t ui_button_epoch;
static uint64_t ui_button_context, ui_button_started;
static uint64_t ui_generic_touch_until;
extern int void_bioshock_tap_sample(void_tap_sample *out) __attribute__((weak));
extern int void_bioshock_menu_sample(uint32_t movie, void_menu_sample *out) __attribute__((weak));
static float menu_min_raw_height = 48;
/* Pump-owned capture: one ordered PROBE through its END, not one JNI call. */
static struct {
    int active, start_x, start_y, target_x, target_y, slider, dragged;
    int left, top, right, bottom;
} menu_contact;

/* Stage rectangles are converted to raw cursor coordinates, with a one-stage
 * pixel inset to keep Flash inside the button despite truncation on Notify. */
static int menu_raw_rect(const void_tap_sample *tap, float l, float t, float r, float b, int out[4])
{
    if (!isfinite(tap->stage_scale[0]) || !isfinite(tap->stage_scale[1]) ||
        !isfinite(tap->stage_y_offset) || fabsf(tap->stage_y_offset)>32768 ||
        tap->stage_scale[0]<.001f || tap->stage_scale[1]<.001f ||
        tap->stage_scale[0]>64 || tap->stage_scale[1]>64) return 0;
    float sx=tap->stage_scale[0], sy=tap->stage_scale[1];
    out[0]=(int)ceilf((l+1)/sx); out[1]=(int)ceilf((t+1-tap->stage_y_offset)/sy);
    out[2]=(int)floorf((r-1)/sx); out[3]=(int)floorf((b-1-tap->stage_y_offset)/sy);
    return out[0]>=0 && out[1]>=0 && out[2]<tap->width && out[3]<tap->height &&
        out[0]<=out[2] && out[1]<=out[3];
}
static int menu_clamp(int v, int lo, int hi) { return v<lo?lo:v>hi?hi:v; }
static void menu_candidate(const void_tap_sample *tap, float l, float t, float r, float b,
                           int x, int y, float radius, float *best, int *ties,
                           int *tx, int *ty, int *selected, int id)
{
    int rect[4];
    if(!menu_raw_rect(tap,l,t,r,b,rect))return;
    float raw_l=l/tap->stage_scale[0], raw_r=r/tap->stage_scale[0];
    float raw_t=(t-tap->stage_y_offset)/tap->stage_scale[1];
    float raw_b=(b-tap->stage_y_offset)/tap->stage_scale[1];
    float dx=x<raw_l?raw_l-x:x>raw_r?x-raw_r:0;
    float dy=y<raw_t?raw_t-y:y>raw_b?y-raw_b:0;
    float distance=dx*dx+dy*dy;
    if(distance>radius*radius)return;
    if(distance<*best-.001f) {
        *best=distance;*ties=1;*tx=menu_clamp(x,rect[0],rect[2]);
        *ty=menu_clamp(y,rect[1],rect[3]);*selected=id;
    } else if(fabsf(distance-*best)<.001f) ++*ties;
}
static void menu_capture(const void_tap_sample *tap, const void_menu_sample *menu, int x, int y)
{
    memset(&menu_contact,0,sizeof menu_contact);
    menu_contact.active=1; menu_contact.start_x=menu_contact.target_x=x;
    menu_contact.start_y=menu_contact.target_y=y; menu_contact.slider=-1;
    if(!menu->pause || !menu->clear || menu->movie!=tap->movie) return;
    int rect[4], hit=void_menu_hit(tap,menu,x,y,menu_min_raw_height);
    int row=void_menu_save_row(tap,menu,x,y);
    float best=1e30f, radius=menu_min_raw_height*(10.f/48.f);
    int ties=0, tx=x, ty=y, selected=-1;
    if(!isfinite(tap->stage_scale[0]) || !isfinite(tap->stage_scale[1]) ||
       !isfinite(tap->stage_y_offset) || tap->stage_scale[0]<.001f || tap->stage_scale[1]<.001f ||
       tap->stage_scale[0]>64 || tap->stage_scale[1]>64 || fabsf(tap->stage_y_offset)>32768) return;
    int sx=(int)((double)x*tap->stage_scale[0]);
    int sy=(int)((double)y*tap->stage_scale[1]+tap->stage_y_offset);
    if(menu->frame==PORT_MENU_FRAME) { /* the port's settings page: rows, tabs, Back */
        float r[4];
        for(int i=0;i<PORT_MENU_TARGETS;i++) {
            int kind=port_menu_target(menu->port_layout,i,r);
            if(!kind)continue;
            if(port_menu_inside(r,(float)sx,(float)sy)) {
                if(kind<0 && menu_raw_rect(tap,r[0],r[1],r[2],r[3],rect)) {
                    menu_contact.slider=i; memcpy(&menu_contact.left,rect,sizeof rect);
                }
                return;
            }
            menu_candidate(tap,r[0],r[1],r[2],r[3],x,y,radius,&best,&ties,&tx,&ty,&selected,i);
        }
        if(ties!=1)return;
        menu_contact.target_x=tx; menu_contact.target_y=ty;
        if(port_menu_target(menu->port_layout,selected,r)<0 && menu_raw_rect(tap,r[0],r[1],r[2],r[3],rect)) {
            menu_contact.slider=selected; memcpy(&menu_contact.left,rect,sizeof rect);
        }
        return;
    }
    /* Treat all listed stock hits as occupied, even if availability is not
     * exposed by the snapshot. This is conservative for hidden/disabled rows. */
    for(unsigned i=0;i<sizeof menu_other_hits/sizeof *menu_other_hits;i++) {
        if(menu_other_hits[i].frame!=menu->frame)continue;
        if(sx>=menu_other_hits[i].left && sx<=menu_other_hits[i].right &&
           sy>=menu_other_hits[i].top && sy<=menu_other_hits[i].bottom)return;
        if(!hit && row<0)
            menu_candidate(tap,menu_other_hits[i].left,menu_other_hits[i].top,
                           menu_other_hits[i].right,menu_other_hits[i].bottom,
                           x,y,radius,&best,&ties,&tx,&ty,&selected,-1);
    }
    if(menu->frame==3 || menu->frame==4 || menu->frame==19) for(int i=0;i<18;i++)
        if(sx>=menu_save_hits[i][0] && sx<=menu_save_hits[i][2] &&
           sy>=menu_save_hits[i][1] && sy<=menu_save_hits[i][3])return;
    for(unsigned i=0;i<sizeof menu_slider_hits/sizeof *menu_slider_hits;i++) {
        if(menu_slider_hits[i].frame!=menu->frame ||
           !menu_raw_rect(tap,menu_slider_hits[i].left,menu_slider_hits[i].top,
                          menu_slider_hits[i].right,menu_slider_hits[i].bottom,rect)) continue;
        if(hit==-1 && sx>=menu_slider_hits[i].left && sx<=menu_slider_hits[i].right &&
           sy>=menu_slider_hits[i].top && sy<=menu_slider_hits[i].bottom) {
            menu_contact.slider=(int)i; memcpy(&menu_contact.left,rect,sizeof rect); return;
        }
        if(!hit && row<0) menu_candidate(tap,menu_slider_hits[i].left,menu_slider_hits[i].top,
            menu_slider_hits[i].right,menu_slider_hits[i].bottom,x,y,radius,&best,&ties,&tx,&ty,&selected,(int)i);
    }
    if(hit || row>=0) return; /* Never snap an existing known hit. */
    if(menu->frame==3 && menu->save_snapshot) for(int i=0;i<18;i++) {
        if(menu->save_rows[i]<=1 || !menu->save_slots[i])continue;
        menu_candidate(tap,menu_save_hits[i][0],menu_save_hits[i][1],menu_save_hits[i][2],menu_save_hits[i][3],
                       x,y,radius,&best,&ties,&tx,&ty,&selected,-1);
    }
    if(menu->frame==3 || menu->frame==4 || menu->frame==19) {
        float half=fmaxf(11.5f,menu_min_raw_height*tap->stage_scale[1]*.5f);
        if(menu->delete_visible)
            menu_candidate(tap,199,602.5f-half,1090,602.5f+half,x,y,radius,&best,&ties,&tx,&ty,&selected,-1);
        half=fmaxf(11.f,menu_min_raw_height*tap->stage_scale[1]*.5f);
        menu_candidate(tap,529,675.5f-half,745,675.5f+half,x,y,radius,&best,&ties,&tx,&ty,&selected,-1);
    }
    if(ties!=1)return;
    menu_contact.target_x=tx; menu_contact.target_y=ty; menu_contact.slider=selected;
    if(selected>=0 && menu_raw_rect(tap,menu_slider_hits[selected].left,menu_slider_hits[selected].top,
                                   menu_slider_hits[selected].right,menu_slider_hits[selected].bottom,rect))
        memcpy(&menu_contact.left,rect,sizeof rect);
}
void void_input_menu_geometry(float min_raw_height)
{
    if (!isfinite(min_raw_height) || min_raw_height <= 0 || min_raw_height > 32768) return;
    pthread_mutex_lock(&input_lock);
    menu_min_raw_height = min_raw_height;
    pthread_mutex_unlock(&input_lock);
}
static int tap_legacy, ui_button_buffered, ui_button_polled;
static uint32_t ui_button_sequence;
static uint64_t ui_button_frame, input_frame;
static struct {
    int active, ready, probe, x, y, read, read_mask, logged;
    int menu_checked, menu_frame, suppressed;
    uint32_t seq[4], movie;
    int exact[4], delta[4];
    int count, iters, before[2], before_known[2], sent[2], width, height;
    int flash[2];
    float scale[2], post_gain[2];
    uint64_t frame, started, binding;
    float gain[2];
    int gain_known;
} ui_tap;
static int tap_axis_valid, tap_axis, tap_axis_delta, tap_axis_tag = -1;
static int tap_flash_valid, tap_flash_axis;
#if !BS2_BS1_HOOKS
#include "bioshock_mouse_bs2.h"
static mouse_steer physical_steer;
#endif
static uint32_t tap_flash_movie;
/* Zero when no motion is outstanding; survives replacement/coalescing. */
static uint64_t ui_motion_progress;
/* Effective Flash pixels per post-gain requested pixel, scoped to this movie
 * and both render/movie extents. Keep calibration across contacts, not resizes. */
static struct {
    uint32_t movie;
    int width, height, screen_w, screen_h, valid[2], origin[2], span[2];
    float scale[2], gain[2];
} tap_calibration;

/* Called by the existing Android Present notification, on any render thread. */
void void_input_frame_presented(void)
{ __atomic_add_fetch(&input_frame, 1, __ATOMIC_RELEASE); }

/* The existing two post-gain seams also sample immediately BEFORE a tagged
 * ABS/correction axis reaches Flash. This isolates HOME and any Y offset from
 * the measured delta, without splitting the four-record HOME/ABS sequence. */
float void_input_menu_axis(int axis, float original)
{
    void_tap_sample sample = {.gain = {1, 1}};
    pthread_mutex_lock(&input_lock);
    int tag = tap_axis_tag;
    int observe = ui_tap.active && tag >= 0 && tap_axis == axis &&
        (ui_tap.count == 2 || tag >= 2);
    pthread_mutex_unlock(&input_lock);
    /* Reflection reads belong to the VM owner, outside input_lock. */
    int known = observe && void_bioshock_tap_sample && void_bioshock_tap_sample(&sample);
    pthread_mutex_lock(&input_lock);
    if (observe && ui_tap.active && tap_axis_tag == tag && sample.movie == ui_tap.movie && known) {
        ui_tap.before[axis] = axis ? sample.y : sample.x;
        ui_tap.before_known[axis] = 1;
        if (ui_tap.count == 4) tap_calibration.origin[axis] = ui_tap.before[axis];
    }
    if (observe && ui_tap.sent[axis])
        ui_tap.post_gain[axis] = (axis ? -original : original) / ui_tap.sent[axis];
    /* Carry only this consumed record to the final Flash axis boundary.
     * GUI sensitivity/scaling can still change it after the DI gain seam. */
    tap_flash_valid = observe && known && sample.movie == ui_tap.movie;
    tap_flash_axis = axis; tap_flash_movie = sample.movie;
    if (tap_axis_valid && tap_axis == axis) {
        tap_axis_valid = 0;
        original = (float)tap_axis_delta;
    }
    if (tap_axis == axis) tap_axis_tag = -1;
    pthread_mutex_unlock(&input_lock);
    return original;
}
/* The final original FlashMovie axis handler owns viewport pixels. Correct
 * only a tagged record (a touch, or the menu steering of a real mouse) for that
 * exact movie, after all upstream gains. No gameplay record can arm this seam. */
float void_input_menu_flash_axis(uint32_t movie, unsigned key, float original)
{
    pthread_mutex_lock(&input_lock);
    if (tap_flash_valid && ui_tap.active && movie == tap_flash_movie && movie == ui_tap.movie &&
        key == (tap_flash_axis ? 0xE5u : 0xE4u) &&
        movie <= UINT32_MAX - 0x108u && void_vm_readable(movie + 0x100u, 8)) {
        int current = (int)MEM32(movie + (tap_flash_axis ? 0x104u : 0x100u));
        int extent = tap_flash_axis ? ui_tap.height : ui_tap.width;
        if (current >= 0 && current <= extent)
            original = (float)(tap_flash_axis ? current - ui_tap.y : ui_tap.x - current);
        tap_flash_valid = 0;
    }
#if !BS2_BS1_HOOKS
    if (physical_steer.reading && key == (physical_steer.reading == 2 ? 0xE5u : 0xE4u)) {
        int axis = physical_steer.reading - 1;
        original = movie == physical_steer.movie && movie <= UINT32_MAX - 0x108u && void_vm_readable(movie + 0x100u, 8) ?
            mouse_steer_rest(&physical_steer, axis, (int)MEM32(movie + 0x100u + 4u * (unsigned)axis)) : 0;
        physical_steer.reading = 0;
    }
#endif
    pthread_mutex_unlock(&input_lock);
    return original;
}

/* VK_ESCAPE held across a short Prelude tap so GetKeyState and the binding both see it. */
static uint64_t movie_escape_until;
/* A bounded menu mailbox, drained through key_locked/mouse_wheel_locked just
 * like physical input. Repeated navigation waits for real guest input reads;
 * one-shot visible hints also have a bounded release without a poll. */
enum { MENU_KEYS=64, MENU_WHEEL=128, MENU_HORIZONTAL=256, MENU_VERTICAL=512,
       MENU_WHEEL_UP=256, MENU_WHEEL_DOWN=257, MENU_QUEUE=128 };
static uint16_t menu_queue[MENU_QUEUE];
static int menu_head,menu_count,menu_current=-1,menu_phase,menu_polled,menu_classic;
static uint64_t menu_started,menu_context,menu_mouse_serial,menu_hover_serial;
static uint64_t menu_binding_context,ui_probe_binding_context;
static uint32_t menu_epoch;
static int menu_hint_key, menu_hint_frame;
static uint32_t menu_hint_movie;
static int menu_current_hint, menu_cancelled;
static unsigned menu_delete_polls;
static int menu_delete_reader, menu_delete_up_wait, menu_delete_vk_required;
/* Separate from the finger/probe deadline and renewed for each Delete pulse. */
static uint64_t menu_delete_started;
static struct {
    int valid, x, y, row, id;
    uint32_t movie, slot, epoch;
    uint64_t context, binding;
} menu_save_hover;
static struct {
    int row, id;
    uint32_t movie, slot, epoch;
    uint64_t context, binding;
} menu_delete_target;
static uint32_t ui_probe_save_slot;
static int ui_probe_save_id, ui_probe_save_selected;
/* A row hold must generate a new rollOut/rollOver even when Flash already
 * has this point. Only this intent owns these moves; hints never use them. */
static struct {
    int phase, row, id, x, y;
    uint32_t movie, slot, epoch;
    uint64_t binding, context, started, frame;
    float scale[2], offset;
} menu_save_select;

/* Mailbox bookkeeping only; pointer deadlines use consumption clocks. */
static uint64_t menu_transaction_started;

static int menu_delete_target_matches(const void_menu_sample *sample, uint64_t binding)
{
    int row=menu_delete_target.row;
    return sample->pause && sample->clear && sample->frame==3 && sample->save_snapshot &&
        sample->movie==menu_delete_target.movie && menu_delete_target.epoch==touch_epoch &&
        menu_delete_target.context==touch_cursor_context && menu_delete_target.binding==binding &&
        row>=0 && row<18 && menu_delete_target.id>1 && sample->save_selected==menu_delete_target.id &&
        sample->save_rows[row]==menu_delete_target.id && sample->save_slots[row]==menu_delete_target.slot;
}

/* Both Delete gestures enter this mailbox with the same live SlotN checks.
 * The hint obtains row/id/slot from SaveLoadHighlight, never from a cursor warp. */
static int menu_save_delete_locked(const void_menu_sample *sample, uint64_t binding,
                                   uint64_t context, int row, int id, uint32_t slot)
{
    if (menu_classic || touch_blocked || !sample->pause || !sample->clear ||
        !sample->save_snapshot || sample->frame != 3 || !sample->delete_visible ||
        context != touch_cursor_context || row < 0 || row >= 18 || id <= 1 || !slot ||
        sample->save_selected != id || sample->save_rows[row] != id || sample->save_slots[row] != slot ||
        menu_count >= MENU_QUEUE || (menu_current >= 0 && (menu_current != 0x2E || !menu_current_hint)) ||
        (menu_count && (menu_hint_key != 0x2E || !menu_delete_target_matches(sample, binding)))) return 0;
    menu_delete_target.row=row; menu_delete_target.id=id; menu_delete_target.slot=slot;
    menu_delete_target.movie=sample->movie; menu_delete_target.context=context;
    menu_delete_target.binding=binding; menu_delete_target.epoch=touch_epoch;
    menu_context=context; menu_epoch=touch_epoch; menu_binding_context=binding;
    menu_hover_serial=menu_mouse_serial;
    menu_queue[(menu_head+menu_count++)%MENU_QUEUE]=0x2E;
    menu_hint_key=0x2E; menu_hint_movie=sample->movie; menu_hint_frame=sample->frame;
    menu_delete_vk_required=1;
    if (!menu_delete_started) menu_delete_started=void_monotonic_ns();
    return 1;
}
static void menu_service_locked(void);
static void menu_watchdog_locked(void);
/* Invalidate the current batch on cancellation. Old-epoch events remain
 * discarded, but a fresh contact or the next VM pump is free to proceed. */
static void menu_resume_locked(void)
{
    if (menu_cancelled) { touch_blocked = 0; menu_cancelled = 0; }
}
static void menu_cancel_locked(void)
{
    touch_reset_locked();
    touch_blocked = 1; menu_cancelled = 1;
}
#define UI_PROBE UINT32_C(0x40000000)
#define UI_SCROLL UINT32_C(0x40000001)
#define UI_SCROLL_ACK UINT32_C(0x40000002)
#define UI_END UINT32_C(0x40000003)
#define UI_SAVE_DELETE UINT32_C(0x40000004)
/* Pressed since the last snapshot: a tap shorter than a frame (a touch
 * button, a slow map frame) is still seen once by a game that polls with
 * GetDeviceState, as GetAsyncKeyState's "pressed since" bit does on Windows. */
static uint8_t dik_latched[256], mouse_latched[8];
static int32_t mouse_dx, mouse_dy, mouse_dz;
static uint8_t mouse_buttons[8];
static uint64_t physical_mouse_ns;
/* Last physical pointer input survives button/capture/context cleanup. */
static uint64_t physical_pointer_owner_ns;
/* Cursor rendering walks ALL PlayingMovies. The seam runs after rendering
 * each movie, before selecting/drawing its software cursor. No guest writes. */
int void_input_hide_menu_cursor(void)
{
    pthread_mutex_lock(&input_lock);
    /* A finger needs no cursor in any context, not only in menus: the second DLC opens its map with the title movie
     * still mounted, the context turns to play (2) or unknown (1) and the movie's cursor came back over the video. */
    int hide = (touch_game_active || touch_game_seen) &&
        (!physical_pointer_owner_ns || touch_active_ns >= physical_pointer_owner_ns);
    static int previous = -1;
    if (hide != previous) {
        void_log("[gen14] menu cursor=%s", hide ? "touch-hidden" : "physical");
        previous = hide;
    }
    pthread_mutex_unlock(&input_lock);
    return hide;
}


static uint64_t physical_mouse_context;
static unsigned physical_mouse_seen_buttons, physical_mouse_target_buttons;
static float physical_mouse_x_fraction, physical_mouse_y_fraction;
static int32_t physical_mouse_look_x, physical_mouse_look_y;
static int32_t physical_mouse_dx, physical_mouse_dy;
static uint32_t sequence;

#define RING 256
typedef struct { void_input_event e[RING]; uint8_t touch[RING]; int head, count, overflow; } ring_t;
static ring_t key_ring, mouse_ring;

typedef struct { uint32_t msg, wparam, lparam; int touch; uint64_t context; } pending_t;
static pending_t pending[512];
static int pending_count;
static int ui_message(uint32_t message)
{ return (message>=UI_PROBE && message<=UI_SAVE_DELETE) || (message>=0x200u && message<=0x208u); }

static int pointer_ui_message(pending_t event)
{
    return touch_game_active && (event.context & 3u) == 3u && (ui_message(event.msg) ||
        (!event.touch && event.msg >= 0x20Au && event.msg <= 0x20Cu));
}

static void clip_bounds_locked(int32_t rect[4])
{
    rect[0] = rect[1] = 0; rect[2] = screen_w; rect[3] = screen_h;
    if (!cursor_clip_active) return;
    if (cursor_clip[0] > rect[0]) rect[0] = cursor_clip[0];
    if (cursor_clip[1] > rect[1]) rect[1] = cursor_clip[1];
    if (cursor_clip[2] < rect[2]) rect[2] = cursor_clip[2];
    if (cursor_clip[3] < rect[3]) rect[3] = cursor_clip[3];
    if (rect[0] > rect[2] || rect[1] > rect[3]) {
        rect[0] = rect[1] = 0; rect[2] = screen_w; rect[3] = screen_h;
    }
}

static void clamp_point_locked(int64_t x, int64_t y, int *out_x, int *out_y)
{
    int32_t rect[4]; clip_bounds_locked(rect);
    /* Ordered branches reproduce Win32's zero-width rectangle behavior:
     * below left maps to left; at/above right maps to right-1. */
    if (x < rect[0]) x = rect[0]; else if (x >= rect[2]) x = (int64_t)rect[2] - 1;
    if (y < rect[1]) y = rect[1]; else if (y >= rect[3]) y = (int64_t)rect[3] - 1;
    *out_x = x < 0 ? 0 : x >= screen_w ? screen_w - 1 : (int)x;
    *out_y = y < 0 ? 0 : y >= screen_h ? screen_h - 1 : (int)y;
}

static void clamp_cursor_locked(int64_t x, int64_t y)
{
    clamp_point_locked(x,y,&cursor_x,&cursor_y);
}

/* Private user32/input interface: host pointers, no new shared header. */
int void_input_clip_cursor(const int32_t *rect)
{
    if (rect && (rect[0] > rect[2] || rect[1] > rect[3])) return 0;
    pthread_mutex_lock(&input_lock);
    cursor_clip_active = rect != NULL;
    if (rect) memcpy(cursor_clip, rect, sizeof cursor_clip);
    clamp_cursor_locked(cursor_x, cursor_y);
    pthread_mutex_unlock(&input_lock);
    return 1;
}

void void_input_clip_bounds(int32_t rect[4])
{
    pthread_mutex_lock(&input_lock); clip_bounds_locked(rect); pthread_mutex_unlock(&input_lock);
}

void void_input_screen_size(int *w, int *h)
{
    pthread_mutex_lock(&input_lock);
    *w = screen_w; *h = screen_h;
    pthread_mutex_unlock(&input_lock);
}
void void_input_set_screen_size(int w, int h)
{
    if (w <= 0 || h <= 0) return;
    pthread_mutex_lock(&input_lock);
    int changed = screen_w != w || screen_h != h;
    /* Reset may follow a guest SetWindowPos, so its old render extent is a
     * stronger full-window clip reference than the already changed window. */
    if (cursor_clip_active && !cursor_clip[0] && !cursor_clip[1] &&
        cursor_clip[2] == screen_w && cursor_clip[3] == screen_h) {
        cursor_clip[2] = w; cursor_clip[3] = h;
    }
    screen_w = w; screen_h = h;
    /* A new backbuffer (graphics apply) must not keep a stall block forever.
     * The same size is a no-op: tests set the size often without a reset. */
    if (changed) {
        memset(&tap_calibration, 0, sizeof tap_calibration);
        if (ui_tap.active) touch_reset_locked();
        touch_blocked = 0;
    }
    clamp_cursor_locked(cursor_x, cursor_y);
    pthread_mutex_unlock(&input_lock);
}

void void_input_resize_window_clip(int x, int y, int old_w, int old_h, int w, int h)
{
    pthread_mutex_lock(&input_lock);
    if (cursor_clip_active && cursor_clip[0] == x && cursor_clip[1] == y &&
        cursor_clip[2] == (int64_t)x + old_w && cursor_clip[3] == (int64_t)y + old_h) {
        cursor_clip[0] = cursor_clip[1] = 0;
        cursor_clip[2] = w; cursor_clip[3] = h;
        clamp_cursor_locked(cursor_x, cursor_y);
    }
    pthread_mutex_unlock(&input_lock);
}

void void_input_cursor(uint32_t *x, uint32_t *y)
{
    pthread_mutex_lock(&input_lock);
    *x = (uint32_t)cursor_x; *y = (uint32_t)cursor_y;
    pthread_mutex_unlock(&input_lock);
}

int void_input_pointer(uint32_t *x, uint32_t *y, uint64_t *moved_ns)
{
    pthread_mutex_lock(&input_lock);
    *x = (uint32_t)cursor_x; *y = (uint32_t)cursor_y; *moved_ns = pointer_moved_ns;
    int seen = pointer_seen;
    pthread_mutex_unlock(&input_lock);
    return seen;
}

void void_input_set_cursor(int x, int y)
{
    pthread_mutex_lock(&input_lock);
    clamp_cursor_locked(x, y);
    pthread_mutex_unlock(&input_lock);
}

/* Playtest B diagnostic: guest keyboard reads (GetKeyState, DI state, DI data, DI not acquired). */
unsigned void_input_polls[4];
int16_t void_input_key_state(uint32_t vk)
{
    pthread_mutex_lock(&input_lock);
    ++void_input_polls[0];
    vk &= 255u;
    if (menu_current>=0 && menu_current<256 && (vk&255u)==(unsigned)menu_current)
        menu_polled=1;
    int16_t s = (int16_t)((vk_down[vk & 0xFF] ? 0x8000 : 0) | (vk_toggle[vk & 0xFF] & 1));
    if (vk == 0x2E && s < 0 && delete_started && delete_polls < 2) ++delete_polls;
    if (vk == 0x2E && s < 0 && menu_current == 0x2E && menu_phase == 1 && menu_delete_polls < 2)
        ++menu_delete_polls;
    if (vk == 0x2E) {
        menu_delete_reader = 1;
        if (s >= 0) menu_delete_up_wait = 0;
        void_log("[delete-input] VK_DELETE read down=%d", s < 0);
    }
    pthread_mutex_unlock(&input_lock);
    return s;
}

int16_t void_input_key_state_peek(uint32_t vk)
{
    pthread_mutex_lock(&input_lock);
    vk &= 255u;
    int16_t state = (int16_t)((vk_down[vk] ? 0x8000 : 0) | (vk_toggle[vk] & 1));
    pthread_mutex_unlock(&input_lock);
    return state;
}

void void_input_set_keyboard(const uint8_t keys[256])
{
    pthread_mutex_lock(&input_lock);
    /* SetKeyboardState changes a Windows thread's key state, never the DI
     * device. Preserve host-owned holds when BS2 clears its thread state at
     * 109403B7, before the original GetKeyState edge loop at 10941320.
     * Otherwise a queued DOWN looks released to that loop on every tick. */
    for (int i = 0; i < 256; ++i) {
        int held = physical_keys[i] || touch_keys[i] || (i == 0x2E && delete_released);
        vk_down[i] = (uint8_t)((keys[i] >> 7) || held);
        vk_toggle[i] = (uint8_t)(keys[i] & 1);
    }
    vk_down[0x10] |= vk_down[0xA0] | vk_down[0xA1];
    vk_down[0x11] |= vk_down[0xA2] | vk_down[0xA3];
    vk_down[0x12] |= vk_down[0xA4] | vk_down[0xA5];
    pthread_mutex_unlock(&input_lock);
}

uint32_t void_input_vk_char(uint32_t vk)
{
    int shift = vk_down[0x10] != 0;
    if (vk >= 'A' && vk <= 'Z') return shift ? vk : vk + 32;
    if (vk >= '0' && vk <= '9') return vk;
    switch (vk) {
    case 0x20: return ' ';
    case 0x0D: return '\r';
    case 0x08: return 8;
    case 0x1B: return 27;
    case 0x09: return '\t';
    case 0xBD: return shift ? '_' : '-';
    case 0xBB: return shift ? '+' : '=';
    case 0xBE: return shift ? '>' : '.';
    case 0xBC: return shift ? '<' : ',';
    case 0xBF: return shift ? '?' : '/';
    case 0xBA: return shift ? ':' : ';';
    case 0xDE: return shift ? '"' : '\'';
    case 0xC0: return shift ? '~' : '`';
    default: return 0;
    }
}

/* Virtual key -> DirectInput scan code (DIK_*). */
uint32_t void_vk_to_dik(uint32_t vk)
{
    static const uint8_t letters[26] = {
        0x1E,0x30,0x2E,0x20,0x12,0x21,0x22,0x23,0x17,0x24,0x25,0x26,0x32,
        0x31,0x18,0x19,0x10,0x13,0x1F,0x14,0x16,0x2F,0x11,0x2D,0x15,0x2C };
    static const uint8_t digits[10] = { 0x0B,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0A };
    if (vk >= 'A' && vk <= 'Z') return letters[vk - 'A'];
    if (vk >= '0' && vk <= '9') return digits[vk - '0'];
    if (vk >= 0x70 && vk <= 0x79) return 0x3B + (vk - 0x70);   /* F1..F10 */
    static const uint8_t numpad[10] = {0x52,0x4F,0x50,0x51,0x4B,0x4C,0x4D,0x47,0x48,0x49};
    if (vk >= 0x60 && vk <= 0x69) return numpad[vk - 0x60];
    switch (vk) {
    case 0x90: return 0x45;   /* NUMLOCK */
    case 0x91: return 0x46;   /* SCROLL */
    case 0x14: return 0x3A;   /* CAPSLOCK */
    case 0x2C: return 0xB7;   /* SYSRQ */
    case 0x6A: return 0x37;   /* MULTIPLY */
    case 0x6B: return 0x4E;   /* ADD */
    case 0x6C: return 0xB3;   /* SEPARATOR (DIK_NUMPADCOMMA) */
    case 0x6D: return 0x4A;   /* SUBTRACT */
    case 0x6E: return 0x53;   /* DECIMAL */
    case 0x6F: return 0xB5;   /* DIVIDE */
    case 0x0C: return 0x9C;   /* NUM_ENTER (private VK, distinct from RETURN) */
    case 0x7A: return 0x57;   /* F11 */
    case 0x7B: return 0x58;   /* F12 */
    case 0x1B: return 0x01;   /* ESCAPE */
    case 0x0D: return 0x1C;   /* RETURN */
    case 0x20: return 0x39;   /* SPACE */
    case 0x09: return 0x0F;   /* TAB */
    case 0x08: return 0x0E;   /* BACK */
    case 0x10: case 0xA0: return 0x2A;   /* LSHIFT */
    case 0xA1: return 0x36;   /* RSHIFT */
    case 0x11: case 0xA2: return 0x1D;   /* LCONTROL */
    case 0xA3: return 0x9D;   /* RCONTROL */
    case 0x12: case 0xA4: return 0x38;   /* LMENU */
    case 0xA5: return 0xB8;   /* RMENU */
    case 0x25: return 0xCB;   /* LEFT */
    case 0x26: return 0xC8;   /* UP */
    case 0x27: return 0xCD;   /* RIGHT */
    case 0x28: return 0xD0;   /* DOWN */
    case 0x21: return 0xC9;   /* PRIOR (Page Up) */
    case 0x22: return 0xD1;   /* NEXT (Page Down) */
    case 0x24: return 0xC7;   /* HOME */
    case 0x23: return 0xCF;   /* END */
    case 0x2D: return 0xD2;   /* INSERT */
    case 0x2E: return 0xD3;   /* DELETE */
    case 0xBD: return 0x0C;   /* MINUS */
    case 0xBB: return 0x0D;   /* EQUALS */
    case 0xC0: return 0x29;   /* GRAVE */
    case 0xBA: return 0x27;   /* SEMICOLON */
    case 0xDE: return 0x28;   /* APOSTROPHE */
    case 0xBC: return 0x33;   /* COMMA */
    case 0xBE: return 0x34;   /* PERIOD */
    case 0xBF: return 0x35;   /* SLASH */
    case 0xDB: return 0x1A;   /* LBRACKET */
    case 0xDD: return 0x1B;   /* RBRACKET */
    case 0xDC: return 0x2B;   /* BACKSLASH */
    case 0x13: return 0xC5;   /* PAUSE */
    default: return 0;
    }
}

static void ring_push(ring_t *r, uint32_t ofs, uint32_t data)
{
    /* Buffered DI history never blocks messages or immediate device state.
     * Preserve the unread prefix and report any omitted newer history. */
    if (r->count == RING) { r->overflow = 1; return; }
    void_input_event *e = &r->e[(r->head + r->count) % RING];
    r->touch[(r->head + r->count) % RING] = (uint8_t)(touch_dispatch != 0);
    e->ofs = ofs; e->data = data; e->time = void_tick_ms(); e->seq = ++sequence;
    ++r->count;
}

static void touch_wheel_flush_locked(void);

#if !BS2_BS1_HOOKS
static int physical_steer_unread_locked(void)
{
    if (!physical_steer.seq[0] && !physical_steer.seq[1]) return 0;
    for (int i = 0; i < mouse_ring.count; ++i) {
        uint32_t seq = mouse_ring.e[(mouse_ring.head + i) % RING].seq;
        if (seq == physical_steer.seq[0] || seq == physical_steer.seq[1]) return 1;
    }
    physical_steer.seq[0] = physical_steer.seq[1] = 0;   /* taken, or thrown away with the ring */
    return 0;
}
#endif

static int ring_take(ring_t *r, void_input_event *out, int max, int peek, int *overflow)
{
    pthread_mutex_lock(&input_lock);
    if (r == &mouse_ring) touch_wheel_flush_locked();
    if (r == &mouse_ring && (physical_mouse_look_x || physical_mouse_look_y)) {
        if (physical_mouse_look_x) ring_push(r, 0, (uint32_t)physical_mouse_look_x);
        if (physical_mouse_look_y) ring_push(r, 4, (uint32_t)physical_mouse_look_y);
        physical_mouse_look_x = physical_mouse_look_y = 0;
    }
    if (r == &mouse_ring && (touch_look_x || touch_look_y)) {
        int was = touch_dispatch;
        touch_dispatch = (int)touch_epoch;
        if (touch_look_x) ring_push(r, 0, (uint32_t)touch_look_x);
        if (touch_look_y) ring_push(r, 4, (uint32_t)touch_look_y);
        touch_dispatch = was;
        touch_look_x = touch_look_y = 0;
    }
    if (max < 0) max = 0;
    /* A HOME axis and its ABS axis must never collapse into one DI iteration.
     * The original BS2 loop requests one record; preserve that for larger reads. */
    if (r == &mouse_ring && ui_tap.active && !ui_tap.ready && max > 1) max = 1;
#if !BS2_BS1_HOOKS
    if (r == &mouse_ring && max > 1 && physical_steer_unread_locked()) max = 1;   /* the seam serves one record at a time */
#endif
    int n = r->count < max ? r->count : max;
#if !BS2_BS1_HOOKS
    if (r == &mouse_ring && !peek && out) {
        physical_steer.reading = 0;
        for (int axis = 0; n && axis < 2; ++axis)
            if (physical_steer.seq[axis] && r->e[r->head].seq == physical_steer.seq[axis]) {
                physical_steer.reading = axis + 1; physical_steer.seq[axis] = 0;
                /* The menu has closed before the game took it: no look motion in play. */
                if (!physical_steer.active || physical_steer.context != touch_cursor_context) r->e[r->head].data = 0;
            }
    }
#endif
    if (r == &mouse_ring && !peek && out && n) {
        tap_axis_valid = tap_flash_valid = 0;
        tap_axis_tag = -1;
        for (int i = 0; i < n; ++i) {
            void_input_event *e = &r->e[(r->head+i)%RING];
            for (int j = 0; ui_tap.active && j < ui_tap.count; ++j) if (e->seq == ui_tap.seq[j]) {
                tap_axis_valid = ui_tap.exact[j]; tap_axis = j & 1;
                tap_axis_tag = j;
                tap_axis_delta = ui_tap.delta[j];
                ui_tap.read_mask |= 1 << j;
                if (ui_motion_progress) ui_motion_progress = void_monotonic_ns();
                if (menu_save_select.phase) menu_save_select.started = void_monotonic_ns();
                if (ui_tap.read_mask == (1 << ui_tap.count) - 1) {
                    ui_tap.read = 1;
                    ui_tap.frame = __atomic_load_n(&input_frame, __ATOMIC_ACQUIRE);
                }
            }
            if (ui_button_waiting && ui_button_buffered && e->seq == ui_button_sequence) {
                ui_button_polled = 1;
                ui_button_started = menu_transaction_started = void_monotonic_ns();
                ui_button_frame = __atomic_load_n(&input_frame, __ATOMIC_ACQUIRE);
            }
        }
    }
    if (!peek && out && n && menu_current>=0) {
        for (int i=0;i<n;++i) {
            void_input_event *e=&r->e[(r->head+i)%RING];
            if ((r==&key_ring && menu_current<256 && e->ofs==void_vk_to_dik((uint32_t)menu_current) &&
                 !!(e->data&128u)==(menu_phase==1)) ||
                (r==&mouse_ring && menu_current>=256 && e->ofs==8)) menu_polled=1;
        }
    }
    if (r==&mouse_ring && !peek && out && max>0) ++menu_mouse_serial;
    if (out) for (int i = 0; i < n; ++i) out[i] = r->e[(r->head + i) % RING];
    if (overflow) *overflow = r->overflow;
    if (!peek) { r->head = (r->head + n) % RING; r->count -= n; r->overflow = 0; }
    pthread_mutex_unlock(&input_lock);
    return n;
}

static void pend(uint32_t msg, uint32_t wparam, uint32_t lparam)
{
    if (pending_count < 512) {
        uint64_t context=0;
        if (touch_dispatch && !touch_releasing && touch_game_active &&
            (touch_cursor_context&3u)==3u && msg>=0x200u && msg<=0x208u)
            context=touch_cursor_context;
        pending[pending_count]=(pending_t){msg,wparam,lparam,touch_dispatch,context};++pending_count;
    }
}

static uint32_t ui_point_locked(void)
{
    if (ui_logical_context!=touch_cursor_context) {
        ui_logical_context=touch_cursor_context;
        ui_logical_x=cursor_x;ui_logical_y=cursor_y;
    }
    return ((uint32_t)(ui_logical_y&0xFFFF)<<16)|(uint32_t)(ui_logical_x&0xFFFF);
}

static int ui_near(int a, int b)
{
    return a >= b - 2 && a <= b + 2;
}

static void ui_feedback_motion_locked(int target_x, int target_y, const uint32_t xy[2])
{
    int dx = target_x - (int)xy[0], dy = target_y - (int)xy[1];
    if (ui_near(dx, 0) && ui_near(dy, 0)) return;
    int old_dispatch = touch_dispatch;
    touch_dispatch = (int)touch_epoch;
    int mx = dx < 0 ? -1 : dx > 0, my = dy < 0 ? -1 : dy > 0;
    mouse_dx += mx; mouse_dy += my;
    touch_mouse_dx += mx; touch_mouse_dy += my;
    if (mx) ring_push(&mouse_ring, 0, (uint32_t)(mx * MOUSE_SUBCOUNTS));
    if (my) ring_push(&mouse_ring, 4, (uint32_t)(my * MOUSE_SUBCOUNTS));
    touch_dispatch = old_dispatch;
}

/* WM_MOUSE* low-word flags describe the state after this event. */
static uint32_t mouse_wparam_locked(void)
{
    return (mouse_buttons[0] ? 0x0001u : 0) | (mouse_buttons[1] ? 0x0002u : 0) |
           (vk_down[0x10] ? 0x0004u : 0) | (vk_down[0x11] ? 0x0008u : 0) |
           (mouse_buttons[2] ? 0x0010u : 0) | (mouse_buttons[3] ? 0x0020u : 0) |
           (mouse_buttons[4] ? 0x0040u : 0);
}

static uint32_t ui_mouse_wparam_locked(void)
{
    uint32_t flags=mouse_wparam_locked()&~(1u|2u|16u|32u|64u);
    static const uint8_t bits[5]={1,2,16,32,64};
    for(unsigned i=0;i<5;++i)
        if(physical_buttons[i] || touch_buttons[i]) flags|=bits[i];
    return flags;
}

/* A modifier arrives as its generic VK (VK_CONTROL from a scan code or a
 * script) or a sided one; a keyboard's key is a sided key. Windows keeps the
 * sided and the generic state (GetAsyncKeyState answers both) and posts the
 * generic VK in WM_KEYDOWN/UP. */
static uint32_t key_message_vk(uint32_t vk)
{
    return vk >= 0xA0 && vk <= 0xA5 ? 0x10 + (vk - 0xA0) / 2 : vk == 0x0C ? 0x0D : vk;
}

static void key_locked(uint32_t vk, int down)
{
    int was = vk_down[vk];
    vk_down[vk] = (uint8_t)(down != 0);
    uint32_t message_vk = key_message_vk(vk);
#ifdef RECOMP_TRACE
    if (message_vk == 'M')
        void_log("[help-key] state down=%d was=%d touch=%d epoch=%u pending=%d",
            down, was, touch_dispatch, touch_epoch, pending_count);
#endif
    if (down && !was) vk_toggle[vk] ^= 1;
    uint32_t dik = void_vk_to_dik(vk);
    if (dik) {
        dik_down[dik] = down ? 0x80 : 0;
        if (down) (touch_dispatch ? touch_key_latched : dik_latched)[dik] = 0x80;
        ring_push(&key_ring, dik, down ? 0x80u : 0u);
    }
    if (vk == 0xA0 || vk == 0xA1) vk_down[0x10] = vk_down[0xA0] | vk_down[0xA1];
    if (vk == 0xA2 || vk == 0xA3) vk_down[0x11] = vk_down[0xA2] | vk_down[0xA3];
    if (vk == 0xA4 || vk == 0xA5) vk_down[0x12] = vk_down[0xA4] | vk_down[0xA5];
    /* DI's high scan bit represents E0, not bit 7 of the WM scan byte. */
    uint32_t scan = (dik & 0x7Fu) << 16;
    if (dik & 0x80u) scan |= 0x01000000u;
    uint32_t lparam = 1u | scan | (down ? 0u : 0xC0000000u) | (was && down ? 0x40000000u : 0u);
    pend(down ? 0x0100u : 0x0101u, message_vk, lparam);
}

#if !BS2_BS1_HOOKS
/* The game's menus leave the arrow keys unbound and move with W A S D (DefUser.ini, PauseUIActive and the others).
 * In a menu a keyboard arrow is that letter; it stays the key it went down as until it goes up. The page that binds
 * keys (pausePC frame 11) gets the real arrow: it may be the key the player is binding. */
enum { MENU_KEYS_PAGE = 11, MENU_ARROW_OVER = 0x80 };
static uint8_t menu_arrow_sent[4]; /* the key each arrow went down as; MENU_ARROW_OVER: its letter is released, the arrow is not */
uint32_t void_menu_arrow(uint32_t vk, int down, int flags, int page)
{
    if (vk < 0x25 || vk > 0x28) return vk;
    static const uint8_t letter[4] = {'A', 'W', 'D', 'S'};
    uint8_t *sent = &menu_arrow_sent[vk - 0x25];
    unsigned i = vk - 0x25;
    if (!down) { vk = *sent ? *sent & ~MENU_ARROW_OVER : vk; *sent = 0; return vk; }
    if (*sent & MENU_ARROW_OVER) return 0; /* the repeat of a key that is over */
    if (!*sent) *sent = (uint8_t)((flags & 64) && (flags & (i & 1 ? 512 : 256)) && page != MENU_KEYS_PAGE ? letter[i] : vk);
    return *sent;
}
/* The menu closed under a held arrow: its letter goes up, or the player would walk. One letter per call, 0 when there is none. */
uint32_t void_menu_arrow_over(int flags)
{
    if (!(flags & 64)) for (unsigned i = 0; i < 4; ++i) if (menu_arrow_sent[i] >= 'A' && !(menu_arrow_sent[i] & MENU_ARROW_OVER)) {
        menu_arrow_sent[i] |= MENU_ARROW_OVER;
        return menu_arrow_sent[i] & ~MENU_ARROW_OVER;
    }
    return 0;
}
static pthread_mutex_t menu_arrow_lock = PTHREAD_MUTEX_INITIALIZER;
#endif

void void_input_key(uint32_t vk, int down)
{
    vk &= 0xFF;
#if !BS2_BS1_HOOKS
    if (vk >= 0x25 && vk <= 0x28) {
        extern int void_bioshock_menu_page(void) __attribute__((weak));
        pthread_mutex_lock(&menu_arrow_lock);
        vk = void_menu_arrow(vk, down, void_bioshock_menu_input_flags ? void_bioshock_menu_input_flags() : 0,
                             void_bioshock_menu_page ? void_bioshock_menu_page() : 0);
        pthread_mutex_unlock(&menu_arrow_lock);
        if (!vk) return;
    }
#endif
#if !BS2_BS1_HOOKS
    if (vk == 0x1B && !down) {
        extern void void_bs2_pause_trace_request(void);
        void_bs2_pause_trace_request();
    }
#endif
    if (vk == 0x1B) {
        static unsigned escape_logs;
        if (escape_logs++ < 48)
            void_log("[input] escape down=%d polls keystate=%u di-state=%u di-data=%u di-unacquired=%u ctx=%llx",
                     down ? 1 : 0, void_input_polls[0], void_input_polls[1], void_input_polls[2], void_input_polls[3],
                     (unsigned long long)(void_bioshock_menu_input_context ? void_bioshock_menu_input_context() : 0));
    }
    if (vk >= 0x10 && vk <= 0x12) vk = 0xA0 + 2 * (vk - 0x10);
    pthread_mutex_lock(&input_lock);
    if (vk == 0x2E) {
        if (down && !physical_keys[vk] && !delete_released && touch_game_active &&
            (touch_cursor_context & 3u) == 3u) {
            delete_started = void_monotonic_ns(); delete_polls = 0;
            delete_context = touch_cursor_context;
            delete_binding = void_bioshock_menu_input_context ? void_bioshock_menu_input_context() : 0;
        }
        if (!down && delete_started) {
            physical_keys[vk] = 0; delete_released = 1;
            pthread_mutex_unlock(&input_lock); return;
        }
        if (down && delete_released) {
            physical_keys[vk] = 1; delete_released = 0;
            pthread_mutex_unlock(&input_lock); return;
        }
    }
    physical_keys[vk] = down != 0;
    uint32_t dik = void_vk_to_dik(vk);
    if (down && dik) dik_latched[dik] = 0x80;
    if (!touch_keys[vk]) key_locked(vk, down);
    pthread_mutex_unlock(&input_lock);
}

/* Immediate state, cursor and WM_MOUSEMOVE in whole counts; no DI records. */
static void mouse_cursor_locked(int dx, int dy)
{
    int old_x = cursor_x, old_y = cursor_y;
    mouse_dx += dx; mouse_dy += dy;
    if (touch_dispatch) { touch_mouse_dx += dx; touch_mouse_dy += dy; }
    clamp_cursor_locked((int64_t)cursor_x + dx, (int64_t)cursor_y + dy);
    if (cursor_x != old_x || cursor_y != old_y) pointer_moved_ns = void_monotonic_ns();
    pointer_seen = 1;
    pend(0x0200u, mouse_wparam_locked(), ((uint32_t)(cursor_y & 0xFFFF) << 16) | (uint32_t)(cursor_x & 0xFFFF));
}

static void mouse_move_locked(int dx, int dy)
{
    if (dx) ring_push(&mouse_ring, 0, (uint32_t)(dx * MOUSE_SUBCOUNTS));
    if (dy) ring_push(&mouse_ring, 4, (uint32_t)(dy * MOUSE_SUBCOUNTS));
    mouse_cursor_locked(dx, dy);
}

void void_input_mouse_move(int dx, int dy)
{
    pthread_mutex_lock(&input_lock);
    mouse_move_locked(dx, dy);
    pthread_mutex_unlock(&input_lock);
}

void void_input_mouse_warp(int x, int y)
{
    pthread_mutex_lock(&input_lock);
    int old_x = cursor_x, old_y = cursor_y;
    if (touch_game_active && (touch_cursor_context&3u)==3u) {
        /* nativePointer precedes nativeUiBegin. Expire the previous contact
         * before appending this point, even when no VM pump ran in between. */
        menu_watchdog_locked();menu_resume_locked();
        if (!menu_transaction_started) menu_transaction_started=void_monotonic_ns();
        int previous_x = ui_logical_x, previous_y = ui_logical_y;
        clamp_point_locked(x,y,&ui_logical_x,&ui_logical_y);
        if (ui_logical_context != touch_cursor_context || ui_logical_x != previous_x || ui_logical_y != previous_y) {
            touch_active_ns = void_monotonic_ns();
            menu_transaction_started = touch_active_ns;
        }
        ui_logical_context=touch_cursor_context;
        pending_t event={0x200u,ui_mouse_wparam_locked(),ui_point_locked(),(int)touch_epoch,touch_cursor_context};
        /* Only undelivered adjacent moves may collapse. A DOWN/UP between
         * points must retain both targets, even for a tap shorter than Tick. */
        pending_t *last=pending_count ? &pending[pending_count-1] : NULL;
        if (last && last->msg==event.msg && last->context==event.context &&
            last->touch==event.touch && last->wparam==event.wparam) *last=event;
        else if (pending_count<464) pending[pending_count++]=event;
        else menu_cancel_locked();
    } else {
        clamp_cursor_locked(x, y);
        if (cursor_x != old_x || cursor_y != old_y) pointer_moved_ns = void_monotonic_ns();
        pointer_seen = 1;
        pend(0x0200u, mouse_wparam_locked(), ((uint32_t)(cursor_y & 0xFFFF) << 16) | (uint32_t)(cursor_x & 0xFFFF));
    }
    int dx = cursor_x - old_x, dy = cursor_y - old_y;
    if (dx || dy) {
        static unsigned warp_trace;
        if (warp_trace++ < 16) void_log("[cursor] warp_target=%d,%d dx=%d dy=%d", x, y, dx, dy);
    }
    mouse_dx += dx; mouse_dy += dy;
    if (touch_dispatch) { touch_mouse_dx += dx; touch_mouse_dy += dy; }
    if (dx) ring_push(&mouse_ring, 0, (uint32_t)(dx * MOUSE_SUBCOUNTS));
    if (dy) ring_push(&mouse_ring, 4, (uint32_t)(dy * MOUSE_SUBCOUNTS));
    pthread_mutex_unlock(&input_lock);
}

static const uint16_t mouse_down_message[5] = {0x201, 0x204, 0x207, 0x20B, 0x20B};
static const uint16_t mouse_up_message[5] = {0x202, 0x205, 0x208, 0x20C, 0x20C};

static void mouse_button_state_locked(int button, int down)
{
    mouse_buttons[button] = down ? 0x80 : 0;
    if (down) (touch_dispatch ? touch_mouse_latched : mouse_latched)[button] = 0x80;
    static const uint8_t vks[5] = { 0x01, 0x02, 0x04, 0x05, 0x06 };
    if (button < 5) vk_down[vks[button]] = (uint8_t)(down != 0);
    ring_push(&mouse_ring, 12u + (uint32_t)button, down ? 0x80u : 0u);
}

static void mouse_button_locked(int button, int down)
{
    int ordered=button==0 && touch_dispatch && !touch_releasing && touch_game_active && (touch_cursor_context&3u)==3u;
    /* Flash reads DirectInput before Advance. Publishing both JNI edges here
     * would bypass the same queue that holds WM_UP until Flash consumes DOWN. */
    if(!ordered) mouse_button_state_locked(button,down);
    uint32_t point=((uint32_t)(cursor_y&0xFFFF)<<16)|(uint32_t)(cursor_x&0xFFFF);
    if (touch_dispatch && !touch_releasing && touch_game_active && (touch_cursor_context&3u)==3u)
        point=ui_point_locked();
    if (button < 5) pend(down ? mouse_down_message[button] : mouse_up_message[button],
        (ordered ? ui_mouse_wparam_locked() : mouse_wparam_locked()) |
        (button >= 3 ? (uint32_t)(button - 2) << 16 : 0), point);
}

static int physical_button_state_locked(int button, int down)
{
    if (physical_buttons[button] == down) return 0;
    physical_buttons[button] = (uint8_t)down;
    return !(button == 0 && touch_game_active && (touch_cursor_context & 3u) == 3u ?
        ui_mouse_buttons[button] : touch_buttons[button]);
}

void void_input_mouse_button(int button, int down)
{
    if (button < 0 || button > 7) return;
    pthread_mutex_lock(&input_lock);
    if (down) mouse_latched[button] = 0x80;
    if (physical_button_state_locked(button, down != 0)) mouse_button_locked(button, down);
    pthread_mutex_unlock(&input_lock);
}

static void mouse_wheel_state_locked(int delta)
{
    mouse_dz += delta;
    ring_push(&mouse_ring, 8, (uint32_t)delta);
}

static void mouse_wheel_locked(int delta)
{
    mouse_wheel_state_locked(delta);
    pend(0x020Au, ((uint32_t)(delta & 0xFFFF) << 16) | mouse_wparam_locked(), ((uint32_t)(cursor_y & 0xFFFF) << 16) | (uint32_t)(cursor_x & 0xFFFF));
}

void void_input_mouse_wheel(int delta)
{
    pthread_mutex_lock(&input_lock);
    mouse_wheel_locked(delta);
    pthread_mutex_unlock(&input_lock);
}

/* Physical capture records are independent of touch validation, including
 * releases queued in an earlier menu context. Process them after touch reset
 * so a stale touch cannot discard UP or strand the physical button ledger. */
#if !BS2_BS1_HOOKS
/* 1: the menu's cursor is under the mouse (or cannot be steered), 0: on its way. */
static int physical_steer_locked(const void_tap_sample *sample, int owned, int known)
{
    if (physical_steer.active && (physical_steer.context != touch_cursor_context || physical_pointer_owner_ns < touch_active_ns ||
        (owned && !known))) physical_steer.active = 0;
    /* A full ring sends nothing, but the click still goes after its 300 ms. */
    int raw[2], there = mouse_steer_step(&physical_steer, owned ? sample : NULL, mouse_ring.count > RING - 4 || physical_steer_unread_locked(),
                                         __atomic_load_n(&input_frame, __ATOMIC_ACQUIRE), void_monotonic_ns(), raw);
    for (int axis = 0; axis < 2; ++axis)
        if (raw[axis]) { ring_push(&mouse_ring, 4u * (unsigned)axis, (uint32_t)raw[axis]); physical_steer.seq[axis] = sequence; }
    return there;
}
#endif
static int queued_physical_pointer(pending_t event)
{
    if (event.touch || (event.context & 3u) != 3u) return 0;
    if (event.msg == 0x200u || event.msg == 0x20Au) return 1;
    for (unsigned i = 0; i < 5; ++i)
        if (event.msg == mouse_down_message[i] || event.msg == mouse_up_message[i]) return 1;
    return 0;
}
static void physical_pointer_deliver_locked(pending_t *event)
{
    clamp_cursor_locked((uint16_t)event->lparam, (uint16_t)(event->lparam >> 16));
    pointer_seen = 1; pointer_moved_ns = void_monotonic_ns();
    if (event->msg == 0x20Au) mouse_wheel_state_locked((int16_t)(event->wparam >> 16));
    else for (unsigned i = 0; i < 5; ++i) {
        if (event->msg != mouse_down_message[i] && event->msg != mouse_up_message[i]) continue;
        (void)physical_button_state_locked((int)i, event->msg == mouse_down_message[i]);
        int touch_down = i == 0 && touch_game_active && (touch_cursor_context & 3u) == 3u ?
            ui_mouse_buttons[i] : touch_buttons[i];
        int combined = physical_buttons[i] || touch_down;
        if (!!mouse_buttons[i] != combined) mouse_button_state_locked((int)i, combined);
        break;
    }
    event->wparam = (event->wparam & 0xFFFF0000u) | mouse_wparam_locked();
    event->context = 0; /* Its physical ledger, not the touch epoch, owns delivery. */
}

/* One more with each release: a button taken from the queue before it and not yet delivered is out of date. */
static unsigned physical_mouse_releases;
static void physical_mouse_release_locked(void)
{
    ++physical_mouse_releases;
    int kept = 0;
    for (int i = 0; i < pending_count; ++i)
        if (pending[i].touch || !pointer_ui_message(pending[i])) pending[kept++] = pending[i];
    pending_count = kept;
    if (ui_wait_physical) ui_waiting = 0;
    if (ui_button_physical) ui_button_waiting = 0;
#if !BS2_BS1_HOOKS
    physical_steer.active = 0;
#endif
    for (int i = 0; i < 5; ++i)
        if (physical_mouse_target_buttons & (1u << i) || physical_buttons[i]) {
            mouse_latched[i] = 0;
            if (physical_button_state_locked(i, 0)) mouse_button_locked(i, 0);
        }
    physical_mouse_seen_buttons = physical_mouse_target_buttons = 0;
    physical_mouse_x_fraction = physical_mouse_y_fraction = 0;
    physical_mouse_look_x = physical_mouse_look_y = 0;
    physical_mouse_dx = physical_mouse_dy = 0;
    physical_mouse_context = physical_mouse_ns = 0;
}

void void_input_physical_release(int keyboard)
{
    pthread_mutex_lock(&input_lock);
    physical_mouse_release_locked();
    if (keyboard) {
        if (delete_released && !touch_keys[0x2E]) key_locked(0x2E, 0);
        delete_started = 0; delete_polls = 0; delete_released = 0;
        memset(dik_latched, 0, sizeof dik_latched);
        for (unsigned vk = 1; vk < 256; ++vk)
            if (physical_keys[vk]) {
                physical_keys[vk] = 0;
                if (!touch_keys[vk]) key_locked(vk, 0);
            }
    }
    pthread_mutex_unlock(&input_lock);
}

/* The lifted DI reader multiplies each record by 1/16 before applying
 * BioShock's own sensitivity. Preserve fractional Android counts there. */
static void physical_mouse_delta_locked(float dx, float dy)
{
    float sx = dx * MOUSE_SUBCOUNTS + physical_mouse_x_fraction;
    float sy = dy * MOUSE_SUBCOUNTS + physical_mouse_y_fraction;
    int x = (int)sx, y = (int)sy;
    physical_mouse_x_fraction = sx - x;
    physical_mouse_y_fraction = sy - y;
    physical_mouse_look_x += x;
    physical_mouse_look_y += y;
    physical_mouse_dx += x;
    physical_mouse_dy += y;
#if !BS2_BS1_HOOKS
    /* A Windows relative mouse report also moves the desktop cursor. BS2's
     * Flash buttons sample GetCursorPos alongside DirectInput; leaving this
     * fixed made the drawn pointer and the click coordinates disagree. BS2
     * uses whole counts, so do not feed a second copy into mouse_dx/dy. */
    if (x || y) {
        int old_x = cursor_x, old_y = cursor_y;
        clamp_cursor_locked((int64_t)cursor_x + x, (int64_t)cursor_y + y);
        if (cursor_x != old_x || cursor_y != old_y) pointer_moved_ns = void_monotonic_ns();
        pointer_seen = 1;
        pend(0x0200u, mouse_wparam_locked(),
             (uint32_t)(cursor_x & 0xFFFF) | (uint32_t)(cursor_y & 0xFFFF) << 16);
    }
#endif
}

/* Coordinates are render pixels in menus and raw relative counts in gameplay. */
int void_input_physical_mouse(uint64_t context, int absolute, float x, float y, int inside,
                              unsigned buttons, int wheel)
{
    pthread_mutex_lock(&input_lock);
    unsigned mode = (unsigned)(context & 3u);
    if (context != touch_cursor_context || mode < 2 || absolute != (mode == 3)) {
        pthread_mutex_unlock(&input_lock);
        return 0;
    }
    if (physical_mouse_context && physical_mouse_context != context) physical_mouse_release_locked();
    physical_mouse_context = context;
    physical_pointer_owner_ns = physical_mouse_ns = void_monotonic_ns();
    unsigned changed = buttons ^ physical_mouse_seen_buttons;
    physical_mouse_seen_buttons = buttons;
    unsigned target = (physical_mouse_target_buttons & buttons) | (inside ? changed & buttons : 0);
    changed = physical_mouse_target_buttons ^ target;
    if (mode == 3 && !touch_game_active) {
        /* No guest Flash publisher: publish ordinary cursor and button state. */
        clamp_cursor_locked((int)x, (int)y);
        pointer_seen = 1;
        pointer_moved_ns = void_monotonic_ns();
        pend(0x200u, mouse_wparam_locked(),
             (uint32_t)cursor_x | (uint32_t)cursor_y << 16);
        for (int button = 0; button < 5; ++button)
            if ((changed & (1u << button)) && physical_button_state_locked(button, (target >> button) & 1u))
                mouse_button_locked(button, (target >> button) & 1u);
        if (wheel && inside) mouse_wheel_locked(wheel);
        physical_mouse_target_buttons = target;
        pthread_mutex_unlock(&input_lock);
        return 1;
    }
    if (mode == 3) {
        if (pending_count >= 464) {
            physical_mouse_release_locked();
            pthread_mutex_unlock(&input_lock);
            return 0;
        }
        int px = (int)x, py = (int)y;
        clamp_point_locked(px, py, &px, &py);
        uint32_t point = (uint32_t)px | (uint32_t)py << 16;
        uint32_t flags = mouse_wparam_locked();
        pending_t *last = pending_count ? &pending[pending_count - 1] : NULL;
        if (last && !last->touch && last->context == context && last->msg == 0x200u)
            last->lparam = point;
        else
            pending[pending_count++] = (pending_t){0x200u, flags, point, 0, context};
        for (int button = 0; button < 5; ++button)
            if (changed & (1u << button)) {
                unsigned down = (target >> button) & 1u;
                uint32_t msg = down ? mouse_down_message[button] : mouse_up_message[button];
                uint32_t id = button >= 3 ? (uint32_t)(button - 2) : 0;
                pending[pending_count++] = (pending_t){msg, id << 16, point, 0, context};
            }
        if (wheel && inside)
            pending[pending_count++] = (pending_t){0x20Au, (uint32_t)(uint16_t)wheel << 16, point, 0, context};
    } else {
        if (x || y) physical_mouse_delta_locked(x, y);
        for (int button = 0; button < 5; ++button)
            if ((changed & (1u << button)) && physical_button_state_locked(button, (target >> button) & 1u))
                mouse_button_locked(button, (target >> button) & 1u);
        if (wheel) mouse_wheel_locked(wheel);
    }
    physical_mouse_target_buttons = target;
    pthread_mutex_unlock(&input_lock);
    return 1;
}

void void_input_keyboard_snapshot(uint8_t keys[256])
{
    touch_observe_game();
    pthread_mutex_lock(&input_lock);
    for (int i = 0; i < 256; ++i) keys[i] = dik_down[i] | dik_latched[i] | touch_key_latched[i];
    if (menu_current>=0 && menu_current<256) menu_polled=1;
#ifdef RECOMP_TRACE
    if (keys[0x32])
        void_log("[help-key] snapshot dik=%u physical_latch=%u touch_latch=%u epoch=%u",
            dik_down[0x32], dik_latched[0x32], touch_key_latched[0x32], touch_epoch);
#endif
    memset(dik_latched, 0, sizeof dik_latched);
    memset(touch_key_latched, 0, sizeof touch_key_latched);
    pthread_mutex_unlock(&input_lock);
}

void void_input_mouse_snapshot(int32_t *dx, int32_t *dy, int32_t *dz, uint8_t buttons[8])
{
    touch_observe_game();
    pthread_mutex_lock(&input_lock);
    ++menu_mouse_serial;
    if (menu_current>=256) menu_polled=1;
    touch_wheel_flush_locked();
    int32_t physical_dx = physical_mouse_dx / MOUSE_SUBCOUNTS, physical_dy = physical_mouse_dy / MOUSE_SUBCOUNTS;
    physical_mouse_dx %= MOUSE_SUBCOUNTS;
    physical_mouse_dy %= MOUSE_SUBCOUNTS;
    *dx = mouse_dx + physical_dx; *dy = mouse_dy + physical_dy; *dz = mouse_dz;
    mouse_dx = mouse_dy = mouse_dz = 0;
    touch_mouse_dx = touch_mouse_dy = touch_wheel = 0;
    for (int i = 0; i < 8; ++i) buttons[i] = mouse_buttons[i] | mouse_latched[i] | touch_mouse_latched[i];
    memset(mouse_latched, 0, sizeof mouse_latched);
    memset(touch_mouse_latched, 0, sizeof touch_mouse_latched);
    pthread_mutex_unlock(&input_lock);
}

int void_input_keyboard_events(void_input_event *out, int max, int peek) { return ring_take(&key_ring, out, max, peek, NULL); }
int void_input_mouse_events(void_input_event *out, int max, int peek) { return ring_take(&mouse_ring, out, max, peek, NULL); }
/* Private DirectInput reader: count, data and overflow acknowledgement are
 * one transaction. NULL output still obeys DIGDD_PEEK/count-query semantics. */
int void_input_buffered_events(int mouse, void_input_event *out, int max, int peek, int *overflow)
{ return ring_take(mouse ? &mouse_ring : &key_ring, out, max, peek, overflow); }

/* JNI records only intent. Original UI metadata is read by the VM-owned pump. */
static int ui_begin(uint64_t context)
{
    /* Sample per gesture, allowing a profile marker to restore the classic
     * tap/slop behavior without changing or rebuilding the APK. */
    char marker[1200];
    const char *profile=void_data_dir();
    snprintf(marker,sizeof marker,"%s/touch-menu-classic",profile ? profile : "");
    FILE *classic=profile && *profile ? fopen(marker,"rb") : NULL;
    int classic_enabled=classic!=NULL;
    if (classic) fclose(classic);
    snprintf(marker,sizeof marker,"%s/touch-tap-legacy",profile ? profile : "");
    FILE *legacy=profile && *profile ? fopen(marker,"rb") : NULL;
    int legacy_enabled=legacy!=NULL;
    if (legacy) fclose(legacy);
    pthread_mutex_lock(&input_lock);
    /* nativePointer has already queued THIS contact. If the old deadline
     * crosses between those two JNI calls, retain its fresh point in the new
     * epoch instead of losing it with the expired transaction. */
    uint32_t point_epoch=touch_epoch;
    int point_x=ui_logical_x, point_y=ui_logical_y;
    int has_point=ui_logical_context==context;
    menu_watchdog_locked();
    menu_resume_locked();
    int valid=context==touch_cursor_context && (context&3u)==3u && touch_game_active &&
        !touch_blocked && !touch_held && !physical_buttons[0] && pending_count<464;
    if (valid) {
        if (point_epoch!=touch_epoch && has_point) {
            ui_logical_x=point_x; ui_logical_y=point_y; ui_logical_context=context;
            pending[pending_count++]=(pending_t){0x200u,ui_mouse_wparam_locked(),ui_point_locked(),(int)touch_epoch,context};
        }
        menu_classic=classic_enabled;
        tap_legacy=legacy_enabled;
        // A new contact supersedes any unread travel from the previous swipe.
        // An already published key still completes its acknowledged UP.
        /* Accepted Delete contacts are distinct one-shots. A following
         * contact may arrive before the preceding VK release is polled. */
        if (menu_hint_key!=0x2E || menu_context!=context || menu_epoch!=touch_epoch) {
            menu_count=0;
            menu_hint_key=0;
        }
        ui_probe_save_slot=0; ui_probe_save_id=ui_probe_save_selected=0;
        ui_probe_context=context;ui_probe_epoch=touch_epoch;ui_probe_status=0;
        pending[pending_count++]=(pending_t){UI_PROBE,ui_mouse_wparam_locked(),ui_point_locked(),(int)touch_epoch,context};
        touch_active_ns=void_monotonic_ns();
        menu_transaction_started=touch_active_ns;
    }
#ifdef RECOMP_TRACE
    void_log("[ui-begin] context=%llX active=%d held=%u blocked=%d valid=%d",
        (unsigned long long)context, touch_game_active, touch_held, touch_blocked, valid);
#endif
    pthread_mutex_unlock(&input_lock);return valid;
}

static int ui_menu_step(int key,int count,uint64_t context)
{
    pthread_mutex_lock(&input_lock);
    int required=key==MENU_WHEEL_UP || key==MENU_WHEEL_DOWN ? MENU_WHEEL|MENU_VERTICAL :
        key=='A' || key=='D' ? MENU_HORIZONTAL : key=='W' || key=='S' ? MENU_VERTICAL : 0;
    int valid=required && count>0 && count<=64 && menu_count+count<=MENU_QUEUE &&
        !menu_classic && !touch_blocked && touch_game_active && (context&3u)==3u &&
        context==touch_cursor_context && context==ui_probe_context && ui_probe_epoch==touch_epoch &&
        (ui_probe_status&(MENU_KEYS|required))==(MENU_KEYS|required);
    if (valid && void_bioshock_menu_input_context &&
        ui_probe_binding_context!=void_bioshock_menu_input_context()) valid=0;
    if (valid) {
        if (!menu_transaction_started) menu_transaction_started=void_monotonic_ns();
        if (!menu_count && menu_current<0) {
            menu_context=context;menu_epoch=touch_epoch;
            menu_binding_context=ui_probe_binding_context;
            menu_hover_serial=menu_mouse_serial;
        }
        for (int i=0;i<count;++i)menu_queue[(menu_head+menu_count++)%MENU_QUEUE]=(uint16_t)key;
    }
    pthread_mutex_unlock(&input_lock);return valid;
}

static void menu_service_locked(void)
{
    if (!menu_count && menu_current<0) return;
    if (menu_context!=touch_cursor_context || menu_epoch!=touch_epoch || touch_blocked ||
        !touch_game_active || (touch_cursor_context&3u)!=3u ||
        (void_bioshock_menu_input_context && menu_binding_context!=void_bioshock_menu_input_context())) {
        touch_reset_locked();return;
    }
    uint64_t now=void_monotonic_ns();
    if (menu_current>=0) {
        /* Wheel steps keep the poll-gated reset. Swipe keys (W/S/A/D) are
         * published as WM_KEYDOWN/UP; the Maps/ComboLock contexts never poll
         * them, and the old 2 s reset here dropped an in-flight tap's UP and
         * stalled every later tap (playtest A bugs 4/11). */
        if (!menu_current_hint && menu_current>=256 && now-menu_started>UINT64_C(2000000000) && !menu_polled) {
            void_log("[touch-menu] cancelled: no guest input poll");
            touch_reset_locked();return;
        }
        uint64_t hold=menu_phase==2 ? UINT64_C(50000000) : UINT64_C(100000000);
        int key_timeout=!menu_current_hint && menu_current<256 && !menu_polled && now-menu_started>=2*hold;
        if (key_timeout) {
            static unsigned key_timeout_logs;
            if (key_timeout_logs++ < 32)
                void_log("[touch-menu] key 0x%x phase %d: no guest poll, released by timeout", menu_current, menu_phase);
        }
        /* Visible hints are one-shot keys, posted through the W72 mailbox.
         * Some pause pages use window messages instead of DI/key snapshots:
         * publish UP after at most one second even without a poll. A missing
         * acknowledgement must neither erase DOWN nor strand the mailbox. */
        int hint_timeout=menu_current_hint && (menu_phase==2 ||
            now-menu_started>=(menu_current==0x2E && menu_delete_vk_required ?
                              UINT64_C(3000000000) : UINT64_C(1000000000)));
        /* Once the original VK reader is observed, let a second poll see
         * Delete before UP. Snapshot-only W72 consumers keep their gates. */
        if (menu_current == 0x2E && menu_phase == 1 && !hint_timeout &&
            (menu_delete_polls == 1 || ((menu_delete_vk_required || menu_delete_reader) && menu_delete_polls < 2))) return;
        if ((!menu_polled && !hint_timeout && !key_timeout) || now-menu_started<hold) return;
        if (menu_phase==1) {
            int was=touch_dispatch;touch_dispatch=(int)touch_epoch;
            // Buffered reads/GetKeyState can acknowledge DOWN without taking
            // a DI snapshot. Do not let their old latch hide the subsequent UP.
            touch_key_latched[void_vk_to_dik((uint32_t)menu_current)]=0;
            touch_key_locked((uint32_t)menu_current,0);touch_dispatch=was;
            if (menu_current == 0x2E && (menu_delete_vk_required || menu_delete_reader))
                menu_delete_up_wait = 1;
            menu_phase=2;menu_polled=0;menu_started=now;
            return; // Repeated navigation needs a separate poll of UP.
        }
        menu_current=-1;menu_phase=0;menu_current_hint=0;
        if (menu_delete_vk_required) {
            /* A queued pulse waiting for the real UP read has its own budget. */
            menu_delete_started=menu_count ? now : 0;
            if (!menu_count) menu_delete_vk_required=0;
        }
    }
    if (!menu_count || (!menu_hint_key && menu_mouse_serial<=menu_hover_serial)) return;
    // Hover must leave the ordered pointer queue before the first key DOWN.
    for (int i=0;i<pending_count;++i)if (pointer_ui_message(pending[i]))return;
    int key=menu_queue[menu_head];
    /* A timer/DI read cannot acknowledge the original UpdateInput release.
     * Keep UP observable until GetKeyState sees it before another DOWN. */
    if (key == 0x2E && menu_delete_up_wait) return;
    if (key<256 && (physical_keys[key] || touch_keys[key])) return;
    menu_head=(menu_head+1)%MENU_QUEUE;--menu_count;
    menu_current=key;menu_polled=0;menu_started=now;
    if (key==0x2E && menu_delete_vk_required) menu_delete_started=now;
    menu_delete_polls=0;
    menu_current_hint=menu_hint_key==key;
    if (!menu_count) menu_hint_key=0;
    int was=touch_dispatch;touch_dispatch=(int)touch_epoch;
    if (key>=256) {
        int delta=key==MENU_WHEEL_UP ? 120 : -120;
        mouse_wheel_locked(delta);touch_wheel+=delta;menu_phase=3;
    } else { touch_key_locked((uint32_t)key,1);menu_phase=1; }
    touch_dispatch=was;
}

static int menu_busy_locked(void)
{
    if (ui_tap.active || menu_count || menu_current>=0 || ui_scroll_pending ||
        (ui_waiting && !ui_wait_physical) || (ui_button_waiting && !ui_button_physical)) return 1;
    for (int i=0;i<pending_count;++i)
        if (pending[i].touch && pointer_ui_message(pending[i])) return 1;
    return 0;
}

static void menu_watchdog_locked(void)
{
    if (!menu_busy_locked()) { menu_transaction_started=0; return; }
    uint64_t now=void_monotonic_ns();
    if (menu_delete_vk_required && (menu_count || menu_current==0x2E)) {
        if (!menu_delete_started) menu_delete_started=now;
        if (now>=menu_delete_started && now-menu_delete_started>UINT64_C(3000000000)) {
            /* Cancel only the timed-out mailbox. A newer pointer/probe must
             * keep its epoch, coordinates and full gesture deadline. */
            void_log("[touch-menu] delete timeout");
            if (menu_current==0x2E && menu_phase==1) {
                touch_key_latched[void_vk_to_dik(0x2E)]=0;
                int was=touch_dispatch; touch_dispatch=(int)touch_epoch;
                touch_key_locked(0x2E,0); touch_dispatch=was;
                menu_delete_up_wait=1;
            }
            menu_head=menu_count=menu_phase=menu_polled=0; menu_current=-1;
            menu_hint_key=menu_current_hint=menu_delete_vk_required=0;
            menu_delete_started=0;
            menu_transaction_started=now;
        }
        return;
    }
    /* An acknowledged hold has no idle deadline. Only outstanding motion
     * and click consumption may time out; the clocks survive producer MOVE. */
    if ((ui_motion_progress && now-ui_motion_progress>UINT64_C(2000000000)) ||
        (ui_button_waiting && !ui_button_physical && now-ui_button_started>UINT64_C(2000000000))) {
        void_log("[gen14] menu stalled-consumption");
        menu_cancel_locked();
    }
}

static int ui_control(uint64_t context)
{
    pthread_mutex_lock(&input_lock);
    int result=context==touch_cursor_context && context==ui_probe_context &&
        ui_probe_epoch==touch_epoch && !touch_blocked ? ui_probe_status : -1;
    static unsigned control_logs;
    if (control_logs++ < 64)
        void_log("[ui-control] context=%llX probe=%d/%u epoch=%u blocked=%d result=%d",
            (unsigned long long)context, ui_probe_status, ui_probe_epoch, touch_epoch, touch_blocked, result);
    pthread_mutex_unlock(&input_lock);return result;
}

/* Probe flags: 1 a tap clicks, 2 rows follow the finger (target claimed),
 * 4 a drag adjusts the widget, 8 a tap changes the option row. Requests for
 * the claimed list: -8..8 rows, 64 highlight the row under the cursor, 65 tap
 * the option row under the cursor; 0 retires the gesture. */
#define UI_HOVER 64
#define UI_OPTION_TAP 65
#define UI_DELETE_SAVE 66
static int ui_scroll(int steps,uint64_t context)
{
    pthread_mutex_lock(&input_lock);
    int command=steps==UI_HOVER || steps==UI_OPTION_TAP || steps==UI_DELETE_SAVE;
    int cost=command ? 1 : abs(steps);
    int allowed=steps==UI_DELETE_SAVE ? (ui_probe_status&1024)!=0 :
        steps==UI_OPTION_TAP ? (ui_probe_status&10)==10 : steps ? (ui_probe_status&2)!=0 : ui_probe_status>0;
    /* One unread highlight request is enough: the script reads the live cursor. */
    if (steps==UI_HOVER)
        for (int i=0;i<pending_count;++i)
            if (pending[i].msg==UI_SCROLL && pending[i].wparam==UI_HOVER && pending[i].context==context)
                allowed=0;
    int valid=(command || (steps>=-8 && steps<=8)) && context==touch_cursor_context &&
        context==ui_probe_context && ui_probe_epoch==touch_epoch && ui_probe_status>0 && allowed &&
        !touch_blocked && !touch_held && !physical_buttons[0] && pending_count<464 &&
        ui_scroll_pending+cost<=64;
    if (valid) {
        pending[pending_count++]=(pending_t){steps==UI_DELETE_SAVE ? UI_SAVE_DELETE : steps ? UI_SCROLL : UI_END,
            (uint32_t)steps,ui_point_locked(),(int)touch_epoch,context};
        if (steps!=UI_DELETE_SAVE) ui_scroll_pending+=cost;
    }
#ifdef RECOMP_TRACE
    static unsigned scroll_logs;
    if (scroll_logs++ < 48)
        void_log("[ui-scroll] steps=%d context=%llX probe=%d/%u held=%u blocked=%d valid=%d", steps,
            (unsigned long long)context, ui_probe_status, ui_probe_epoch, touch_held, touch_blocked, valid);
#endif
    pthread_mutex_unlock(&input_lock);
    /* A highlight request already queued is not a failure of the gesture. */
    return valid || (steps==UI_HOVER && context==touch_cursor_context && ui_probe_status>0 && (ui_probe_status&2));
}

static void touch_weapon_deliver(void);

/* Invert the float32 gain and truncation used by 1093FC50/10A1F120. Some
 * pixels have no integer preimage; only those records need the post-gain hook. */
static int tap_count(int target, float gain, int *exact)
{
    int nearest = (int)llround((double)target / gain);
    for (int step = 0; step < 5; ++step) {
        int offset = step == 0 ? 0 : (step & 1) ? (step + 1) / 2 : -step / 2;
        int count = nearest + offset;
        if ((int)(float)((double)count * gain) == target) { *exact = 0; return count; }
    }
    *exact = 1;
    return nearest;
}

static int tap_move_locked(int x, int y, int probe, uint64_t now, const void_tap_sample *sample, int known)
{
    /* No predicted HOME/ABS fallback may authorize a Flash click. Distinguish
     * unsupported feedback from a supported root still awaiting Notify,
     * BEFORE dispatching any movement or publishing probe capabilities. */
    if (!known || sample->hover_ready < 0) {
        static unsigned logs;
        if (logs++ < 32) void_log("[gen14] menu unavailable-%s", known ? "feedback" : "readback");
        return -1;
    }
    uint64_t frame = __atomic_load_n(&input_frame, __ATOMIC_ACQUIRE);
    /* Check BEFORE considering any new target. Producer movement cannot
     * restart the last-consumption clock, including while LMB stays held. */
    if (ui_motion_progress && now - ui_motion_progress > UINT64_C(2000000000)) return -1;
    if (ui_tap.active && !ui_tap.ready) {
        /* Finish the in-flight pair instead of losing its sequence tags when
         * Android coalesces the waiting MOVE to a newer finger position. */
        if (!ui_tap.read || frame <= ui_tap.frame || sample->x != ui_tap.x ||
            sample->y != ui_tap.y || sample->hover_ready != 1) return 0;
        ui_tap.ready = 1; ui_motion_progress = 0;
    }
    if (!ui_tap.active || ui_tap.x != x || ui_tap.y != y || (probe && !ui_tap.probe)) {
        if (mouse_ring.count > RING - 2) return -1;
        memset(&ui_tap, 0, sizeof ui_tap);
        ui_tap.active = 1; ui_tap.probe = probe; ui_tap.x = x; ui_tap.y = y;
        if (!ui_motion_progress) ui_motion_progress = now;
        ui_tap.movie = sample->movie;
        ui_tap.width = sample->width; ui_tap.height = sample->height;
        ui_tap.binding = void_bioshock_menu_input_context ? void_bioshock_menu_input_context() : 0;
        ui_tap.gain[0] = sample->gain[0]; ui_tap.gain[1] = sample->gain[1];
        ui_tap.gain_known = sample->gain_known; ui_tap.count = 2;
        ui_tap.scale[0] = ui_tap.scale[1] = 1; /* Final seam operates in movie pixels. */
        int saved = touch_dispatch; touch_dispatch = (int)touch_epoch;
        for (int axis = 0; axis < 2; ++axis) {
            int delta = axis ? y - sample->y : x - sample->x;
            ui_tap.sent[axis] = delta;
            int raw = tap_count(delta, ui_tap.gain[axis], &ui_tap.exact[axis]);
            if (!raw) raw = 1; /* Ensure upstream dispatch; final seam sets exact residual. */
            ui_tap.delta[axis] = axis ? -delta : delta;
            ring_push(&mouse_ring, axis ? 4u : 0u, (uint32_t)raw);
            ui_tap.seq[axis] = sequence;
        }
        touch_dispatch = saved;
        clamp_cursor_locked(x, y); pointer_seen = 1; pointer_moved_ns = now;
    }
    if (ui_tap.ready && (sample->x != x || sample->y != y || sample->hover_ready != 1)) return -1;
    if (ui_tap.ready || !ui_tap.read || frame <= ui_tap.frame) return ui_tap.ready;
    ui_tap.flash[0] = sample->x; ui_tap.flash[1] = sample->y;
    if (sample->x == x && sample->y == y && sample->hover_ready == 1) {
        ui_tap.ready = 1;
        ui_motion_progress = 0;
        menu_transaction_started = now;
    }
    return ui_tap.ready;
}

/* Return 0 while the ordered intent waits, 1 once selected, -1 to discard.
 * Motion is acknowledged by the existing DI-read + Present gates, then held
 * off-row for another frame and on-row for two frames before reading selection.
 * No guest fields or handlers are written/called to manufacture a selection. */
static int menu_save_select_locked(const void_tap_sample *tap, const void_menu_sample *sample,
                                   int known, uint64_t binding, uint64_t context,
                                   int x, int y, uint64_t now)
{
    uint64_t frame=__atomic_load_n(&input_frame,__ATOMIC_ACQUIRE);
    int row=known ? void_menu_save_row(tap,sample,x,y) : -1;
    if (!menu_save_select.phase) {
        if (menu_classic || touch_blocked || row<0 || !sample->delete_visible ||
            ui_probe_save_id<=1 || sample->save_rows[row]!=ui_probe_save_id ||
            !ui_probe_save_slot || sample->save_slots[row]!=ui_probe_save_slot ||
            binding!=ui_probe_binding_context ||
            (sample->save_selected && sample->save_selected!=ui_probe_save_id &&
             sample->save_selected!=ui_probe_save_selected)) return -1;
        menu_save_select.row=row; menu_save_select.id=ui_probe_save_id;
        menu_save_select.slot=ui_probe_save_slot; menu_save_select.movie=sample->movie;
        menu_save_select.binding=binding; menu_save_select.context=context;
        menu_save_select.epoch=touch_epoch; menu_save_select.started=now;
        menu_save_select.scale[0]=tap->stage_scale[0]; menu_save_select.scale[1]=tap->stage_scale[1];
        menu_save_select.offset=tap->stage_y_offset;
        menu_save_select.x=(int)lround((menu_save_hits[row][0]+menu_save_hits[row][2])*.5/tap->stage_scale[0]);
        menu_save_select.y=(int)lround(((menu_save_hits[row][1]+menu_save_hits[row][3])*.5-
                                      tap->stage_y_offset)/tap->stage_scale[1]);
        if (menu_save_select.x<0 || menu_save_select.x>=screen_w ||
            menu_save_select.y<0 || menu_save_select.y>=screen_h ||
            void_menu_save_row(tap,sample,menu_save_select.x,menu_save_select.y)!=row) return -1;
        menu_save_select.phase=1;
        /* Each selection phase has its own 1 s inactivity budget. */
        menu_transaction_started=now;
        void_log("[touch-menu] longpress=delete select-off row=%d",menu_save_select.id-1);
    }
    if (!known || row!=menu_save_select.row || !sample->pause || !sample->clear ||
        !sample->save_snapshot || sample->frame!=3 || !sample->delete_visible ||
        sample->movie!=menu_save_select.movie || sample->save_rows[row]!=menu_save_select.id ||
        sample->save_slots[row]!=menu_save_select.slot || binding!=menu_save_select.binding ||
        context!=menu_save_select.context || touch_epoch!=menu_save_select.epoch ||
        tap->stage_scale[0]!=menu_save_select.scale[0] || tap->stage_scale[1]!=menu_save_select.scale[1] ||
        tap->stage_y_offset!=menu_save_select.offset) return -1;
    if (now-menu_save_select.started>=UINT64_C(1000000000)) {
        void_log("[touch-menu] longpress=delete no-select row=%d",menu_save_select.id-1);
        return -1;
    }
    if (menu_save_select.phase==1) {
        /* Stage x=0 is outside every stock frame-3 button, regardless of Y. */
        int ready=tap_move_locked(0,menu_save_select.y,0,now,tap,1);
        if (ready<0) return -1;
        if (!ready) return 0;
        menu_save_select.phase=2; menu_save_select.frame=frame;
        menu_save_select.started=menu_transaction_started=now;
    }
    if (menu_save_select.phase==2) {
        if (frame<=menu_save_select.frame) return 0;
        menu_save_select.phase=3;
        menu_save_select.started=menu_transaction_started=now;
        void_log("[touch-menu] longpress=delete select-on row=%d target=<%d,%d>",
                 menu_save_select.id-1,menu_save_select.x,menu_save_select.y);
    }
    if (menu_save_select.phase==3) {
        int ready=tap_move_locked(menu_save_select.x,menu_save_select.y,0,now,tap,1);
        if (ready<0) return -1;
        if (!ready) return 0;
        menu_save_select.phase=4; menu_save_select.frame=frame;
        menu_save_select.started=menu_transaction_started=now;
    }
    if (frame-menu_save_select.frame<2 || sample->save_selected!=menu_save_select.id) return 0;
    void_log("[touch-menu] longpress=delete selected row=%d",menu_save_select.id-1);
    return 1;
}

static void radial_service(void)
{
    pthread_mutex_lock(&input_lock);
    int close = radial_close_pending;
    int commit = radial_commit;
    int held = (touch_held & TOUCH_PICKER) != 0;
    int want = radial_mode; /* Category was latched on the touch picker DOWN. */
    pthread_mutex_unlock(&input_lock);
    int owned = void_machine_is_owned && void_machine_is_owned();
    if (close) {
        if (owned && void_bioshock_radial_close) void_bioshock_radial_close(commit);
        pthread_mutex_lock(&input_lock);
        if (radial_close_pending) {
            int keep = (touch_held & TOUCH_PICKER) && radial_reopen &&
                (radial_mode == 0 || radial_mode == 1);
            touch_right_x = touch_right_y = 0;
            radial_close_pending = 0;
            radial_commit = 0;
            radial_reopen = 0;
            if (!keep) {
                touch_pad_buttons = 0;
                radial_mode = -1;
                radial_mode_request = -1;
            }
            ++touch_packet;
        }
        held = (touch_held & TOUCH_PICKER) != 0 && !radial_close_pending;
        want = radial_mode;
        pthread_mutex_unlock(&input_lock);
    }
    if (!held || want < 0) return;
    if (owned && void_bioshock_radial_drive) void_bioshock_radial_drive(want);
    pthread_mutex_lock(&input_lock);
    if (!radial_close_pending && (touch_held & TOUCH_PICKER)) {
        uint16_t shoulder = want == 1 ? 0x0100u : 0x0200u;
        if (touch_pad_buttons != shoulder || radial_mode != want) {
            touch_pad_buttons = shoulder;
            ++touch_packet;
        }
        radial_mode = want;
        radial_mode_request = -1;
    }
    pthread_mutex_unlock(&input_lock);
}

void void_input_pump(void)
{
    touch_observe_game();
    radial_service();
    if (void_bioshock_settings_poll) void_bioshock_settings_poll();
    touch_weapon_deliver();
    void_tap_sample tap_sample = {.gain = {1, 1}};
    void_menu_sample menu_sample = {0};
    /* A hint may wait for a mouse poll after its pointer transaction retires.
     * Revalidate the actual top timeline before its first key DOWN. */
    pthread_mutex_lock(&input_lock);
    int validate_hint = menu_hint_key && menu_count;
    pthread_mutex_unlock(&input_lock);
    int hint_valid = 0;
    if (validate_hint && void_machine_is_owned && void_machine_is_owned() &&
        void_bioshock_tap_sample && void_bioshock_menu_sample &&
        void_bioshock_tap_sample(&tap_sample))
        hint_valid = void_bioshock_menu_sample(tap_sample.movie, &menu_sample);
#if !BS2_BS1_HOOKS
    for (uint32_t letter;;) {
        pthread_mutex_lock(&menu_arrow_lock);
        letter = void_menu_arrow_over(void_bioshock_menu_input_flags ? void_bioshock_menu_input_flags() : 0);
        pthread_mutex_unlock(&menu_arrow_lock);
        if (!letter) break;
        void_input_key(letter, 0);
    }
#endif
    pending_t local[512];
    int n=0,ui_present=0;
    pthread_mutex_lock(&input_lock);
    unsigned releases = physical_mouse_releases;
    menu_resume_locked();
    menu_watchdog_locked();
    if (delete_started) {
        uint64_t age = void_monotonic_ns() - delete_started;
        int stale = delete_context != touch_cursor_context ||
            (void_bioshock_menu_input_context && delete_binding != void_bioshock_menu_input_context());
        if (stale || (delete_released && ((delete_polls >= 2 && age >= UINT64_C(100000000)) ||
                                         age >= UINT64_C(1000000000)))) {
            if (delete_released && !physical_keys[0x2E] && !touch_keys[0x2E]) {
                dik_latched[0xD3] = 0;
                key_locked(0x2E, 0);
            }
            delete_started = 0; delete_polls = 0; delete_released = 0;
        }
    }
    if (movie_escape_until && void_monotonic_ns() >= movie_escape_until) {
        movie_escape_until = 0;
        if (touch_keys[0x1B] && !physical_keys[0x1B]) touch_key_locked(0x1B, 0);
    }
    int invalid_delete=menu_hint_key==0x2E && (!menu_sample.delete_visible ||
        (menu_delete_vk_required && !menu_sample.save_snapshot) ||
        (menu_sample.save_snapshot && !menu_delete_target_matches(&menu_sample,menu_binding_context)));
    if (validate_hint && menu_hint_key && (!hint_valid ||
        !menu_sample.pause || !menu_sample.clear || menu_sample.movie != menu_hint_movie ||
        menu_sample.frame != menu_hint_frame || invalid_delete)) {
        menu_count = 0; menu_hint_key = 0;
    }
    if (void_machine_is_owned && void_machine_is_owned()) menu_service_locked();
#ifdef RECOMP_TRACE
    for (int i = 0; i < pending_count; ++i) {
        if ((pending[i].msg == 0x0100u || pending[i].msg == 0x0101u) && pending[i].wparam == 'M') {
            static unsigned pending_help_logs;
            if (pending_help_logs++ < 32)
                void_log("[help-key] queued msg=%04X touch=%d/%u context=%llX active=%d",
                    pending[i].msg, pending[i].touch, touch_epoch,
                    (unsigned long long)pending[i].context, touch_game_active);
        }
    }
#endif
    if (ui_target_clear && void_touch_ui_scroll && void_machine_is_owned && void_machine_is_owned()) {
        (void)void_touch_ui_scroll(INT32_MIN);ui_target_clear=0;
    }
    if ((touch_cursor_context&3u)==3u) {
        /* The last physical MOVE can leave the queue before the movie
         * consumes its position. Keep driving it even when the mouse stops. */
        ui_present = (ui_waiting && ui_wait_physical) || ui_button_buffered;
#if !BS2_BS1_HOOKS
        if (physical_steer.active) ui_present = 1;
#endif
        for (int i=0;i<pending_count;++i)
            if (pointer_ui_message(pending[i])) { ui_present=1;break; }
    }
    if (pending_count) {
        static unsigned pending_logs;
        if (pending_logs++ < 96)
            void_log("[ui-pending] msg=%08X touch=%d/%u context=%llX/%llX active=%d present=%d",
                pending[0].msg, pending[0].touch, touch_epoch,
                (unsigned long long)pending[0].context, (unsigned long long)touch_cursor_context,
                touch_game_active, ui_present);
    }
    if (!ui_present) {
        n=pending_count;
        memcpy(local,pending,sizeof(pending_t)*(size_t)n);
        pending_count=0;
        if (!menu_busy_locked()) menu_transaction_started=0;
        pthread_mutex_unlock(&input_lock);
        goto post_pending;
    }
    uint64_t feedback_context = touch_cursor_context;
    uint32_t feedback_epoch = touch_epoch;
    int feedback = ui_waiting, target_x = ui_wait_x, target_y = ui_wait_y;
    if (ui_button_waiting && ui_button_context == touch_cursor_context && ui_button_epoch == touch_epoch) {
        feedback = 1; target_x = ui_button_x; target_y = ui_button_y;
    }
    for (int i = 0; !feedback && i < pending_count; ++i) {
        pending_t event = pending[i];
        if ((!event.touch || event.touch == (int)touch_epoch) &&
            event.context == touch_cursor_context && pointer_ui_message(event)) {
            target_x = (uint16_t)event.lparam; target_y = (uint16_t)(event.lparam >> 16); feedback = 1;
        }
    }
    pthread_mutex_unlock(&input_lock);
    /* A render-thread Present can precede the next UI Tick. Read the original
     * SceneClient's consumed point instead of sleeping or counting presents. */
    uint32_t xy[2]={0,0};
    int owned=void_machine_is_owned && void_machine_is_owned();
    int tap_known = owned && void_bioshock_tap_sample && void_bioshock_tap_sample(&tap_sample);
    memset(&menu_sample, 0, sizeof menu_sample);
    int menu_known = tap_known && void_bioshock_menu_sample &&
        void_bioshock_menu_sample(tap_sample.movie, &menu_sample);
    int positioned = feedback && owned && void_touch_ui_position ? void_touch_ui_position(target_x, target_y) : 0;
    owned = owned && void_machine_is_owned();
    int ack=ui_present && owned && void_touch_ui_mouse ? void_touch_ui_mouse(xy) : -1;
    int button_ack=ui_present && owned && void_touch_ui_button_state ? void_touch_ui_button_state() : -1;
    uint64_t now=ui_present && owned ? void_monotonic_ns() : 0;
    pthread_mutex_lock(&input_lock);
    if (feedback_context != touch_cursor_context || feedback_epoch != touch_epoch) {
        pthread_mutex_unlock(&input_lock); return;
    }
    if (ui_button_waiting && (ui_button_context != touch_cursor_context || ui_button_epoch != touch_epoch))
        ui_button_waiting = 0;
    if (ui_button_waiting && owned && (ui_button_buffered ?
        ui_button_polled && __atomic_load_n(&input_frame, __ATOMIC_ACQUIRE) > ui_button_frame &&
            button_ack == ui_button_expected :
        button_ack == ui_button_expected)) {
        ui_button_waiting = 0; ui_button_buffered = 0;
    }
    if (ui_button_waiting && owned && ((!ui_button_buffered && button_ack < 0) ||
        now - ui_button_started > UINT64_C(2000000000))) {
        menu_cancel_locked();
    }
    if (ack==1) {
        int progressed=ui_ack_valid && ui_ack_context==touch_cursor_context &&
            (ui_ack_x!=xy[0] || ui_ack_y!=xy[1]);
        if (ui_waiting && progressed) ui_wait_started=now;
        ui_ack_valid=1;ui_ack_context=touch_cursor_context;ui_ack_x=xy[0];ui_ack_y=xy[1];
    } else ui_ack_valid=0;
    if (ui_present && owned && feedback && !positioned && ack==1)
        ui_feedback_motion_locked(target_x, target_y, xy);
    if (ui_waiting && ui_wait_physical && (ack==2 || (ack==1 &&
        ui_near((int)xy[0], ui_wait_x) && ui_near((int)xy[1], ui_wait_y))))
        ui_waiting=0;
    if (ui_present) {
        static unsigned ui_logs;
        if (ui_logs++ < 160)
            void_log("[ui-pump] ack=%d xy=%u,%u wait=%d/%d,%d logical=%d,%d pending=%d button=%d/%d/%d", ack, xy[0], xy[1],
                ui_waiting, ui_wait_x, ui_wait_y, ui_logical_x, ui_logical_y, pending_count,
                ui_button_waiting,ui_button_expected,button_ack);
    }
    if (ui_present && owned && (ack==0 || (ui_waiting && ack==1 &&
        (!ui_near((int)xy[0], ui_wait_x) || !ui_near((int)xy[1], ui_wait_y)) &&
        now-ui_wait_started>UINT64_C(2000000000)))) {
        /* A missing publisher, clipping mismatch or stalled UI must not leave
         * its previous pressed widget held forever. This is a cancel bound,
         * never a timer which permits an unacknowledged click. */
        menu_cancel_locked();
    }
    int kept=0,blocked=0,failed=0,pulse_escape=0;
#if !BS2_BS1_HOOKS
    int steering = !physical_steer_locked(&tap_sample, owned, tap_known), held = 0;
#endif
    for (int i=0;i<pending_count;++i) {
        pending_t event=pending[i];
#if !BS2_BS1_HOOKS
        if (queued_physical_pointer(event) && event.context == touch_cursor_context) {
            /* In order: a click waits for the cursor, everything of the mouse behind it waits with it. */
            if (held || (event.msg != 0x200u && steering)) { held = 1; pending[kept++] = event; continue; }
            if (event.msg == 0x200u) {
                mouse_steer_to(&physical_steer, event.context, (uint16_t)event.lparam, (uint16_t)(event.lparam >> 16), void_monotonic_ns());
                steering = !physical_steer_locked(&tap_sample, owned, tap_known);
            }
        }
#endif
        if (queued_physical_pointer(event)) { local[n++]=event; continue; }
        if (event.touch && (uint32_t)event.touch!=touch_epoch) continue;
        if (event.context && event.context!=touch_cursor_context) continue;
        int ui=pointer_ui_message(event);
        if (ui && failed && event.touch)continue;
        if (ui) {
            int contact_hit = 0;
            int home_path = !BS2_BS1_HOOKS && ack == 2 && event.touch && !tap_legacy &&
                !(void_bioshock_movie_skip && void_bioshock_movie_skip());
            if (ui_waiting && (ui_wait_epoch!=touch_epoch || ui_wait_context!=touch_cursor_context))
                ui_waiting=0;
            if (!owned || ack<0 || blocked || ui_button_waiting ||
                (ack==2 && event.touch && now<ui_generic_touch_until) || (ui_waiting && ack==1 &&
                (!ui_near((int)xy[0], ui_wait_x) || !ui_near((int)xy[1], ui_wait_y)))) {
                pending[kept++]=event;blocked=1;continue;
            }
            /* END only retires acknowledged input. A click may have changed
             * the timeline already; do not reposition/revalidate its old
             * target on the newly opened page just to end the contact. */
            if (event.msg==UI_END) {
                if (void_touch_ui_scroll)(void)void_touch_ui_scroll(INT32_MIN);
                ui_tap.active=0; ui_motion_progress=0;
                memset(&menu_contact,0,sizeof menu_contact);
                continue;
            }
            ui_waiting=0;
            int x=(uint16_t)event.lparam,y=(uint16_t)(event.lparam>>16);
            if (home_path) {
                if(event.msg==UI_PROBE && !menu_contact.active && !menu_classic && tap_known && menu_known)
                    menu_capture(&tap_sample,&menu_sample,x,y);
                if(menu_contact.active) {
                    if(menu_contact.slider>=0 && ui_mouse_buttons[0] &&
                       (x!=menu_contact.start_x || y!=menu_contact.start_y)) menu_contact.dragged=1;
                    if(x==menu_contact.start_x && y==menu_contact.start_y) {
                        x=menu_contact.target_x; y=menu_contact.target_y;
                    }
                    if(menu_contact.slider>=0 && menu_contact.dragged) {
                        x=menu_clamp(x,menu_contact.left,menu_contact.right);
                        y=menu_clamp(y,menu_contact.top,menu_contact.bottom);
                    }
                }
                uint64_t binding = void_bioshock_menu_input_context ? void_bioshock_menu_input_context() : 0;
                contact_hit = tap_known && menu_known ?
                    void_menu_hit(&tap_sample, &menu_sample, x, y, menu_min_raw_height) : 0;
                /* Still swallow the gold-word contact when a modal makes its
                 * Delete action unavailable; never steer the cursor into it. */
                if (!contact_hit && tap_known && menu_known && menu_sample.frame==3 && !menu_sample.clear) {
                    void_menu_sample hit_sample=menu_sample; hit_sample.clear=1;
                    if (void_menu_hit(&tap_sample,&hit_sample,x,y,menu_min_raw_height)==0x2E) contact_hit=0x2E;
                }
                /* Consume every hint pointer/probe/edge BEFORE HOME/ABS.
                 * The current SaveLoadHighlight is authoritative even when
                 * no previous touch hover exists (keyboard selection/reset). */
                if (!menu_classic && contact_hit==0x2E && menu_sample.frame==3 &&
                    (menu_sample.save_snapshot || !menu_sample.clear)) {
                    if (event.msg==UI_PROBE && ui_probe_context==event.context &&
                        ui_probe_epoch==(uint32_t)event.touch) {
                        ui_probe_status=1 | (void_bioshock_menu_input_flags ? void_bioshock_menu_input_flags() : 0);
                        ui_probe_binding_context=binding;
                    }
                    if (event.msg==0x202u) {
                        int row=-1;
                        for (int r=0;r<18;r++)
                            if (menu_sample.clear && menu_sample.save_snapshot && menu_sample.save_selected>1 &&
                                menu_sample.save_rows[r]==menu_sample.save_selected &&
                                menu_sample.save_slots[r]) { row=r; break; }
                        if (row<0) void_log("[touch-menu] hint=delete ignored: no row");
                        else if (menu_save_delete_locked(&menu_sample,binding,event.context,row,
                                    menu_sample.save_selected,menu_sample.save_slots[row]))
                            void_log("[touch-menu] hint=%s via=longpress row=%d", "delete", menu_sample.save_selected-1);
                    }
                    continue;
                }
                if (ui_tap.active && (ui_tap.binding != binding || (tap_sample.movie &&
                    (ui_tap.movie != tap_sample.movie || ui_tap.width != tap_sample.width || ui_tap.height != tap_sample.height)))) {
                    memset(&tap_calibration, 0, sizeof tap_calibration);
                    failed = 1; continue;
                }
                if (ui_tap.active && ui_tap.menu_checked && (!menu_known ||
                    ui_tap.menu_frame != menu_sample.frame)) { failed = 1; continue; }
                if (event.msg == UI_SAVE_DELETE) {
                    int selected=menu_save_select_locked(&tap_sample,&menu_sample,tap_known && menu_known,
                                                         binding,event.context,x,y,now);
                    if (!selected) { pending[kept++]=event; blocked=1; continue; }
                    if (selected>0 && menu_save_delete_locked(&menu_sample,binding,event.context,
                            menu_save_select.row,menu_save_select.id,menu_save_select.slot))
                        void_log("[touch-menu] longpress=delete row=%d frame=%d",menu_save_select.id-1,menu_sample.frame);
                    memset(&menu_save_select,0,sizeof menu_save_select);
                    continue;
                }
                int new_target = !ui_tap.active || ui_tap.x != x || ui_tap.y != y ||
                    (event.msg == UI_PROBE && !ui_tap.probe);
                int ready = tap_move_locked(x, y, event.msg == UI_PROBE, now, &tap_sample, tap_known);
                if (new_target) {
                    ui_tap.menu_checked = menu_known;
                    ui_tap.menu_frame = menu_sample.frame;
                }
                if (ready < 0) { failed = 1; continue; }
                if (!ready) { pending[kept++] = event; blocked = 1; continue; }
                if (event.msg == UI_PROBE) ui_tap.probe = 0;
                int save_row = tap_known && menu_known ? void_menu_save_row(&tap_sample, &menu_sample, x, y) : -1;
                if (save_row >= 0 && menu_sample.save_selected == menu_sample.save_rows[save_row]) {
                    menu_save_hover.valid=1; menu_save_hover.x=x; menu_save_hover.y=y;
                    menu_save_hover.row=save_row; menu_save_hover.id=menu_sample.save_rows[save_row];
                    menu_save_hover.slot=menu_sample.save_slots[save_row]; menu_save_hover.movie=menu_sample.movie;
                    menu_save_hover.context=event.context; menu_save_hover.binding=binding; menu_save_hover.epoch=touch_epoch;
                }
                if (!menu_classic && (event.msg == 0x201u || event.msg == 0x202u)) {
                    if (event.msg == 0x201u && tap_known && menu_known)
                        ui_tap.suppressed = contact_hit > 0 ? contact_hit : 0;
                    if (ui_tap.suppressed) {
                        if (event.msg == 0x202u && ui_tap.suppressed > 0 && tap_known && menu_known &&
                            contact_hit == ui_tap.suppressed &&
                            ((!menu_count && menu_current < 0) ||
                             (ui_tap.suppressed==0x2E && menu_count<MENU_QUEUE &&
                              (!menu_hint_key || (menu_hint_key==0x2E && menu_hint_movie==menu_sample.movie &&
                               menu_hint_frame==menu_sample.frame)) &&
                              (menu_current<0 || (menu_current==0x2E && menu_current_hint))))) {
                            menu_context = event.context; menu_epoch = touch_epoch;
                            menu_binding_context = binding; menu_hover_serial = menu_mouse_serial;
                            menu_queue[(menu_head+menu_count++)%MENU_QUEUE] = (uint16_t)ui_tap.suppressed;
                            menu_hint_key = ui_tap.suppressed; menu_hint_movie = menu_sample.movie;
                            menu_hint_frame = menu_sample.frame;
                            menu_delete_vk_required = menu_sample.save_snapshot;
                            void_log("[touch-menu] hint=%s frame=%d", menu_hint_key == 0x2E ? "delete" : "back", menu_hint_frame);
                        }
                        /* Consume BOTH mouse edges. Hover still passed the
                         * W79 read+Present correction gates above. */
                        continue;
                    }
                }
                if (event.msg == UI_PROBE) {
                    ui_probe_save_id=save_row>=0 ? menu_sample.save_rows[save_row] : 0;
                    ui_probe_save_slot=save_row>=0 ? menu_sample.save_slots[save_row] : 0;
                    ui_probe_save_selected=menu_sample.save_selected;
                }
                if (event.msg == 0x201u && !ui_tap.logged) {
                    void_log("[gen14] menu tap=%s target=<%d,%d> gain=<%g,%g>%s",
                        "flash-residual", x, y,
                        (double)ui_tap.gain[0], (double)ui_tap.gain[1], ui_tap.gain_known ? "" : " assumed=1");
                    void_log("[touch-menu] tap target=<%d,%d> flash=<%d,%d> iters=%d scale=<%g,%g>%s",
                        x, y, tap_known ? tap_sample.x : ui_tap.flash[0], tap_known ? tap_sample.y : ui_tap.flash[1],
                        ui_tap.iters, (double)ui_tap.scale[0], (double)ui_tap.scale[1], tap_known ? "" : " cached=1");
                    void_log("[touch-menu] calibration post-gain=<%g,%g> stage=<%g,%g> offset-y=%g",
                        (double)ui_tap.post_gain[0], (double)ui_tap.post_gain[1],
                        (double)tap_sample.stage_scale[0], (double)tap_sample.stage_scale[1],
                        (double)tap_sample.stage_y_offset);
                    ui_tap.logged = 1;
                }
            }
            int moved=cursor_x!=x || cursor_y!=y;
            int previous_x=cursor_x, previous_y=cursor_y;
            clamp_cursor_locked(x,y);
            if (ack==2 && event.touch && moved && !home_path) {
                /* Generic menus have no consumed-point publisher. Deliver the
                 * same DirectInput motion as a non-authoritative mouse warp;
                 * a WM_MOUSEMOVE alone does not move BS2's Flash cursor. */
                int dx=cursor_x-previous_x,dy=cursor_y-previous_y;
                int saved_dispatch=touch_dispatch;
                touch_dispatch=event.touch;
                mouse_dx+=dx;mouse_dy+=dy;
                touch_mouse_dx+=dx;touch_mouse_dy+=dy;
                if(dx)ring_push(&mouse_ring,0,(uint32_t)(dx*MOUSE_SUBCOUNTS));
                if(dy)ring_push(&mouse_ring,4,(uint32_t)(dy*MOUSE_SUBCOUNTS));
                touch_dispatch=saved_dispatch;
            }
            if (moved) pointer_moved_ns=now;
            /* Pending events retain the contact coordinates for hint hit
             * revalidation; posted mouse motion carries the preserved row. */
            if (home_path) event.lparam=(uint32_t)(uint16_t)x | ((uint32_t)(uint16_t)y<<16);
            pointer_seen=1;
            int ready=ack==2 || (ack==1 && ui_near((int)xy[0], x) && ui_near((int)xy[1], y));
            if (!ready) {
                ui_waiting=1;ui_wait_x=x;ui_wait_y=y;
                ui_wait_epoch=touch_epoch;ui_wait_context=touch_cursor_context;ui_wait_started=now;
                ui_wait_physical = !event.touch;
            }
            {
                static unsigned ui_event_logs;
                if (ui_event_logs++ < 160)
                    void_log("[ui-event] msg=%08X xy=%u,%u target=%d,%d ready=%d moved=%d blocked=%d",
                        event.msg, xy[0], xy[1], x, y, ready, moved, blocked);
            }
            if (event.msg==0x200u) {
                if (!event.touch) event.wparam = mouse_wparam_locked();
                local[n++]=event;
                if (!ready) blocked=1;
                continue;
            }
            if (!ready || moved) {
                /* An edge without a preceding MOVE still exposes its target
                 * before waiting. Keep the edge and every later UI point. */
                pending_t move=event;move.msg=0x200u;
                if (!event.touch) move.wparam=mouse_wparam_locked();
                else if (event.msg>=UI_PROBE)move.wparam=ui_mouse_wparam_locked();
                if (event.msg==0x201u) move.wparam&=~1u;
                local[n++]=move;
                pending[kept++]=event;blocked=1;continue;
            }
            if (event.msg==UI_PROBE) {
                int control=ack==2 ? 1 : void_touch_ui_control ? void_touch_ui_control() : 1;
#if !BS2_BS1_HOOKS
                if (ack==2 && !menu_classic && void_bioshock_menu_input_flags)
                    control|=void_bioshock_menu_input_flags();
                if (home_path && !menu_classic && contact_hit < 0) {
                    control = 1 | 4 | 2048; /* TAP|DRAG|SLIDER: native track, no A/D swipe. */
                    void_log("[gen14] slider native-drag frame=%d", menu_sample.frame);
                }
                if (home_path && !menu_classic && ui_probe_save_id > 1 && ui_probe_save_slot)
                    control|=1024; /* UiTouchInput.MENU_SAVE_DELETE */
#endif
                if (control==0) { pending[kept++]=event;blocked=1;continue; }
                if (ui_probe_context==event.context && ui_probe_epoch==(uint32_t)event.touch) {
                    ui_probe_status=control;
                    ui_probe_binding_context=void_bioshock_menu_input_context ? void_bioshock_menu_input_context() : 0;
                }
                continue;
            }
            if (event.msg==UI_SCROLL || event.msg==UI_SCROLL_ACK) {
                /* A mailbox write and its script ACK precede every later UI
                 * point, including a new gesture. No guest widget is retained
                 * by the host. Reflection cannot call back into input here. */
                int steps=event.msg==UI_SCROLL ? (int32_t)event.wparam : 0;
                int result=!physical_buttons[0] && void_touch_ui_scroll ? void_touch_ui_scroll(steps) : -1;
                if (result<0) { failed=1;continue; }
                if (result>0 && event.msg==UI_SCROLL_ACK) {
                    ui_scroll_pending-=event.wparam==UI_HOVER || event.wparam==UI_OPTION_TAP ? 1 : abs((int32_t)event.wparam);continue;
                }
                if (result>0)event.msg=UI_SCROLL_ACK;
                pending[kept++]=event;blocked=1;continue;
            }
            if (!event.touch) {
                if (event.msg == 0x20Au) {
                    mouse_wheel_state_locked((int16_t)(event.wparam >> 16));
                } else {
                    int button = event.msg >= 0x20Bu ? 2 + (int)(event.wparam >> 16) :
                        ((int)event.msg - 0x201) / 3;
                    int down = event.msg == mouse_down_message[button];
                    if (!physical_button_state_locked(button, down)) continue;
                    mouse_button_state_locked(button, down);
                }
                event.wparam = (event.wparam & 0xFFFF0000u) | mouse_wparam_locked();
            } else if(event.msg==0x201u || event.msg==0x202u) {
                int down=event.msg==0x201u;
                /* PreludeUIActive binds Escape to CancelOrExit. LeftMouse and Space
                 * are empty, so the generic click does not skip the Bink. NullInput
                 * (cinematic bit 12) is the tutorial after the movie and is not this flag. */
                /* Pend after pending_count is rewritten: a key pushed inside this
                 * loop would be discarded with the events this pass consumes. */
                if (down && void_bioshock_movie_skip && void_bioshock_movie_skip()) pulse_escape = 1;
                ui_mouse_buttons[0]=(uint8_t)down;
                if(down)touch_button_ledger[0]=1;
                if(!physical_buttons[0]) {
                    int old_dispatch=touch_dispatch;touch_dispatch=event.touch;
                    mouse_button_state_locked(0,down);
                    touch_dispatch=old_dispatch;
                }
            }
            local[n++]=event;
            if (ack==2 && event.touch && event.msg==0x201u && !home_path) {
                /* BS2's generic menu polls button state on Tick, sometimes
                 * after several pumps. Keep a short tap visible for the same
                 * 100 ms as Java's utility-key pulses. Flash ack 1 is unchanged. */
                ui_generic_touch_until=now+UINT64_C(100000000);
            }
            if ((button_ack >= 0 || home_path) && (event.msg == 0x201u || event.msg == 0x202u)) {
                ui_button_waiting = 1; ui_button_expected = event.msg == 0x201u;
                ui_button_x = x; ui_button_y = y; ui_button_context = touch_cursor_context;
                ui_button_epoch = touch_epoch; ui_button_started = now;
                ui_button_physical = !event.touch;
                ui_button_buffered = home_path; ui_button_polled = 0;
                ui_button_sequence = sequence;
            }
            /* Keep a later drag point out of the same pump as its DOWN/UP.
             * The normal message loop dispatches this edge before UI Tick. */
            if (ack==1 || (ack==2 && (event.msg==0x201u || event.msg==0x202u))) blocked=1;
        } else local[n++]=event;
    }
    pending_count=kept;
    if (pulse_escape && !failed) {
        uint64_t skip_now = now ? now : void_monotonic_ns();
        if (!touch_keys[0x1B]) touch_key_locked(0x1B, 1);
        movie_escape_until = skip_now + UINT64_C(100000000);
    }
    if (failed) menu_cancel_locked();
    if (!menu_busy_locked()) menu_transaction_started=0;
    pthread_mutex_unlock(&input_lock);
post_pending:;
    for (int i = 0; i < n; ++i) if (queued_physical_pointer(local[i])) {
        pthread_mutex_lock(&input_lock);
        /* Released (unplugged, another scene) since the queue was read: a press would stay down with nobody to end it. */
        if (releases != physical_mouse_releases) local[i].msg = 0;
        else physical_pointer_deliver_locked(&local[i]);
        pthread_mutex_unlock(&input_lock);
    }
    uint32_t hwnd = void_window_main();
    if (!hwnd) {
        static unsigned no_window_logs;
        if (n && no_window_logs++ < 12) void_log("[input] pump has %u messages but no main window", n);
        return;
    }
    for (int i = 0; i < n; ++i) {
        if (local[i].wparam == 13 && (local[i].msg == 0x0100u || local[i].msg == 0x0101u))
            void_log("[input] pump Enter msg=%04X hwnd=%08X", local[i].msg, hwnd);
        if (!local[i].msg || (local[i].msg>=UI_PROBE && local[i].msg<=UI_SAVE_DELETE))continue;
        if (local[i].touch && (uint32_t)local[i].touch != __atomic_load_n(&touch_epoch, __ATOMIC_ACQUIRE)) continue;
        if (local[i].context && local[i].context != __atomic_load_n(&touch_cursor_context, __ATOMIC_ACQUIRE)) continue;
        if (local[i].msg == 0x0100u || local[i].msg == 0x0101u) {
            /* Decide and record under the lock a reset holds: a reset either
             * sees this DOWN as delivered or drops it as stale. A touch UP the
             * guest has no DOWN for is a repeated ledger release; drop it. */
            uint32_t vk = local[i].wparam & 0xFFu;
            pthread_mutex_lock(&input_lock);
            int deliver = (!local[i].touch || (uint32_t)local[i].touch == touch_epoch) &&
                          !(local[i].touch && local[i].msg == 0x0101u && !guest_key_down[vk]);
            if (deliver) guest_key_down[vk] = local[i].msg == 0x0100u;
#ifdef RECOMP_TRACE
            if (vk == 'M')
                void_log("[help-key] pump msg=%04X touch=%d epoch=%u deliver=%d",
                    local[i].msg, local[i].touch, touch_epoch, deliver);
#endif
            pthread_mutex_unlock(&input_lock);
            if (!deliver) continue;
        }
        if (local[i].touch && local[i].context &&
            (local[i].wparam == 0x76u || local[i].wparam == 0x77u) &&
            (local[i].msg == 0x100u || local[i].msg == 0x101u)) {
            extern void void_post_touch_key(uint32_t,uint32_t,uint32_t,uint32_t,uint64_t,uint32_t);
            void_post_touch_key(hwnd, local[i].msg, local[i].wparam, local[i].lparam,
                local[i].context, (uint32_t)local[i].touch);
        } else void_post_message(hwnd, local[i].msg, local[i].wparam, local[i].lparam);
    }
}

static int text_queue(const uint16_t *text, int length, uint64_t context)
{
    pthread_mutex_lock(&input_lock);
    uint64_t current=__atomic_load_n(&touch_cursor_context, __ATOMIC_RELAXED);
    if (!touch_game_active || (current&3u)!=3u || context!=current || pending_count>512-length) {
        pthread_mutex_unlock(&input_lock);return 0;
    }
    /* Text belongs to the UI scene, independently of pointer-cancel epochs. */
    for (int i=0;i<length;++i)pending[pending_count++]=(pending_t){0x0102u,text[i],1,0,context};
    pthread_mutex_unlock(&input_lock);return 1;
}

static int text_submit(const uint16_t *text, int length, uint64_t context)
{
    if (length<0 || length>256 || (length&&!text)) return 0;
    for (int i=0;i<length;++i) {
        uint16_t value=text[i];
        if (value<32 || (value>=0x7F && value<=0x9F) || value==0x2028 || value==0x2029) return 0;
        if (value>=0xD800 && value<=0xDBFF) {
            if (++i>=length || text[i]<0xDC00 || text[i]>0xDFFF) return 0;
        } else if (value>=0xDC00 && value<=0xDFFF) return 0;
    }
    return text_queue(text,length,context);
}

static int text_delete(int before, uint64_t context)
{
    if (before<0 || before>256) return 0;
    pthread_mutex_lock(&input_lock);
    uint64_t current=__atomic_load_n(&touch_cursor_context,__ATOMIC_RELAXED);
    if (!touch_game_active || (current&3u)!=3u || context!=current || pending_count>512-before*2) {
        pthread_mutex_unlock(&input_lock);return 0;
    }
    uint32_t parameter=1u|(void_vk_to_dik(8)<<16);
    for (int i=0;i<before;++i) {
        pending[pending_count++]=(pending_t){0x0100u,8,parameter,0,context};
        pending[pending_count++]=(pending_t){0x0101u,8,parameter|0xC0000000u,0,context};
    }
    pthread_mutex_unlock(&input_lock);return 1;
}

static void touch_key_locked(uint32_t vk, int down)
{
    touch_keys[vk] = down != 0;
    if (down) touch_key_ledger[vk] = 1;
    if (!physical_keys[vk] && !(vk == 0x2E && delete_released)) key_locked(vk, down);
}

#if !BS2_BS1_HOOKS
/* Sampled once by the VM-owned BS2 viewport poll, not by Android's event rate.
 * Physical pads retain their original path and the passive gameplay overlay. */
int void_input_bs2_move(float out[2], uint64_t *released)
{
    pthread_mutex_lock(&input_lock);
    int active = touch_game_active && (touch_cursor_context & 3u) == 2u &&
        !touch_blocked && !pad_present &&
        !(__atomic_load_n(&touch_vehicle_flags, __ATOMIC_RELAXED) & (1u << 12));
    out[0] = active ? touch_move_x : 0;
    out[1] = active ? touch_move_y : 0;
    *released = touch_move_release_serial;
    pthread_mutex_unlock(&input_lock);
    /* JNI carries the effective stick vector, not a separate contact bit.
     * A centered/dead-zone contact has the same idle semantics as no contact. */
    return active && (out[0] != 0 || out[1] != 0);
}
#endif

static void touch_button_locked(int button, int down)
{
    touch_buttons[button] = down != 0;
    /* Native UI touch packets accept only LMB; other buttons keep their
     * existing immediate path rather than entering the LMB ACK protocol. */
    int ui=button==0 && touch_game_active && (touch_cursor_context&3u)==3u;
    if (down && !ui) touch_button_ledger[button] = 1;
    /* The ledger alone releases published UI ownership during a reset. An
     * intent cancelled before its DOWN was published must not generate UP. */
    if(ui && touch_releasing)return;
    if (ui || !physical_buttons[button]) mouse_button_locked(button, down);
}

static void touch_actions_locked(uint32_t mask)
{
    uint32_t changed = touch_held ^ mask;
    for (unsigned bit = 0; bit < TOUCH_ACTION_BITS; ++bit) {
        if (!(changed & (1u << bit))) continue;
        int down = (mask & (1u << bit)) != 0;
        if (bit < 2) touch_button_locked((int)bit, down);
        else if (bit == 5 || bit == 6) {
            if (down) touch_wheel_pending += bit == 5 ? 120 : -120;
        } else if (bit == 27) {
            /* Retail OpenAbilityMenu/OpenWeaponMenu. The release stays latched until the
             * pump runs PortTouchRadialClose, including when this reset dropped the finger. */
            if (down) {
                int mode = radial_mode_request == 0 || radial_mode_request == 1 ? radial_mode_request :
                    (__atomic_load_n(&touch_vehicle_flags, __ATOMIC_ACQUIRE) & (1u << 28) ? 1 : 0);
                radial_mode = mode;
                radial_mode_request = -1;
                if (radial_close_pending) radial_reopen = 1;
                touch_pad_buttons = mode == 1 ? 0x0100u : 0x0200u;
            } else {
                radial_close_pending = 1;
                radial_reopen = 0;
                touch_right_x = touch_right_y = 0;
            }
            ++touch_packet;
            void_log("[touch-radial] %s shoulder=%04X mode=%d packet=%u", down ? "open" : "close",
                touch_pad_buttons, radial_mode, touch_packet);
        } else {
            static const uint8_t keys[32] = {
#if BS2_BS1_HOOKS
                0,0,32,'C','E',0,0,27,0x77,0x78,'Q','L','M',
                0x70,0x71,0x72,0x73,0x74,0x75,'B','T','Z',0xA2,
                'R','F','V','H',0,0,0,0,0
#else
                0,0,32,'C','F',0,0,27,0x7B,0x7A,'Q','L','M',
                0x70,0x71,0x72,0x73,0x74,0x75,0xDD,'T','Z',0xA0,   /* bit 22: Shift = GunButtAndDash, melee */
                'R',0xA2,'B',0xA4,0,0,0,0,0  /* bit 26: left Alt = TKShield, M = ShowHelp remains on bit 12 */
#endif
            };
#if !BS2_BS1_HOOKS
            if (bit == 7 && !down) {
                extern void void_bs2_pause_trace_request(void);
                void_bs2_pause_trace_request();
            }
#endif
            if (keys[bit]) touch_key_locked(keys[bit], down);
        }
    }
    touch_held = mask;
}

static void touch_wheel_flush_locked(void)
{
    if (!touch_wheel_pending) return;
    /* The original wheel script indexes the old ActiveHoldable while a new weapon unequips. */
    if (__atomic_load_n(&touch_weapon_slots, __ATOMIC_ACQUIRE) & (1u << 22)) return;
    uint64_t now = void_monotonic_ns();
    if (now < touch_wheel_ready_ns) return;
    int delta = touch_wheel_pending > 0 ? 120 : -120;
    touch_wheel_pending -= delta;
    touch_wheel_ready_ns = now + UINT64_C(25000000); /* Separate repeated buffered reads in one engine tick. */
    mouse_dz += delta; touch_wheel += delta;
    int was = touch_dispatch;
    touch_dispatch = (int)touch_epoch;
    ring_push(&mouse_ring, 8, (uint32_t)delta);
    pend(0x020Au, ((uint32_t)(delta & 0xFFFF) << 16) | mouse_wparam_locked(),
         ((uint32_t)(cursor_y & 0xFFFF) << 16) | (uint32_t)(cursor_x & 0xFFFF));
    touch_dispatch = was;
}

static void touch_remove_events_locked(ring_t *ring)
{
    int count = 0;
    for (int i = 0; i < ring->count; ++i) {
        int src = (ring->head + i) % RING, dst = (ring->head + count) % RING;
        if (ring->touch[src]) continue;
        ring->e[dst] = ring->e[src]; ring->touch[dst] = 0; ++count;
    }
    ring->count = count;
}

static void touch_reset_locked(void)
{
    static unsigned reset_logs;
    if (reset_logs++ < 64)
        void_log("[touch-menu] reset epoch=%u probe=%d tap=%d button=%d menu=%d/%d",
                 (unsigned)touch_epoch, (int)ui_probe_status, (int)ui_tap.active, (int)ui_button_waiting,
                 (int)menu_current, (int)menu_count);
    __atomic_add_fetch(&touch_epoch, 1, __ATOMIC_RELEASE);
    touch_dispatch = (int)touch_epoch;
    ui_waiting=0;ui_logical_context=0;ui_ack_valid=0;ui_button_waiting=0;ui_generic_touch_until=0;
    memset(&ui_tap, 0, sizeof ui_tap);
    memset(&menu_contact, 0, sizeof menu_contact);
    tap_axis_tag = -1;
    ui_button_buffered = ui_button_polled = tap_axis_valid = tap_flash_valid = 0;
    ui_motion_progress = 0;
    if (movie_escape_until) {
        movie_escape_until = 0;
        /* Bit 7 is the touch-action Escape (pause). Leave that hold to touch_actions_locked. */
        if (touch_keys[0x1B] && !(touch_held & (1u << 7)) && !physical_keys[0x1B]) touch_key_locked(0x1B, 0);
    }
    ui_probe_status=-1;ui_probe_context=0;ui_probe_epoch=0;ui_scroll_pending=0;
    ui_target_clear=1;
    touch_releasing=1;
    touch_remove_events_locked(&key_ring); touch_remove_events_locked(&mouse_ring);
    int count = 0;
    for (int i = 0; i < pending_count; ++i) if (!pending[i].touch) pending[count++] = pending[i];
    pending_count = count;
    if (menu_current>=0 && menu_current<256) touch_key_locked((uint32_t)menu_current,0);
    menu_current=-1;menu_head=menu_count=menu_phase=menu_polled=0;
    menu_hint_key=0;
    menu_current_hint=menu_cancelled=0;menu_transaction_started=0;
    menu_delete_polls=0;
    menu_delete_reader=menu_delete_up_wait=menu_delete_vk_required=0;
    menu_delete_started=0;
    memset(&menu_save_hover,0,sizeof menu_save_hover);
    memset(&menu_delete_target,0,sizeof menu_delete_target);
    memset(&menu_save_select,0,sizeof menu_save_select);
    ui_probe_save_slot=0; ui_probe_save_id=ui_probe_save_selected=0;
    menu_hint_movie=0;menu_hint_frame=0;menu_started=0;
    menu_binding_context=menu_hover_serial=0;
    menu_context=0;menu_epoch=0;
    touch_actions_locked(0);
    /* A reset is never a selection. The shoulder stays down until the pump unpauses. */
    radial_commit = 0;
    radial_reopen = 0;
    /* Re-issue neutral for the release ledger even after repeated cancels:
     * a preceding generation's UP may already be in a consumer's local queue.
     * Window-message keys are re-released only while the guest's queue holds
     * their DOWN without an UP; the pump drops any remaining duplicate. */
    /* shortcut: an original UI widget which already consumed DOWN may treat
     * this UP as OnClicked. Preserve the existing release ledger until the
     * original focus/capture cancellation route is verified; no UI cancel
     * side-effect acceptance is claimed by the host ownership fixtures. */
    for (unsigned i = 0; i < 256; ++i)
        if (touch_key_ledger[i] && guest_key_down[key_message_vk(i)] && !physical_keys[i] &&
            !(i == 0x2E && delete_released)) key_locked(i, 0);
    for (unsigned i = 0; i < 8; ++i)
        if (touch_button_ledger[i] && !physical_buttons[i]) mouse_button_locked((int)i, 0);
    memset(ui_mouse_buttons,0,sizeof ui_mouse_buttons);
    memset(touch_key_latched, 0, sizeof touch_key_latched);
    memset(touch_mouse_latched, 0, sizeof touch_mouse_latched);
    mouse_dx -= touch_mouse_dx; mouse_dy -= touch_mouse_dy; mouse_dz -= touch_wheel;
    touch_mouse_dx = touch_mouse_dy = touch_wheel = 0;
    touch_wheel_pending = 0; touch_wheel_ready_ns = 0;
    touch_remainder_x = touch_remainder_y = 0;
    touch_look_x = touch_look_y = touch_whole_x = touch_whole_y = 0;
    if (touch_connected || touch_stick_x || touch_stick_y || touch_pad_buttons || touch_right_x || touch_right_y || touch_gyro_x || touch_gyro_y)
        ++touch_packet;
    touch_connected = 0; touch_stick_x = touch_stick_y = 0;
    touch_move_store_locked(0, 0);
    if (!radial_close_pending) { touch_pad_buttons = 0; touch_right_x = touch_right_y = 0; }
    touch_gyro_x = touch_gyro_y = 0;
    /* A cancelled swipe must not leave the original bar showing its preview. */
    if (weapon_previewing) { weapon_pending = 3u << 8; weapon_previewing = 0; }
    touch_blocked = 0; touch_dispatch = 0;touch_releasing=0;
}

void void_input_touch_reset(void)
{
    pthread_mutex_lock(&input_lock); touch_reset_locked(); pthread_mutex_unlock(&input_lock);
}

static void touch_observe_game(void)
{
    if (!void_touch_game_read) return;
    uint32_t snapshot[4], details[2] = {0, 0};
    int result=void_touch_game_read(snapshot);
    if (result < 0) return; /* Android lifecycle snapshots do not own the VM. */
    if (result > 0 && void_touch_game_details) (void)void_touch_game_details(details);
    __atomic_store_n(&touch_weapon_slots, details[0], __ATOMIC_RELEASE);
    __atomic_store_n(&touch_vehicle_flags, details[1], __ATOMIC_RELEASE);
    uint32_t choices[2] = {0, 0};
    if (result > 0 && void_touch_ios_choices) void_touch_ios_choices(choices);
    for (unsigned i = 0; i < 2; ++i) __atomic_store_n(&touch_ios_choices[i], choices[i], __ATOMIC_RELEASE);
    int log_context=0;
    int inventory_allowed = result > 0 && snapshot[0] == 1 && !(details[1] & ((1u << 12) | (1u << 14)));
    pthread_mutex_lock(&input_lock);
    static int previously_overlay = 1;
    int overlay = touch_overlay_shown();
    if (overlay != previously_overlay) {
        touch_reset_locked();
        previously_overlay = overlay;
    }
    if (result > 0) {
        int changed = !touch_game_active || memcmp(snapshot, touch_game_snapshot, sizeof snapshot);
        uint64_t before=__atomic_load_n(&touch_cursor_context, __ATOMIC_RELAXED);
        uint64_t flags=snapshot[0]==1 ? 2u : snapshot[0]==2 ? 3u : 1u;
        /* Low bits can drift from the snapshot without the four words changing
         * (a graphics reset stalls the movie, then gameplay resumes). A pure
         * mismatch must not drop a press that is still held. */
        int drift = (before & 3u) != flags;
        if (changed) {
            touch_reset_locked();
            memcpy(touch_game_snapshot, snapshot, sizeof snapshot);
            touch_game_active=touch_game_seen=1;
            __atomic_store_n(&touch_vehicle, (int)snapshot[2], __ATOMIC_RELEASE);
        } else if (drift) touch_blocked = 0;
        if ((changed || drift) && physical_mouse_context) physical_mouse_release_locked();
        if (changed || drift)
            __atomic_store_n(&touch_cursor_context, (((before>>2)+1)<<2)|flags, __ATOMIC_RELEASE);
        if (!touch_game_logged && snapshot[0]) { touch_game_logged=1;log_context=1; }
    } else if (touch_game_active) {
        if (physical_mouse_context) physical_mouse_release_locked();
        touch_reset_locked();touch_game_active=0;
        __atomic_store_n(&touch_vehicle, -1, __ATOMIC_RELEASE);
        uint64_t before=__atomic_load_n(&touch_cursor_context, __ATOMIC_RELAXED);
        __atomic_store_n(&touch_cursor_context, (((before>>2)+1)<<2)|1u, __ATOMIC_RELEASE);
    }
    uint64_t context = touch_cursor_context;
    static uint64_t inventory_at;
    uint64_t now = void_monotonic_ns();
    int sample_inventory = inventory_allowed && void_touch_inventory &&
        (touch_inventory.context != context || now - inventory_at >= 50000000u);
    if (!inventory_allowed || touch_inventory.context != context) touch_inventory.size = 0;
    if (!inventory_allowed) touch_inventory.context = 0;
    pthread_mutex_unlock(&input_lock);
    if (sample_inventory) {
        uint32_t words[TOUCH_INVENTORY_WORDS];
        unsigned size = void_touch_inventory(words, details[1]);
        pthread_mutex_lock(&input_lock);
        if (touch_cursor_context == context) {
            if (size) memcpy(touch_inventory.words, words, size * sizeof *words);
            touch_inventory.size = size;
            touch_inventory.context = context;
        }
        inventory_at = now;
        pthread_mutex_unlock(&input_lock);
    }
    if (log_context)
        void_log("[touch] script context mode=%u epoch=%u vehicle=%u viewport=%08X",
                 snapshot[0], snapshot[1], snapshot[2], snapshot[3]);
}

/* Original ShowCursor is the engine's explicit viewport cursor request.
 * Unknown remains zero until the engine publishes its first request. */
void void_input_cursor_visible(int shown)
{
    pthread_mutex_lock(&input_lock);
    if (touch_game_active || touch_game_seen) { pthread_mutex_unlock(&input_lock);return; }
    uint64_t previous = __atomic_load_n(&touch_cursor_context, __ATOMIC_RELAXED);
    uint64_t flags = 2u | (shown ? 1u : 0u);
    if ((previous & 3u) != flags) {
        if (physical_mouse_context) physical_mouse_release_locked();
        touch_reset_locked();
        __atomic_store_n(&touch_cursor_context, (((previous >> 2) + 1) << 2) | flags, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&input_lock);
}

static int touch_submit(float x, float y, float dx, float dy, uint32_t held, uint64_t expected_context)
{
#ifdef RECOMP_TRACE
    if (((touch_held ^ held) & (1u << 25)) != 0)
        void_log("[help-key] submit held=%u previous=%u expected=%llX actual=%llX",
            held, touch_held, (unsigned long long)expected_context,
            (unsigned long long)__atomic_load_n(&touch_cursor_context, __ATOMIC_RELAXED));
    if (((touch_held ^ held) & (1u << 25)) != 0)
        void_log("[help-key] gate blocked=%d pending=%d active=%d epoch=%u",
            touch_blocked, pending_count, touch_game_active, touch_epoch);
#endif
    if (!isfinite(x) || !isfinite(y) || !isfinite(dx) || !isfinite(dy) ||
        fabsf(x) > 1.001f || fabsf(y) > 1.001f || fabsf(dx) > 32767 || fabsf(dy) > 32767
#if TOUCH_ACTION_BITS < 32
        || (held >> TOUCH_ACTION_BITS)
#endif
        ) {
        void_input_touch_reset(); return 0;
    }
    pthread_mutex_lock(&input_lock);
    uint64_t context=__atomic_load_n(&touch_cursor_context, __ATOMIC_RELAXED);
    static unsigned action_submit_logs;
    if ((x != 0 || y != 0 || dx != 0 || dy != 0 || held) && action_submit_logs++ < 64)
        void_log("[touch-submit] x=%.3f y=%.3f dx=%.3f dy=%.3f held=%u expected=%llX actual=%llX",
            x, y, dx, dy, held, (unsigned long long)expected_context, (unsigned long long)context);
#ifdef RECOMP_TRACE
    static unsigned submit_logs;
    if (submit_logs++ < 48)
        void_log("[input-submit] held=%u expected=%llX actual=%llX active=%d", held,
            (unsigned long long)expected_context, (unsigned long long)context, touch_game_active);
#endif
    if (expected_context != UINT64_MAX && expected_context != context) {
#ifdef RECOMP_TRACE
        void_log("[input-stale] held=%u expected=%llX actual=%llX", held,
            (unsigned long long)expected_context, (unsigned long long)context);
#endif
        touch_reset_locked(); pthread_mutex_unlock(&input_lock); return 0;
    }
    /* Snapshot mode3 is the original non-Flash photo-grading input context.
     * It hides every overlay control, but still accepts its PC dismiss click.
     * Loading/unknown flags1 remain blocked; neither UI accepts game axes. */
    int photo_ui = touch_game_active && touch_game_snapshot[0] == 3u;
    if (touch_game_active && (context&3u)==3u && (held&1u) && !(touch_held&1u) &&
        !(void_bioshock_movie_skip && void_bioshock_movie_skip()) &&
        (ui_probe_context!=context || ui_probe_epoch!=touch_epoch || ui_probe_status<=0)) {
        pthread_mutex_unlock(&input_lock); return 0;
    }
    if (((context&3u)==1u && !photo_ui) || (touch_game_active && ((context&3u)==3u || photo_ui) &&
        (x!=0 || y!=0 || dx!=0 || dy!=0 || (held&~1u)))) {
        touch_reset_locked();pthread_mutex_unlock(&input_lock);return 0;
    }
    /* A stall sets the block after reset, so touch_held is already 0 and the
     * matching UP never arrives. Accept that next press. A block raised while
     * a finger is still down keeps rejecting until the release. */
    if (touch_blocked && held && touch_held) { pthread_mutex_unlock(&input_lock); return 0; }
    touch_blocked = 0;
    /* DI consumers may poll only immediate state and leave history unread.
     * Only the ordered message queue owns touch packet backpressure. */
    if (pending_count > 464) {
        touch_reset_locked(); touch_blocked = held != 0;
        pthread_mutex_unlock(&input_lock); return 0;
    }
    if (x != 0 || y != 0 || dx != 0 || dy != 0 || held) touch_active_ns = void_monotonic_ns();
    touch_dispatch = (int)touch_epoch;
    float length = hypotf(x, y);
    if (length > 1) { x /= length; y /= length; }
    /* Compensate for DefaultInput's 0.2 dead zone only on nonzero axes.
     * Java supplies exact zero within the configured radial dead zone. */
    float out_x = x == 0 ? 0 : copysignf(0.2f + 0.8f * fabsf(x), x);
    float out_y = y == 0 ? 0 : copysignf(0.2f + 0.8f * fabsf(y), y);
    int16_t sx = (int16_t)lrintf(out_x * 32767), sy = (int16_t)lrintf(out_y * 32767);
    /* A UI mouse click must not create axes. Menus with UseController=0
     * disconnect the virtual pad for original PC pointer input; gameplay
     * keeps it neutral, and legacy unknown starts on movement. */
    int present = void_touch_gamepad_present && void_touch_gamepad_present();
    int connected = (present && (context & 3u) != 2u ? touch_connected : present ||
                    (context & 3u) == 2u ||
                    ((context & 3u) == 0u && (touch_connected || sx || sy || (held & TOUCH_PICKER))));
#if !BS2_BS1_HOOKS
    /* The original PC Axis handler consumes touch_move_x/y at the end of
     * the viewport poll. Do not send a second copy through XInput. */
    connected = 0;
    sx = sy = 0;
#endif
    if (connected != touch_connected || sx != touch_stick_x || sy != touch_stick_y) ++touch_packet;
    touch_connected = connected; touch_stick_x = sx; touch_stick_y = sy;
    touch_move_store_locked(x, y);
    float rx = dx * MOUSE_SUBCOUNTS + touch_remainder_x, ry = dy * MOUSE_SUBCOUNTS + touch_remainder_y;
    int32_t look_x = (int32_t)rx, look_y = (int32_t)ry;
    touch_remainder_x = rx - (float)look_x; touch_remainder_y = ry - (float)look_y;
    /* Finger motion is a displacement, never a speed-limited controller axis. */
    if (abs(touch_look_x + look_x) < TOUCH_LOOK_LIMIT) touch_look_x += look_x;
    if (abs(touch_look_y + look_y) < TOUCH_LOOK_LIMIT) touch_look_y += look_y;
    touch_whole_x += look_x; touch_whole_y += look_y;
    int mx = touch_whole_x / MOUSE_SUBCOUNTS, my = touch_whole_y / MOUSE_SUBCOUNTS;
    touch_whole_x -= mx * MOUSE_SUBCOUNTS; touch_whole_y -= my * MOUSE_SUBCOUNTS;
    if (mx || my) {
        /* touch_look_* is already flushed into the DI ring by ring_take. A second
         * ring_push here would double the turn. Whole counts stay on mouse_dx. */
        mouse_cursor_locked(mx, my);
        static unsigned look_logs;
        if (look_logs++ < 32)
            void_log("[touch] look dx=%d dy=%d context=%llX", mx, my, (unsigned long long)context);
    }
    touch_actions_locked(held);
    touch_dispatch = 0;
    pthread_mutex_unlock(&input_lock);
    return 1;
}

void void_input_touch(float x, float y, float dx, float dy, uint32_t held)
{
    (void)touch_submit(x, y, dx, dy, held, UINT64_MAX);
}

/* Quick-pick direction, up and right positive. Accepted only while the picker
 * shoulder is held in the same gameplay context: original UTPlayerInput then
 * consumes and zeroes aTurn/aLookup, so a stray stick cannot turn the camera.
 * Original 00A0FECE negates RightY; UTHUD cell 0 is drawn at the top. */
static int touch_stick(float x, float y, uint64_t expected_context)
{
    if (!isfinite(x) || !isfinite(y) || fabsf(x) > 1.001f || fabsf(y) > 1.001f) {
        void_input_touch_reset(); return 0;
    }
    pthread_mutex_lock(&input_lock);
    uint64_t context=__atomic_load_n(&touch_cursor_context, __ATOMIC_RELAXED);
    if (expected_context != context) { touch_reset_locked(); pthread_mutex_unlock(&input_lock); return 0; }
    if ((context&3u)==1u || (context&3u)==3u || !(touch_held & TOUCH_PICKER)) {
        pthread_mutex_unlock(&input_lock); return x == 0 && y == 0;
    }
    float length = hypotf(x, y);
    if (length > 1) { x /= length; y /= length; }
    /* The same per-axis 0.2 dead zone compensation as the left stick. */
    float out_x = x == 0 ? 0 : copysignf(0.2f + 0.8f * fabsf(x), x);
    float out_y = y == 0 ? 0 : copysignf(0.2f + 0.8f * fabsf(y), y);
    int16_t sx = (int16_t)lrintf(out_x * 32767), sy = (int16_t)lrintf(out_y * 32767);
    if (sx != touch_right_x || sy != touch_right_y) ++touch_packet;
    touch_right_x = sx; touch_right_y = sy;
    pthread_mutex_unlock(&input_lock);
    return 1;
}

/* One axis for DefaultInput's per-axis 0.2 dead zone, as the left stick sends it. */
static int16_t touch_axis(float value)
{
    if (!(fabsf(value) > 0)) return 0;
    value = fminf(1.0f, fabsf(value)) * (value < 0 ? -1.0f : 1.0f);
    return (int16_t)lrintf(copysignf(0.2f + 0.8f * fabsf(value), value) * 32767);
}

/* The console branch of UTVehicle.SetInputs for look-steered vehicles, which
 * the PC driving path skips: the stick's deflection is the throttle (pulled
 * into the reverse region it reverses) and the view steers. PlayerDriving's
 * ProcessDrive passes -aStrafe as steering, so the pad's X carries -steering.
 * Steering stays neutral while the stick rests: looking around never drives. */
static void touch_look_steer(float x, float y, const float steer[3], uint32_t flags,
                             int16_t *out_x, int16_t *out_y)
{
    float strafe = fmaxf(-1.0f, fminf(1.0f, -x * steer[2])), throttle = y;
    if (flags & 16u) {
        int reverse = y < steer[1] || (y < 0 && fabsf(strafe) < -y);
        throttle = fminf(1.0f, sqrtf(y * y + strafe * strafe));
        if (reverse) throttle = -throttle;
    }
    float steering = throttle < 0 && (flags & 32u) ? -steer[0] : steer[0];
    *out_x = touch_axis(-steering); *out_y = touch_axis(throttle);
}

/* A physical gamepad (GameActivity.nativeGamepad) is the original XInput
 * controller 0 in every context the original UpdateInput 10DA2EA0 polls:
 * gameplay uses the User.ini XENON_* bindings, every *UIActive context its own
 * (UIHighlight*, AcceptOrSelect, CancelOrExit), so menus need no arrow keys.
 * A press made and released between two polls still shows in the next one;
 * a trigger keeps its peak until the poll that reports it. */
static int pad_playstation;
static uint16_t pad_buttons, pad_pressed;
static uint8_t pad_left_trigger, pad_right_trigger, pad_left_peak, pad_right_peak;
static int16_t pad_lx, pad_ly, pad_rx, pad_ry;
/* Last use of the pad; the PC mouse follows the later of it and touch_active_ns. */
static uint64_t pad_active_ns;
static uint32_t pad_rumble;
static uint64_t pad_rumble_ns;
static unsigned pad_state_logs, pad_shown_logs;
enum { PAD_MENU_BUTTONS = 0x301f };
static int pad_menu_active;
static uint16_t pad_menu_previous, pad_menu_release;

int void_input_pad_present(void)
{
    return __atomic_load_n(&pad_present, __ATOMIC_ACQUIRE);
}

int void_input_pad_firing(void)
{
    pthread_mutex_lock(&input_lock);
    /* Primary and secondary fire are the two XInput triggers; match the game's 90 threshold. */
    int firing = pad_present && (pad_left_trigger > 90 || pad_right_trigger > 90);
    pthread_mutex_unlock(&input_lock);
    return firing;
}

static __attribute__((unused)) int touch_gyro_submit(float x,float y,float dx,float dy,uint32_t held,uint64_t expected_context)
{
    int physical = void_input_pad_present();
    if (!touch_submit(x,y,physical?0.f:dx,physical?0.f:dy,held,expected_context)) return 0;
    if (!physical) return 1;
    float fx=dx*MOUSE_SUBCOUNTS,fy=dy*MOUSE_SUBCOUNTS;
    if (!isfinite(fx)||!isfinite(fy)||fabsf(fx)>TOUCH_LOOK_LIMIT||fabsf(fy)>TOUCH_LOOK_LIMIT) return 1;
    pthread_mutex_lock(&input_lock);
    uint64_t context=__atomic_load_n(&touch_cursor_context,__ATOMIC_RELAXED);
    if (pad_present&&context==expected_context&&(context&3u)==2u) {
        int32_t gx=(int32_t)lrintf(fx),gy=(int32_t)lrintf(fy);
        int64_t next_x=(int64_t)touch_gyro_x+gx,next_y=(int64_t)touch_gyro_y+gy;
        if(llabs(next_x)<TOUCH_LOOK_LIMIT)touch_gyro_x=(int32_t)next_x;
        if(llabs(next_y)<TOUCH_LOOK_LIMIT)touch_gyro_y=(int32_t)next_y;
        if(gx||gy)++touch_packet;
    }
    pthread_mutex_unlock(&input_lock);
    return 1;
}

/* The PC Pause movie has an incomplete controller binding table. Its direct
 * menu commands own these buttons while the movie is on top. */
unsigned void_input_pad_menu(int enabled)
{
    pthread_mutex_lock(&input_lock);
    unsigned pressed = 0;
    if (enabled && pad_present) {
        uint16_t now = pad_buttons & PAD_MENU_BUTTONS;
        if (pad_ly > 16384) now |= 1;
        if (pad_ly < -16384) now |= 2;
        if (pad_lx < -16384) now |= 4;
        if (pad_lx > 16384) now |= 8;
        if (pad_menu_active) pressed = (now | (pad_pressed & PAD_MENU_BUTTONS)) & ~pad_menu_previous;
        pad_menu_previous = now;
        pad_menu_release |= pad_buttons & PAD_MENU_BUTTONS;
        pad_pressed &= ~PAD_MENU_BUTTONS;
    } else pad_menu_previous = 0;
    pad_menu_active = enabled && pad_present;
    pthread_mutex_unlock(&input_lock);
    return pressed;
}

static int16_t touch_aim_axis(float value)
{
    return value == 0.f ? 0 : (int16_t)lrintf(copysignf(0.225f + 0.775f * fabsf(value), value) * 32767.f);
}

/* Called by the JNI entry below; host fixtures build this file without UT3_ANDROID_APP. */
static int android_pad_removed;

int void_input_expected_pad_removal(void)
{
    return __atomic_load_n(&android_pad_removed, __ATOMIC_ACQUIRE);
}

static __attribute__((unused)) int pad_set(int present, int playstation, uint32_t buttons, uint32_t left_trigger, uint32_t right_trigger,
                   int lx, int ly, int rx, int ry)
{
    if (buttons > 0xFFFFu || left_trigger > 255 || right_trigger > 255 || lx < -32768 || lx > 32767 ||
        ly < -32768 || ly > 32767 || rx < -32768 || rx > 32767 || ry < -32768 || ry > 32767) return 0;
    if (!present) buttons = left_trigger = right_trigger = 0, lx = ly = rx = ry = 0;
    pthread_mutex_lock(&input_lock);
    int arrived = present && !pad_present, removed = !present && pad_present;
    if (arrived || removed) __atomic_store_n(&android_pad_removed, removed, __ATOMIC_RELEASE);
    /* Log edges the original consumer sees: buttons and the trigger threshold 90. */
    int edge = buttons != pad_buttons || (left_trigger > 90) != (pad_left_trigger > 90) ||
        (right_trigger > 90) != (pad_right_trigger > 90);
    if (arrived || removed || buttons != pad_buttons || left_trigger != pad_left_trigger ||
        right_trigger != pad_right_trigger || lx != pad_lx || ly != pad_ly || rx != pad_rx || ry != pad_ry)
        ++touch_packet;
    if (present) {
        pad_pressed |= (uint16_t)(buttons & ~(uint32_t)pad_buttons);
        if (left_trigger > pad_left_peak) pad_left_peak = (uint8_t)left_trigger;
        if (right_trigger > pad_right_peak) pad_right_peak = (uint8_t)right_trigger;
        /* Activity beyond the original thresholds: 0.225 stick dead zone, 8689, trigger 90. */
        if (arrived || buttons || left_trigger > 90 || right_trigger > 90 || abs(lx) > 7373 || abs(ly) > 7373 ||
            abs(rx) > 8689 || abs(ry) > 8689) pad_active_ns = void_monotonic_ns();
    } else {
        pad_pressed = 0; pad_left_peak = pad_right_peak = 0; pad_active_ns = 0;
        touch_gyro_x = touch_gyro_y = 0;
    }
    /* A failed poll clears the gate 111299F0 (10DA333B); only WndProc case
     * WM_DEVICECHANGE (10DA290F) sets it again, as Windows does on arrival. */
    if (arrived && pending_count < 512) pend(0x0219u, 0x8000u, 0);
    __atomic_store_n(&pad_present, present != 0, __ATOMIC_RELEASE);
    pad_playstation = playstation;
    pad_menu_release &= (uint16_t)buttons;
    pad_buttons = (uint16_t)buttons;
    pad_left_trigger = (uint8_t)left_trigger; pad_right_trigger = (uint8_t)right_trigger;
    pad_lx = (int16_t)lx; pad_ly = (int16_t)ly; pad_rx = (int16_t)rx; pad_ry = (int16_t)ry;
    unsigned context = (unsigned)(__atomic_load_n(&touch_cursor_context, __ATOMIC_RELAXED) & 3u);
    int log_state = present && edge && pad_state_logs < 64;
    if (log_state) ++pad_state_logs;
    pthread_mutex_unlock(&input_lock);
    if (arrived) void_log("[pad] physical gamepad connected; WM_DEVICECHANGE arrival queued");
    if (removed) void_log("[pad] physical gamepad disconnected");
    if (log_state)
        void_log("[pad] state buttons=%04X lt=%u rt=%u lx=%d ly=%d rx=%d ry=%d context=%u",
                 buttons, left_trigger, right_trigger, lx, ly, rx, ry, context);
    return 1;
}

/* XINPUT_VIBRATION of controller 0 (original rumble update 10A3ECD0, every
 * tick while UseController is set; stop 10A3F600). Java polls it. */
void void_input_pad_rumble(uint32_t index, uint16_t left, uint16_t right)
{
    static int logged;
    if (index) return;
    pthread_mutex_lock(&input_lock);
    pad_rumble = (uint32_t)left << 16 | right;
    pad_rumble_ns = void_monotonic_ns();
    int first = (left || right) && !logged++;
    pthread_mutex_unlock(&input_lock);
    if (first) void_log("[pad] first rumble: motors %u/%u", left, right);
}

/* Original UpdateInput suppresses its PC mouse when UseController is set.
 * Our gameplay pad supplies movement while the touch surface still supplies
 * original mouse bindings. This pure host query changes only that one gate;
 * it does not poll, consume, reconnect, or inspect guest state. A physical pad
 * keeps UseController set in menus too, so a finger there needs the same
 * exception; while the pad was used last, the original controller behavior
 * (no PC mouse, console prompts through 10A7354E) stays. */
int void_input_touch_pc_mouse(void)
{
    pthread_mutex_lock(&input_lock);
    uint64_t context = __atomic_load_n(&touch_cursor_context, __ATOMIC_RELAXED);
    int touch_owns = !pad_present || touch_active_ns >= pad_active_ns;
    int mouse_owns = physical_mouse_context == context && physical_mouse_ns && physical_mouse_ns >= pad_active_ns;
    int enabled = mouse_owns || (touch_game_active && !touch_blocked && touch_owns &&
        ((context & 3u) == 2u ? touch_connected : (context & 3u) == 3u && pad_present));
    pthread_mutex_unlock(&input_lock);
    return enabled;
}

/* 1: a finger plays right now: it holds the stick or a button, or turned the view a moment ago. */
int void_input_touch_busy(void)
{
    pthread_mutex_lock(&input_lock);
    int busy = touch_move_x != 0 || touch_move_y != 0 || touch_held ||
        (touch_active_ns && void_monotonic_ns() - touch_active_ns < UINT64_C(300000000));
    pthread_mutex_unlock(&input_lock);
    return busy;
}

/* 1: the physical mouse was used after the last finger and the last pad input. A stick at rest or a pad that lies there is no input. */
int void_input_mouse_last(void)
{
    pthread_mutex_lock(&input_lock);
    int last = physical_pointer_owner_ns && physical_pointer_owner_ns > touch_active_ns && physical_pointer_owner_ns > pad_active_ns;
    pthread_mutex_unlock(&input_lock);
    return last;
}

/* XINPUT_STATE is exactly 16 little-endian bytes. Movement and the weapon
 * picker use the pad; mouse deltas and original PC action bindings keep the
 * game's own behavior. consume=0 (XInputSetState) leaves latched presses
 * and trigger peaks for the next XInputGetState. */
static int xinput_state(uint32_t index, uint8_t out[16], int consume)
{
    float steer[3];
    uint32_t steer_flags = 0;
    /* Script values are read on this VM-owned XInput poll, before the lock. */
    int steering = index == 0 && void_touch_steer && void_touch_steer(steer, &steer_flags) == 1;
    pthread_mutex_lock(&input_lock);
    uint64_t context=__atomic_load_n(&touch_cursor_context,__ATOMIC_RELAXED);
    /* Menus with UseController=0 disconnect the virtual pad for the original
     * PC pointer; gameplay retains a connected neutral device. */
    int present = index == 0 && void_touch_gamepad_present && void_touch_gamepad_present();
    /* A physical pad stays connected in every context: a menu or a load must
     * neither clear the gate 111299F0 nor raise the original ReconnectController. */
    int physical = index == 0 && pad_present;
    int connected = physical || (index == 0 && (present || (context&3u)==2u ? touch_game_active||touch_connected :
                                  (context&3u)==0u&&touch_connected));
#if !BS2_BS1_HOOKS
    connected = physical; /* PC touch axes do not announce a controller. */
#endif
    if (connected) {
        if (!touch_pad_announced && pending_count < 512) {
            pend(0x0219u, 0x8000u, 0);
            touch_pad_announced = 1;
            void_log("[input] virtual XInput arrival queued");
        }
        int16_t x = touch_stick_x, y = touch_stick_y;
        int16_t rx = touch_right_x, ry = touch_right_y;
        uint16_t buttons = touch_pad_buttons;
        if ((touch_held & TOUCH_PICKER) || radial_close_pending) {
            static unsigned radial_logs;
            if (consume && radial_logs++ < 12) void_log("[touch-radial] XInput poll shoulder=%04X packet=%u",buttons,touch_packet);
            /* The game uses either stick for its active radial. Suppress walking while selecting
             * and while the release is waiting for the movie to unpause. */
            x = rx; y = ry;
        }
        uint8_t left = 0, right = 0;
        if (steering && (context&3u)==2u && (touch_move_x != 0 || touch_move_y != 0))
            touch_look_steer(touch_move_x, touch_move_y, steer, steer_flags, &x, &y);
        if (physical) {
            /* Raw values: the original bindings apply DeadZone=0.225 and the
             * directional thresholds 23547/8689 themselves. The stick in hand
             * wins over the touch stick once it leaves its rest. */
            if (!pad_menu_active && ((!x && !y) || abs(pad_lx) > 7373 || abs(pad_ly) > 7373)) { x = pad_lx; y = pad_ly; }
            if (pad_rx || pad_ry) { rx = pad_rx; ry = pad_ry; }
            uint16_t masked = pad_menu_active ? PAD_MENU_BUTTONS : pad_menu_release;
            buttons |= (pad_buttons | pad_pressed) & ~masked;
            left = pad_left_trigger > pad_left_peak ? pad_left_trigger : pad_left_peak;
            right = pad_right_trigger > pad_right_peak ? pad_right_trigger : pad_right_peak;
            if (touch_gyro_x || touch_gyro_y) {
                float magnitude = fmaxf(12.f * MOUSE_SUBCOUNTS,
                    hypotf((float)touch_gyro_x, (float)touch_gyro_y));
                int32_t look_x = (int32_t)rx + touch_aim_axis(touch_gyro_x / magnitude);
                int32_t look_y = (int32_t)ry + touch_aim_axis(-touch_gyro_y / magnitude);
                rx = (int16_t)(look_x < -32768 ? -32768 : look_x > 32767 ? 32767 : look_x);
                ry = (int16_t)(look_y < -32768 ? -32768 : look_y > 32767 ? 32767 : look_y);
                if (consume) touch_gyro_x = touch_gyro_y = 0;
            }
        }
        static unsigned axis_poll_logs;
        if ((x || y) && axis_poll_logs++ < 32)
            void_log("[touch-poll] connected=%d x=%d y=%d packet=%u", connected, x, y, touch_packet);
        if (x != touch_pad_x || y != touch_pad_y) { ++touch_packet; touch_pad_x = x; touch_pad_y = y; }
        if (consume && (rx != touch_pad_rx || ry != touch_pad_ry)) {
            ++touch_packet; touch_pad_rx = rx; touch_pad_ry = ry;
        }
        memset(out, 0, 16);
        memcpy(out, &touch_packet, 4);
        memcpy(out + 4, &buttons, 2);
        out[6] = left; out[7] = right;
        memcpy(out + 8, &x, 2); memcpy(out + 10, &y, 2);
        memcpy(out + 12, &rx, 2); memcpy(out + 14, &ry, 2);
        if (physical && consume) {
            /* A latched release reaches the next poll as a new packet. */
            if ((pad_pressed & ~pad_buttons) || left != pad_left_trigger || right != pad_right_trigger) ++touch_packet;
            if ((buttons || left > 90 || right > 90) && pad_shown_logs < 64) {
                ++pad_shown_logs;
                void_log("[pad] XInput0 shown packet=%u buttons=%04X lt=%u rt=%u lx=%d ly=%d rx=%d ry=%d context=%u",
                         touch_packet, buttons, left, right, x, y, rx, ry, (unsigned)(context & 3u));
            }
            pad_pressed &= pad_menu_active ? PAD_MENU_BUTTONS : 0;
            pad_left_peak = pad_right_peak = 0;
        }
    } else if (touch_game_seen && touch_game_active) {
        touch_pad_announced = 0;
    }
    pthread_mutex_unlock(&input_lock);
    return connected;
}

void void_input_radial_aim(int mode, int commit)
{
    pthread_mutex_lock(&input_lock);
    /* Only a new touch gesture chooses its category. Movement, selection and
     * the final UP cannot change the shoulder or re-open the opposite wheel. */
    if (!(touch_held & TOUCH_PICKER) && !radial_close_pending)
        radial_mode_request = mode == 0 || mode == 1 ? mode : -1;
    radial_commit = commit ? 1 : 0;
    pthread_mutex_unlock(&input_lock);
}

int void_input_touch_pad(uint32_t index, uint8_t out[16]) { return xinput_state(index, out, 1); }
int void_input_pad_peek(uint32_t index, uint8_t out[16]) { return xinput_state(index, out, 0); }

/* Lock-free: user32 validates while holding user_lock, never input_lock. */
int void_input_touch_key_current(uint64_t context, uint32_t epoch)
{
    return context == __atomic_load_n(&touch_cursor_context, __ATOMIC_ACQUIRE) &&
        epoch == __atomic_load_n(&touch_epoch, __ATOMIC_ACQUIRE);
}

/* Custom PC wheel selection; ownership never enters the physical-key path. */
static int bs2_touch_select(int category, int slot, uint64_t context)
{
    if ((unsigned)category > 1 || (unsigned)slot > 7) return 0;
    pthread_mutex_lock(&input_lock);
    int valid = context == touch_cursor_context && (context & 3u) == 2u && !pad_present;
    if (valid) {
        uint32_t vk = category ? 0x70u + slot : '1' + slot;
        if (vk == 0x76u || vk == 0x77u) {
            /* Message-only slot pulse: no untagged DI/state path may race F.
             * Native WndProc delivers these original InputKey transitions. */
            valid = !physical_keys[vk] && pending_count <= 510;
            if (valid) {
                uint32_t scan = void_vk_to_dik(vk), param = 1u | ((scan & 0x7Fu) << 16);
                if (scan & 0x80u) param |= 0x01000000u;
                pending[pending_count++] = (pending_t){0x100u,vk,param,(int)touch_epoch,context};
                pending[pending_count++] = (pending_t){0x101u,vk,param|0xC0000000u,(int)touch_epoch,context};
                touch_key_ledger[vk] = 1; /* A delivered DOWN still gets a neutral reset UP. */
            }
            pthread_mutex_unlock(&input_lock);
            return valid;
        }
        int saved = touch_dispatch;
        touch_dispatch = (int)touch_epoch;
        touch_key_locked(vk, 1);
        touch_key_locked(vk, 0);
        touch_dispatch = saved;
    }
    pthread_mutex_unlock(&input_lock);
    return valid;
}

/* A weapon bar swipe: 1 preview a slot, 2 switch to it, 3 cancel. Only intent
 * is recorded here; the VM-owned pump writes the script's mailbox. */
static int touch_weapon(int phase, int slot, uint64_t context)
{
    if (phase < 1 || phase > 13 || phase == 11 || phase == 12 || slot < 0 || slot > (phase == 13 ? 1 : phase < 4 ? 9 : phase == 8 ? 7 : phase == 9 ? 21 : phase == 10 ? 0 : 30)) return 0;
    pthread_mutex_lock(&input_lock);
    int valid = context == touch_cursor_context && touch_game_active &&
        (((phase < 4 || phase >= 8) && (context&3u) == 2u) || (phase >= 4 && phase <= 7 && (context&3u) == 3u && (touch_weapon_slots & (1u << 21))));
    if (valid) {
        /* A switch already waiting is never replaced by a later preview. */
        if (!(((weapon_pending>>8) == 2 || (weapon_pending>>8) >= 6) && (phase == 1 || phase == 4 || phase == 5)))
            weapon_pending = phase == 3 ? 3u << 8 : ((uint32_t)phase << 8) | (uint32_t)(slot + 1);
        weapon_previewing = phase == 1;
    }
    pthread_mutex_unlock(&input_lock);
    return valid;
}

static void touch_weapon_deliver(void)
{
    if (!void_touch_weapon_request || !void_machine_is_owned || !void_machine_is_owned()) return;
    pthread_mutex_lock(&input_lock);
    uint32_t request = weapon_pending;
    uint32_t item_class = weapon_item_class;
    uint64_t serial = weapon_item_serial;
    int inventory = (request >> 8) >= 11;
    int current = !inventory || weapon_item_context == touch_cursor_context;
    pthread_mutex_unlock(&input_lock);
    if (!request) return;
    int result = inventory ? (current && void_touch_inventory_request ?
        void_touch_inventory_request(request, item_class) : -1) : void_touch_weapon_request(request);
    if (result == 0) return; /* The script has not read the previous switch yet. */
    pthread_mutex_lock(&input_lock);
    if (weapon_pending == request && weapon_item_serial == serial) weapon_pending = 0;
    pthread_mutex_unlock(&input_lock);
}

#ifdef UT3_ANDROID_APP
JNIEXPORT jboolean JNICALL Java_org_bioshock2_port_GameActivity_nativeText(JNIEnv *env, jclass cls,
    jstring value, jlong context)
{
    (void)cls;
    if (!value) return JNI_FALSE;
    jsize length=(*env)->GetStringLength(env,value);
    if (length<0 || length>256) return JNI_FALSE;
    uint16_t text[256];
    (*env)->GetStringRegion(env,value,0,length,(jchar *)text);
    if ((*env)->ExceptionCheck(env)) return JNI_FALSE;
    return text_submit(text,length,(uint64_t)context) ? JNI_TRUE : JNI_FALSE;
}
JNIEXPORT jboolean JNICALL Java_org_bioshock2_port_GameActivity_nativeDelete(JNIEnv *env, jclass cls,
    jint before, jlong context)
{
    (void)env;(void)cls;
    return text_delete(before,(uint64_t)context) ? JNI_TRUE : JNI_FALSE;
}
JNIEXPORT jboolean JNICALL Java_org_bioshock2_port_GameActivity_nativeTouch(JNIEnv *env, jclass cls,
    jfloat x, jfloat y, jfloat dx, jfloat dy, jint held, jlong context)
{
    (void)env; (void)cls;
    return touch_submit(x, y, dx, dy, (uint32_t)held, (uint64_t)context) ? JNI_TRUE : JNI_FALSE;
}
JNIEXPORT jboolean JNICALL Java_org_bioshock2_port_GameActivity_nativeTouchGyro(JNIEnv *env, jclass cls,
    jfloat x, jfloat y, jfloat dx, jfloat dy, jint held, jlong expected_context)
{
    (void)env; (void)cls;
    return touch_gyro_submit(x,y,dx,dy,(uint32_t)held,(uint64_t)expected_context) ? JNI_TRUE : JNI_FALSE;
}
JNIEXPORT jboolean JNICALL Java_org_bioshock2_port_GameActivity_nativeTouchStick(JNIEnv *env, jclass cls,
    jfloat x, jfloat y, jlong context)
{
    (void)env; (void)cls;
    return touch_stick(x, y, (uint64_t)context) ? JNI_TRUE : JNI_FALSE;
}
JNIEXPORT void JNICALL Java_org_bioshock2_port_GameActivity_nativeRadialAim(JNIEnv *env, jclass cls,
    jint mode, jint commit)
{
    (void)env; (void)cls;
    void_input_radial_aim(mode, commit);
}
/* XINPUT_GAMEPAD of the physical gamepad: wButtons, triggers 0-255, sticks with up positive. */
JNIEXPORT jboolean JNICALL Java_org_bioshock2_port_GameActivity_nativeGamepad(JNIEnv *env, jclass cls,
    jboolean present, jboolean playstation, jint buttons, jint left_trigger, jint right_trigger, jint lx, jint ly, jint rx, jint ry)
{
    (void)env; (void)cls;
    return pad_set(present != JNI_FALSE, playstation != JNI_FALSE, (uint32_t)buttons, (uint32_t)left_trigger, (uint32_t)right_trigger,
                   lx, ly, rx, ry) ? JNI_TRUE : JNI_FALSE;
}
/* The game's latest rumble for controller 0: left (strong) motor in the high 16 bits, right in the low;
 * zero when the original manager stopped sending it (a menu, a load, UseController off). */
JNIEXPORT jint JNICALL Java_org_bioshock2_port_GameActivity_nativeRumble(JNIEnv *env, jclass cls)
{
    (void)env; (void)cls;
    pthread_mutex_lock(&input_lock);
    /* The phone vibrator reads the same motors as a pad. The game writes them
     * for controller 0 even when only the virtual touch pad is connected. */
    uint32_t motors = void_monotonic_ns() - pad_rumble_ns < UINT64_C(250000000) ? pad_rumble : 0;
    pthread_mutex_unlock(&input_lock);
    return (jint)motors;
}
JNIEXPORT jboolean JNICALL Java_org_bioshock2_port_GameActivity_nativeBs2Select
  (JNIEnv *env, jclass cls, jint category, jint slot, jlong context)
{
    (void)env; (void)cls;
    return bs2_touch_select(category, slot, (uint64_t)context) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL Java_org_bioshock2_port_GameActivity_nativeTouchReset(JNIEnv *env, jclass cls)
{
    (void)env; (void)cls; void_input_touch_reset();
}
#include "shader_progress.h"
JNIEXPORT jlong JNICALL Java_org_bioshock2_port_GameActivity_nativeShaderProgress(JNIEnv *env, jclass cls)
{
    (void)env; (void)cls;
    uint32_t done = 0, total = 0;
    int compiling = r10_shader_warm_progress ? r10_shader_warm_progress(&done, &total) : 0;
    int menu = void_touch_shader_menu ? void_touch_shader_menu() : 0;
    return (jlong)bioshock_shader_progress_pack(done, total, compiling, menu);
}
JNIEXPORT jlong JNICALL Java_org_bioshock2_port_GameActivity_nativeTouchContext(JNIEnv *env, jclass cls)
{
    (void)env; (void)cls;
    return (jlong)__atomic_load_n(&touch_cursor_context, __ATOMIC_ACQUIRE);
}
JNIEXPORT jint JNICALL Java_org_bioshock2_port_GameActivity_nativeTouchVehicle(JNIEnv *env, jclass cls)
{
    (void)env; (void)cls;
    return __atomic_load_n(&touch_vehicle, __ATOMIC_ACQUIRE);
}
JNIEXPORT jboolean JNICALL Java_org_bioshock2_port_GameActivity_nativeTouchWeapon(JNIEnv *env, jclass cls,
    jint phase, jint slot, jlong context)
{
    (void)env; (void)cls;
    return touch_weapon(phase, slot, (uint64_t)context) ? JNI_TRUE : JNI_FALSE;
}
/* Weapon bar slots in the low word, vehicle flags in the high word. */
JNIEXPORT jlong JNICALL Java_org_bioshock2_port_GameActivity_nativeTouchDetails(JNIEnv *env, jclass cls)
{
    (void)env; (void)cls;
    uint32_t flags = __atomic_load_n(&touch_vehicle_flags, __ATOMIC_ACQUIRE);
    if (void_input_pad_firing()) flags |= 1u << 15;
    extern int void_bs2_loading_screen_up(void) __attribute__((weak));
    if (void_bs2_loading_screen_up && void_bs2_loading_screen_up()) flags |= 1u << 17;
    /* Before the first picture the hidden cursor reads like play: the buttons lay over the start screen for a moment. */
    if (!__atomic_load_n(&input_frame, __ATOMIC_ACQUIRE)) flags |= 1u << 17;
    return (jlong)(((uint64_t)flags << 32) |
                   __atomic_load_n(&touch_weapon_slots, __ATOMIC_ACQUIRE));
}
JNIEXPORT jstring JNICALL Java_org_bioshock2_port_GameActivity_nativeTouchLoadout(JNIEnv *env, jclass cls)
{
    (void)cls;
    extern void void_touch_loadout(char *out, size_t size);
    char text[640];
    void_touch_loadout(text, sizeof text);
    return (*env)->NewStringUTF(env, text);
}
JNIEXPORT jlong JNICALL Java_org_bioshock2_port_GameActivity_nativeTouchIosChoices(JNIEnv *env, jclass cls)
{
    (void)env; (void)cls;
    return (jlong)(((uint64_t)__atomic_load_n(&touch_ios_choices[1], __ATOMIC_ACQUIRE) << 32) |
                   __atomic_load_n(&touch_ios_choices[0], __ATOMIC_ACQUIRE));
}
JNIEXPORT jintArray JNICALL Java_org_bioshock2_port_GameActivity_nativeTouchInventory(JNIEnv *env, jclass cls,
    jlong context)
{
    (void)cls;
    jint words[TOUCH_INVENTORY_WORDS];
    pthread_mutex_lock(&input_lock);
    unsigned size = (uint64_t)context == touch_cursor_context && (uint64_t)context == touch_inventory.context ?
        touch_inventory.size : 0;
    if (size) memcpy(words, touch_inventory.words, size * sizeof *words);
    pthread_mutex_unlock(&input_lock);
    jintArray result = (*env)->NewIntArray(env, (jsize)size);
    if (result && size) (*env)->SetIntArrayRegion(env, result, 0, (jsize)size, words);
    return result;
}
JNIEXPORT jboolean JNICALL Java_org_bioshock2_port_GameActivity_nativeTouchInventorySelect(JNIEnv *env, jclass cls,
    jint phase, jint image, jint item_class, jlong context)
{
    (void)env; (void)cls;
    if ((phase != 11 && phase != 12) || !item_class || image < 1 || image > (phase == 11 ? 8 : 22))
        return JNI_FALSE;
    pthread_mutex_lock(&input_lock);
    int valid = (uint64_t)context == touch_cursor_context && (context & 3u) == 2u && touch_game_active &&
        (uint64_t)context == touch_inventory.context && touch_inventory.size;
    if (valid) {
        weapon_pending = ((uint32_t)phase << 8) | (uint32_t)image;
        weapon_item_class = (uint32_t)item_class;
        weapon_item_context = (uint64_t)context;
        ++weapon_item_serial;
        weapon_previewing = 0;
    }
    pthread_mutex_unlock(&input_lock);
    return valid ? JNI_TRUE : JNI_FALSE;
}
JNIEXPORT jboolean JNICALL Java_org_bioshock2_port_GameActivity_nativeUiBegin(JNIEnv *env,jclass cls,jlong context)
{ (void)env;(void)cls;return ui_begin((uint64_t)context) ? JNI_TRUE : JNI_FALSE; }
JNIEXPORT jint JNICALL Java_org_bioshock2_port_GameActivity_nativeUiControl(JNIEnv *env,jclass cls,jlong context)
{ (void)env;(void)cls;return ui_control((uint64_t)context); }
JNIEXPORT jboolean JNICALL Java_org_bioshock2_port_GameActivity_nativeUiScroll(JNIEnv *env,jclass cls,jint steps,jlong context)
{ (void)env;(void)cls;return ui_scroll(steps,(uint64_t)context) ? JNI_TRUE : JNI_FALSE; }
JNIEXPORT jboolean JNICALL Java_org_bioshock2_port_GameActivity_nativeUiMenuStep(JNIEnv *env,jclass cls,jint key,jint count,jlong context)
{ (void)env;(void)cls;return ui_menu_step(key,count,(uint64_t)context) ? JNI_TRUE : JNI_FALSE; }
#endif
