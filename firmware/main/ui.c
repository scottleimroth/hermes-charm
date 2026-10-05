/* Hermes charm UI - LVGL 9, round 466x466, high contrast, large text, tap only.
 * Portable: no ESP-IDF includes (the desktop simulator compiles this file too). */
#include "ui.h"
#include "charm_settings.h"
#include "ui_port.h"
#include "lvgl.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

/* ---------- palette (high contrast on black AMOLED) ---------- */
#define C_BG       lv_color_hex(0x000000)
#define C_FG       lv_color_hex(0xFFFFFF)
#define C_DIM      lv_color_hex(0x9A9AA0)
#define C_ACCENT   lv_color_hex(0x00E5FF)
#define C_NEEDS    lv_color_hex(0xFF9F0A)
#define C_RED      lv_color_hex(0xFF3B30)
#define C_GREEN    lv_color_hex(0x30D158)
#define C_PANEL    lv_color_hex(0x1C1C1E)

#define F_SMALL  (&lv_font_montserrat_20)
#define F_BODY   (&lv_font_montserrat_24)
#define F_TITLE  (&lv_font_montserrat_28)
#define F_BIG    (&lv_font_montserrat_40)

#define HOLD_MS_APPROVE  800
#define HOLD_MS_RESET    2000
#define RESET_LONGPRESS_MS 5000

#define CX (UI_W / 2)
#define CY (UI_H / 2)

typedef enum { SCR_BOOT, SCR_SETUP, SCR_MSG, SCR_DIAL, SCR_THREAD, SCR_TRUST, SCR_RESET, SCR_ABOUT } scr_id_t;

static struct {
    scr_id_t cur;
    lv_obj_t *scr_boot, *scr_setup, *scr_msg, *scr_dial, *scr_thread, *scr_trust, *scr_reset, *scr_about;
    /* boot */
    lv_obj_t *boot_lbl;
    /* setup */
    lv_obj_t *setup_qr, *setup_lbl, *setup_title;
    /* msg */
    lv_obj_t *msg_title, *msg_body;
    /* dial */
    lv_obj_t *dot[CHARM_AGENT_COUNT], *dot_lbl[CHARM_AGENT_COUNT];
    lv_obj_t *dial_name, *dial_badge, *dial_badge_lbl, *dial_health, *dial_hint;
    int sel;
    agent_info_t agents[CHARM_AGENT_COUNT];
    /* thread */
    int thread_agent;
    lv_obj_t *th_name, *th_banner, *th_list, *th_actions, *th_quick, *th_yes, *th_no, *th_yes_lbl, *th_yes_bar;
    lv_obj_t *th_status, *th_talk, *th_talk_lbl, *th_x, *th_x_lbl;
    /* tap to talk: 0 idle, 1 recording, 2 sending (Pi transcribing) */
    int talk_st;
    int pend_agent;                     /* voice message just sent: shown until the thread refreshes */
    const char *pend_text;              /* NULL = no voice bubble; else points at pend_buf */
    char *pend_buf;                     /* copy of the transcript (lazy, CHARM_VOICE_TEXT_MAX + 1) */
    lv_timer_t *send_timer;             /* "Sending... Ns" counter */
    uint32_t send_t0;
    thread_t thread;
    bool approval_sent;
    bool approvals_allowed;
    /* trust / reset */
    lv_obj_t *trust_fp;
    /* about / updates */
    lv_obj_t *about_info, *about_install, *about_auto, *about_auto_lbl;
    bool auto_update;
    char update_ver[24];
    /* overlays */
    lv_obj_t *status_lbl, *toast, *toast_lbl, *flash, *shield;
    lv_timer_t *toast_timer, *flash_timer, *lp_timer;
    int toast_agent, flash_count;
    uint32_t lp_start;
    lv_point_t lp_point;
    bool lp_active;
    charm_status_t status;
} ui;

/* ---------- small helpers ---------- */
static lv_obj_t *mk_screen(void)
{
    lv_obj_t *s = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s, C_BG, 0);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(s, C_FG, 0);
    lv_obj_remove_flag(s, LV_OBJ_FLAG_SCROLLABLE);
    return s;
}

static lv_obj_t *mk_label(lv_obj_t *parent, const lv_font_t *f, lv_color_t c, const char *txt)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, c, 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(l, txt ? txt : "");
    return l;
}

static lv_obj_t *mk_btn(lv_obj_t *parent, const char *txt, lv_color_t bg, lv_color_t fg, int w, int h,
                        const lv_font_t *f)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_bg_color(b, bg, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(b, h / 2, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_bg_color(b, lv_color_mix(bg, C_FG, 160), LV_STATE_PRESSED);
    lv_obj_t *l = mk_label(b, f, fg, txt);
    lv_obj_center(l);
    return b;
}

static void load(lv_obj_t *scr, scr_id_t id)
{
    /* never record for a screen the operator has left: discard, nothing is sent */
    if (ui.cur == SCR_THREAD && id != SCR_THREAD && ui.talk_st == 1) {
        app_on_talk_cancel();
        ui_toast("Recording discarded");
    }
    ui.cur = id;
    if (lv_screen_active() != scr) lv_screen_load(scr);
}

/* ---------- hold-to-confirm button ---------- */
typedef void (*hold_cb_t)(void *user);
typedef struct {
    lv_obj_t *btn, *bar;
    uint32_t ms, t0;
    lv_timer_t *tmr;
    hold_cb_t cb;
    void *user;
    bool done;
} hold_t;

static void hold_tick(lv_timer_t *t)
{
    hold_t *h = lv_timer_get_user_data(t);
    uint32_t el = lv_tick_elaps(h->t0);
    int v = (int)(el * 100 / h->ms);
    if (v > 100) v = 100;
    lv_bar_set_value(h->bar, v, LV_ANIM_OFF);
    if (el >= h->ms && !h->done) {
        h->done = true;
        lv_timer_delete(h->tmr);
        h->tmr = NULL;
        if (h->cb) h->cb(h->user);
    }
}

static void hold_event(lv_event_t *e)
{
    hold_t *h = lv_event_get_user_data(e);
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        if (lv_obj_has_state(h->btn, LV_STATE_DISABLED)) return;
        h->done = false;
        h->t0 = lv_tick_get();
        if (!h->tmr) h->tmr = lv_timer_create(hold_tick, 20, h);
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        if (h->tmr) {
            lv_timer_delete(h->tmr);
            h->tmr = NULL;
            if (!h->done) ui_toast("Keep holding to confirm");
        }
        if (!h->done) lv_bar_set_value(h->bar, 0, LV_ANIM_OFF);
    }
}

static hold_t *hold_attach(lv_obj_t *btn, uint32_t ms, hold_cb_t cb, void *user)
{
    static hold_t pool[8];
    static int used;
    hold_t *h = &pool[used++ % 8];
    memset(h, 0, sizeof(*h));
    h->btn = btn; h->ms = ms; h->cb = cb; h->user = user;
    h->bar = lv_bar_create(btn);
    lv_obj_set_size(h->bar, lv_pct(80), 8);
    lv_obj_align(h->bar, LV_ALIGN_BOTTOM_MID, 0, -6);
    lv_bar_set_range(h->bar, 0, 100);
    lv_obj_set_style_bg_color(h->bar, lv_color_hex(0x000000), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(h->bar, LV_OPA_40, LV_PART_MAIN);
    lv_obj_set_style_bg_color(h->bar, C_FG, LV_PART_INDICATOR);
    lv_obj_remove_flag(h->bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(btn, hold_event, LV_EVENT_ALL, h);
    return h;
}

static void hold_reset(hold_t *h)
{
    if (!h) return;
    if (h->tmr) { lv_timer_delete(h->tmr); h->tmr = NULL; }
    h->done = false;
    lv_bar_set_value(h->bar, 0, LV_ANIM_OFF);
}

/* ---------- overlays: status, toast, flash, sleep shield ---------- */
static void toast_hide(lv_timer_t *t)
{
    (void)t;
    lv_obj_add_flag(ui.toast, LV_OBJ_FLAG_HIDDEN);
    ui.toast_timer = NULL;
}

static void toast_clicked(lv_event_t *e)
{
    (void)e;
    lv_obj_add_flag(ui.toast, LV_OBJ_FLAG_HIDDEN);
    if (ui.toast_agent >= 0) {
        int a = ui.toast_agent;
        ui.toast_agent = -1;
        ui_show_thread(a);
        app_on_open_thread(a);
    }
}

static void toast_show(const char *msg, int agent_idx, uint32_t ms)
{
    lv_label_set_text(ui.toast_lbl, msg);
    ui.toast_agent = agent_idx;
    lv_obj_remove_flag(ui.toast, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(ui.toast);
    if (ui.toast_timer) lv_timer_delete(ui.toast_timer);
    ui.toast_timer = lv_timer_create(toast_hide, ms, NULL);
    lv_timer_set_repeat_count(ui.toast_timer, 1);
}

void ui_toast(const char *msg) { toast_show(msg, -1, 3000); }

static void flash_tick(lv_timer_t *t)
{
    ui.flash_count--;
    if (ui.flash_count <= 0) {
        lv_obj_add_flag(ui.flash, LV_OBJ_FLAG_HIDDEN);
        lv_timer_delete(t);
        ui.flash_timer = NULL;
        return;
    }
    if (ui.flash_count % 2) lv_obj_add_flag(ui.flash, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(ui.flash, LV_OBJ_FLAG_HIDDEN);
}

static void shield_clicked(lv_event_t *e)
{
    (void)e;
    ui_set_sleep_shield(false);
    app_on_wake();
}

void ui_set_sleep_shield(bool on)
{
    if (on) {
        lv_obj_remove_flag(ui.shield, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(ui.shield);
    } else {
        lv_obj_add_flag(ui.shield, LV_OBJ_FLAG_HIDDEN);
    }
}

static const char *link_text(const charm_status_t *s, lv_color_t *col)
{
    switch (s->link) {
    case LINK_BRIDGE_OK:    *col = s->insecure_http ? C_NEEDS : C_GREEN; return s->insecure_http ? "HTTP!" : "Online";
    case LINK_WIFI_ONLY:    *col = C_NEEDS; return "Wi-Fi";
    case LINK_BRIDGE_DOWN:  *col = C_RED; return "Bridge down";
    case LINK_AUTH_FAIL:    *col = C_RED; return "Key refused";
    case LINK_PIN_MISMATCH: *col = C_RED; return "CERT CHANGED";
    case LINK_NO_WIFI:      *col = C_RED; return "No Wi-Fi";
    case LINK_NO_KEY:       *col = C_NEEDS; return "No key";
    default:                *col = C_DIM; return "...";
    }
}

void ui_update_status(const charm_status_t *st)
{
    ui.status = *st;
    lv_color_t col;
    const char *lt = link_text(st, &col);
    char buf[64];
    if (st->battery_pct >= 0)
        snprintf(buf, sizeof buf, LV_SYMBOL_WIFI " %s  %s%d%%%s", lt, st->charging ? LV_SYMBOL_CHARGE : "",
                 st->battery_pct, ui.update_ver[0] ? "  " LV_SYMBOL_DOWNLOAD : "");
    else
        snprintf(buf, sizeof buf, LV_SYMBOL_WIFI " %s%s", lt, ui.update_ver[0] ? "  " LV_SYMBOL_DOWNLOAD : "");
    lv_label_set_text(ui.status_lbl, buf);
    lv_obj_set_style_text_color(ui.status_lbl, col, 0);
    bool show = ui.cur == SCR_DIAL || ui.cur == SCR_THREAD;
    if (show) lv_obj_remove_flag(ui.status_lbl, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(ui.status_lbl, LV_OBJ_FLAG_HIDDEN);
    /* the status line opens "About" - only from the dial (in a thread the top belongs to the thread) */
    if (ui.cur == SCR_DIAL) lv_obj_add_flag(ui.status_lbl, LV_OBJ_FLAG_CLICKABLE);
    else lv_obj_remove_flag(ui.status_lbl, LV_OBJ_FLAG_CLICKABLE);
}

/* ---------- long press anywhere (~5 s) -> reset setup confirm ---------- */
static void lp_tick(lv_timer_t *t)
{
    (void)t;
    lv_indev_t *in = lv_indev_get_next(NULL);
    if (!in) return;
    bool pressed = lv_indev_get_state(in) == LV_INDEV_STATE_PRESSED;
    if (!pressed || !lv_obj_has_flag(ui.shield, LV_OBJ_FLAG_HIDDEN)) { ui.lp_active = false; return; }
    lv_point_t p;
    lv_indev_get_point(in, &p);
    lv_obj_t *act = lv_indev_get_active_obj();
    bool on_button = act && lv_obj_check_type(act, &lv_button_class);
    if (!ui.lp_active) {
        ui.lp_active = true;
        ui.lp_start = lv_tick_get();
        ui.lp_point = p;
        return;
    }
    int dx = p.x - ui.lp_point.x, dy = p.y - ui.lp_point.y;
    if (dx * dx + dy * dy > 40 * 40 || on_button) { ui.lp_start = lv_tick_get(); ui.lp_point = p; return; }
    if (lv_tick_elaps(ui.lp_start) >= RESET_LONGPRESS_MS && ui.cur != SCR_RESET) {
        ui.lp_active = false;
        ui_show_reset_confirm();
    }
}

/* ---------- boot / setup / message screens ---------- */
static void build_boot(void)
{
    ui.scr_boot = mk_screen();
    lv_obj_t *t = mk_label(ui.scr_boot, F_BIG, C_ACCENT, "Hermes\ncharm");
    lv_obj_align(t, LV_ALIGN_CENTER, 0, -40);
    ui.boot_lbl = mk_label(ui.scr_boot, F_BODY, C_DIM, "Starting...");
    lv_obj_set_width(ui.boot_lbl, 340);
    lv_label_set_long_mode(ui.boot_lbl, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_align(ui.boot_lbl, LV_ALIGN_CENTER, 0, 70);
}

void ui_show_boot(const char *msg)
{
    lv_label_set_text(ui.boot_lbl, msg ? msg : "");
    load(ui.scr_boot, SCR_BOOT);
    ui_update_status(&ui.status);
}

static void build_setup(void)
{
    ui.scr_setup = mk_screen();
    ui.setup_title = mk_label(ui.scr_setup, F_TITLE, C_ACCENT, "Set up charm");
    lv_obj_align(ui.setup_title, LV_ALIGN_TOP_MID, 0, 44);
#if LV_USE_QRCODE
    ui.setup_qr = lv_qrcode_create(ui.scr_setup);
    lv_qrcode_set_size(ui.setup_qr, 124);
    lv_qrcode_set_dark_color(ui.setup_qr, lv_color_hex(0x000000));
    lv_qrcode_set_light_color(ui.setup_qr, lv_color_hex(0xFFFFFF));
    lv_obj_set_style_border_color(ui.setup_qr, C_FG, 0);
    lv_obj_set_style_border_width(ui.setup_qr, 6, 0);
    lv_obj_align(ui.setup_qr, LV_ALIGN_TOP_MID, 0, 86);
#endif
    /* short, centred lines in a 280 px column so every line stays well inside the round glass
     * (widest line ~215 px; >= 85 px clear of the edge at the lowest line) */
    ui.setup_lbl = mk_label(ui.scr_setup, F_SMALL, C_FG, "");
    lv_obj_set_width(ui.setup_lbl, 280);
    lv_obj_set_style_text_align(ui.setup_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_line_space(ui.setup_lbl, 2, 0);
    lv_label_set_long_mode(ui.setup_lbl, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_align(ui.setup_lbl, LV_ALIGN_TOP_MID, 0, 228);
}

void ui_set_setup_title(const char *title)
{
    lv_label_set_text(ui.setup_title, title);
}

void ui_show_setup(const char *ap_ssid, const char *ap_pass, const char *portal_url)
{
    char buf[256];
    snprintf(buf, sizeof buf,
             "Scan, or join Wi-Fi\n#00E5FF %s#\nPassword #00E5FF %s#\nThen open #00E5FF %s#\n#8E8E93 Hold 5 s = start over#",
             ap_ssid, ap_pass, portal_url);
    lv_label_set_recolor(ui.setup_lbl, true);
    lv_label_set_text(ui.setup_lbl, buf);
#if LV_USE_QRCODE
    char qr[160];
    snprintf(qr, sizeof qr, "WIFI:T:WPA;S:%s;P:%s;;", ap_ssid, ap_pass);
    lv_qrcode_update(ui.setup_qr, qr, strlen(qr));
#endif
    load(ui.scr_setup, SCR_SETUP);
    ui_update_status(&ui.status);
}

static void build_msg(void)
{
    ui.scr_msg = mk_screen();
    ui.msg_title = mk_label(ui.scr_msg, F_TITLE, C_ACCENT, "");
    lv_obj_set_width(ui.msg_title, 320);
    lv_obj_align(ui.msg_title, LV_ALIGN_TOP_MID, 0, 90);
    ui.msg_body = mk_label(ui.scr_msg, F_BODY, C_FG, "");
    lv_obj_set_width(ui.msg_body, 320);
    lv_label_set_long_mode(ui.msg_body, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_align(ui.msg_body, LV_ALIGN_TOP_MID, 0, 150);
}

void ui_show_message(const char *title, const char *body)
{
    lv_label_set_text(ui.msg_title, title ? title : "");
    lv_label_set_text(ui.msg_body, body ? body : "");
    load(ui.scr_msg, SCR_MSG);
    ui_update_status(&ui.status);
}

/* ---------- dial ---------- */
#define DIAL_STEP (360.0 / CHARM_AGENT_COUNT)
/* pill i sits at -90 + step*(i+0.5) degrees: symmetric, one pill at the bottom, gap at the top */
static double dial_angle_deg(int i) { return -90.0 + DIAL_STEP * (i + 0.5); }

static void dial_refresh(void)
{
    for (int i = 0; i < CHARM_AGENT_COUNT; i++) {
        agent_info_t *a = &ui.agents[i];
        bool sel = i == ui.sel;
        lv_obj_t *d = ui.dot[i];
        /* compact name pills, sized to the label, 7 evenly spaced with the gap at the top (status bar) */
        lv_point_t ts;
        lv_text_get_size(&ts, a->ring, F_SMALL, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        int w = ts.x + (sel ? 34 : 26), h = sel ? 46 : 38;
        if (w < (sel ? 76 : 68)) w = sel ? 76 : 68;
        lv_obj_set_size(d, w, h);
        double ang = dial_angle_deg(i) * M_PI / 180.0;
        int r = 172;
        lv_obj_set_pos(d, CX + (int)(r * cos(ang)) - w / 2, CY + (int)(r * sin(ang)) - h / 2);
        lv_color_t bg = a->needs_you ? C_NEEDS : (sel ? C_FG : C_PANEL);
        lv_obj_set_style_bg_color(d, bg, 0);
        lv_obj_set_style_border_width(d, sel ? 4 : (a->unread ? 4 : 2), 0);
        lv_obj_set_style_border_color(d, sel ? C_ACCENT : (a->unread ? C_RED : C_DIM), 0);
        lv_color_t fg = (a->needs_you || sel) ? lv_color_hex(0x000000) :
                        (a->health == HEALTH_READY ? C_FG : C_DIM);
        lv_obj_set_style_text_color(ui.dot_lbl[i], fg, 0);
        lv_label_set_text(ui.dot_lbl[i], a->ring);
    }
    agent_info_t *a = &ui.agents[ui.sel];
    lv_label_set_text(ui.dial_name, a->name);
    lv_obj_set_style_text_color(ui.dial_name, a->break_glass ? C_RED : C_FG, 0);
    char buf[48];
    if (a->needs_you) {
        lv_label_set_text(ui.dial_badge_lbl, "NEEDS YOU");
        lv_obj_set_style_bg_color(ui.dial_badge, C_NEEDS, 0);
        lv_obj_set_style_text_color(ui.dial_badge_lbl, lv_color_hex(0x000000), 0);
    } else if (a->unread > 0) {
        snprintf(buf, sizeof buf, "%d new", a->unread);
        lv_label_set_text(ui.dial_badge_lbl, buf);
        lv_obj_set_style_bg_color(ui.dial_badge, C_RED, 0);
        lv_obj_set_style_text_color(ui.dial_badge_lbl, C_FG, 0);
    } else {
        lv_label_set_text(ui.dial_badge_lbl, "No new");
        lv_obj_set_style_bg_color(ui.dial_badge, C_PANEL, 0);
        lv_obj_set_style_text_color(ui.dial_badge_lbl, C_DIM, 0);
    }
    const char *h = a->busy ? "Thinking..." :
                    a->health == HEALTH_READY ? "Ready" :
                    a->health == HEALTH_FAILED ? "Offline" :
                    a->health == HEALTH_UNCONFIGURED ? "Not set up yet" : "";
    lv_label_set_text(ui.dial_health, a->break_glass ? (a->health == HEALTH_READY ? "Break-glass agent" : h) : h);
    lv_obj_set_style_text_color(ui.dial_health, a->break_glass ? C_RED : C_DIM, 0);
}

void ui_dial_select(int idx)
{
    if (idx < 0) idx = CHARM_AGENT_COUNT - 1;
    if (idx >= CHARM_AGENT_COUNT) idx = 0;
    ui.sel = idx;
    dial_refresh();
}

static void dial_open(void)
{
    ui_show_thread(ui.sel);
    app_on_open_thread(ui.sel);
}

static void dial_event(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *in = lv_indev_active();
    static bool rim_drag;
    if (code == LV_EVENT_PRESSED && in) {
        lv_point_t p;
        lv_indev_get_point(in, &p);
        int dx = p.x - CX, dy = p.y - CY;
        rim_drag = dx * dx + dy * dy > 140 * 140;   /* started on the rim = rotate, not swipe */
    } else if (code == LV_EVENT_GESTURE && in) {
        if (rim_drag) return;
        lv_dir_t d = lv_indev_get_gesture_dir(in);
        if (d == LV_DIR_LEFT || d == LV_DIR_TOP) ui_dial_select(ui.sel + 1);
        else if (d == LV_DIR_RIGHT || d == LV_DIR_BOTTOM) ui_dial_select(ui.sel - 1);
        lv_indev_wait_release(in);
    } else if (code == LV_EVENT_PRESSING && in) {
        /* "rotate": drag a finger around the rim to spin the selection */
        lv_point_t p;
        lv_indev_get_point(in, &p);
        int dx = p.x - CX, dy = p.y - CY;
        if (dx * dx + dy * dy > 140 * 140) {
            double deg = atan2(dy, dx) * 180.0 / M_PI + 90.0;   /* 0 = top, clockwise */
            while (deg < 0) deg += 360.0;
            int idx = ((int)(deg / DIAL_STEP)) % CHARM_AGENT_COUNT;
            if (idx != ui.sel) ui_dial_select(idx);
        }
    } else if (code == LV_EVENT_SHORT_CLICKED && in) {
        lv_point_t p;
        lv_indev_get_point(in, &p);
        int dx = p.x - CX, dy = p.y - CY;
        if (dx * dx + dy * dy < 140 * 140) dial_open();   /* tap the middle = open */
    }
}

static void build_dial(void)
{
    ui.scr_dial = mk_screen();
    lv_obj_add_flag(ui.scr_dial, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(ui.scr_dial, dial_event, LV_EVENT_ALL, NULL);
    for (int i = 0; i < CHARM_AGENT_COUNT; i++) {
        lv_obj_t *d = lv_obj_create(ui.scr_dial);
        lv_obj_set_style_radius(d, 24, 0);
        lv_obj_set_style_pad_all(d, 0, 0);
        lv_obj_remove_flag(d, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(d, LV_OBJ_FLAG_CLICKABLE);   /* touches go to the screen (rim rotate) */
        ui.dot[i] = d;
        ui.dot_lbl[i] = mk_label(d, F_SMALL, C_FG, "");
        lv_obj_center(ui.dot_lbl[i]);
    }
    ui.dial_name = mk_label(ui.scr_dial, F_BIG, C_FG, "");
    lv_obj_set_width(ui.dial_name, 206);   /* fits between the ring pills; long names wrap upward */
    lv_label_set_long_mode(ui.dial_name, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_align(ui.dial_name, LV_ALIGN_BOTTOM_MID, 0, -(UI_H / 2) + 2);
    ui.dial_badge = lv_obj_create(ui.scr_dial);
    lv_obj_set_size(ui.dial_badge, 184, 46);
    lv_obj_set_style_radius(ui.dial_badge, 23, 0);
    lv_obj_set_style_border_width(ui.dial_badge, 0, 0);
    lv_obj_remove_flag(ui.dial_badge, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(ui.dial_badge, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(ui.dial_badge, LV_ALIGN_CENTER, 0, 28);
    ui.dial_badge_lbl = mk_label(ui.dial_badge, F_BODY, C_FG, "");
    lv_obj_center(ui.dial_badge_lbl);
    ui.dial_health = mk_label(ui.scr_dial, F_SMALL, C_DIM, "");
    lv_obj_align(ui.dial_health, LV_ALIGN_CENTER, 0, 74);
    ui.dial_hint = mk_label(ui.scr_dial, F_SMALL, C_ACCENT, "Tap to open");
    lv_obj_align(ui.dial_hint, LV_ALIGN_CENTER, 0, 104);
    for (int i = 0; i < CHARM_AGENT_COUNT; i++) {
        agent_info_t *a = &ui.agents[i];
        memset(a, 0, sizeof *a);
        snprintf(a->id, sizeof a->id, "%s", CHARM_DIAL[i].id);
        snprintf(a->name, sizeof a->name, "%s", CHARM_DIAL[i].name);
        snprintf(a->ring, sizeof a->ring, "%s", CHARM_DIAL[i].ring);
        a->break_glass = false;
    }
    dial_refresh();
}

void ui_show_dial(void)
{
    ui.thread_agent = -1;
    dial_refresh();
    load(ui.scr_dial, SCR_DIAL);
    ui_update_status(&ui.status);
}

void ui_update_agents(const agent_info_t *agents, int n)
{
    for (int i = 0; i < n && i < CHARM_AGENT_COUNT; i++) ui.agents[i] = agents[i];
    dial_refresh();
    if (ui.cur == SCR_THREAD && ui.thread_agent >= 0) {
        lv_obj_set_style_text_color(ui.th_name, ui.agents[ui.thread_agent].break_glass ? C_RED : C_ACCENT, 0);
    }
}

/* ---------- thread ---------- */
static hold_t *s_yes_hold, *s_new_hold;

static void thread_back(lv_event_t *e)
{
    (void)e;
    app_on_close_thread();
    ui_show_dial();
}

static void thread_gesture(lv_event_t *e)
{
    lv_indev_t *in = lv_indev_active();
    if (in && lv_indev_get_gesture_dir(in) == LV_DIR_RIGHT) {
        lv_indev_wait_release(in);
        thread_back(e);
    }
}

static void approval_send(bool yes, bool hold)
{
    if (ui.approval_sent || !ui.thread.has_approval) return;
    if (!ui.approvals_allowed) { ui_toast("Approvals need HTTPS"); return; }
    ui.approval_sent = true;
    app_on_approval(ui.thread.approval_id, yes, hold);
    lv_obj_add_state(ui.th_yes, LV_STATE_DISABLED);
    lv_obj_add_state(ui.th_no, LV_STATE_DISABLED);
    lv_label_set_text(ui.th_status, yes ? "Sending YES..." : "Sending NO...");
}

static void yes_clicked(lv_event_t *e)
{
    (void)e;
    if (ui.thread.approval_high) return;   /* high risk handled by hold */
    approval_send(true, false);
}

static void yes_held(void *u)
{
    (void)u;
    if (ui.thread.approval_high) approval_send(true, true);
}

static void no_clicked(lv_event_t *e)
{
    (void)e;
    approval_send(false, false);
}

static const char *QUICK[] = {"OK", "Yes", "No", "Thanks", "Later", "Why?", "Stop", "Done"};
#define N_QUICK ((int)(sizeof QUICK / sizeof QUICK[0]))

static void thread_render(void);

/* ---------- tap to talk (like a phone's mic button) ----------
 * idle: tap = start recording. recording: tap = stop + send (X = discard). sending: wait.
 * When the transcript arrives it is sent at once and shown as "You: ..." (no confirmation, no countdown). */
static void talk_layout(bool narrow)
{
    lv_obj_set_width(ui.th_talk, narrow ? 196 : 270);
    lv_obj_align(ui.th_talk, LV_ALIGN_TOP_MID, narrow ? -40 : 0, 0);
    if (narrow) lv_obj_remove_flag(ui.th_x, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(ui.th_x, LV_OBJ_FLAG_HIDDEN);
}

static void send_tick(lv_timer_t *t)
{
    (void)t;
    if (ui.talk_st != 2) return;
    lv_label_set_text_fmt(ui.th_talk_lbl, LV_SYMBOL_UPLOAD " Sending... %us", (unsigned)(lv_tick_elaps(ui.send_t0) / 1000));
}

static void talk_clicked(lv_event_t *e)
{
    (void)e;
    int agent = ui.thread_agent;
    if (agent < 0) return;
    if (ui.talk_st == 0) {
        ui_talk_state(1, 0, 0);
        app_on_talk_start(agent);
    } else if (ui.talk_st == 1) {
        ui_talk_state(2, 0, 0);
        app_on_talk_stop();               /* stop + transcribe + send */
    }
}

static void x_clicked(lv_event_t *e)
{
    (void)e;
    if (ui.talk_st == 1) { app_on_talk_cancel(); ui_talk_state(0, 0, 0); }
}

void ui_talk_state(int state, int secs, int level)
{
    if (!ui.th_talk) return;
    char buf[48];
    lv_color_t bg = C_ACCENT, fg = lv_color_hex(0x000000);
    if (state == 1) {
        snprintf(buf, sizeof buf, LV_SYMBOL_STOP " %d:%02d  " LV_SYMBOL_RIGHT " Send", secs / 60, secs % 60);
        bg = lv_color_mix(C_RED, lv_color_hex(0x7A0000), (lv_opa_t)(128 + level));   /* brighter = louder */
        fg = C_FG;
        lv_label_set_text(ui.th_x_lbl, LV_SYMBOL_CLOSE);
    } else if (state == 2) {
        snprintf(buf, sizeof buf, LV_SYMBOL_UPLOAD " Sending...");
        bg = C_NEEDS; fg = lv_color_hex(0x000000);    /* amber: clearly busy, not tappable */
        if (ui.talk_st != 2) ui.send_t0 = lv_tick_get();
        if (!ui.send_timer) ui.send_timer = lv_timer_create(send_tick, 500, NULL);
    } else {
        snprintf(buf, sizeof buf, LV_SYMBOL_AUDIO " Tap to talk");
    }
    if (state != 2 && ui.send_timer) { lv_timer_delete(ui.send_timer); ui.send_timer = NULL; }
    ui.talk_st = state;
    talk_layout(state == 1);
    if (ui.cur == SCR_THREAD && !ui.thread.has_approval)
        lv_label_set_text(ui.th_status, state == 1 ? "Recording - tap again to send" :
                                        state == 2 ? "Turning speech into text..." : "");
    lv_obj_set_style_bg_color(ui.th_talk, bg, 0);
    lv_label_set_text(ui.th_talk_lbl, buf);
    lv_obj_set_style_text_color(ui.th_talk_lbl, fg, 0);
}

/* net task, transcript ready and being sent now: show it as the operator's message until the thread refreshes */
void ui_voice_sent(int agent_idx, const char *text)
{
    if (!ui.pend_buf) ui.pend_buf = lv_malloc(CHARM_VOICE_TEXT_MAX + 1);
    if (!ui.pend_buf) return;
    snprintf(ui.pend_buf, CHARM_VOICE_TEXT_MAX + 1, "%s", text);
    ui.pend_agent = agent_idx;
    ui.pend_text = ui.pend_buf;
    if (ui.cur == SCR_THREAD && ui.thread_agent == agent_idx) {
        thread_render();
        lv_label_set_text(ui.th_status, "Sent. Waiting for reply...");
    }
}

/* hold "New chat" (like /new): fresh conversation with this agent */
static void new_chat_held(void *u)
{
    (void)u;
    if (ui.thread_agent < 0) return;
    app_on_new_chat(ui.thread_agent);
    lv_label_set_text(ui.th_status, "Starting a new chat...");
}

static void quick_clicked(lv_event_t *e)
{
    int k = (int)(intptr_t)lv_event_get_user_data(e);
    if (ui.thread_agent < 0) return;
    app_on_send_reply(ui.thread_agent, QUICK[k]);
    lv_label_set_text(ui.th_status, "Sent. Waiting for reply...");
}

static void build_thread(void)
{
    ui.scr_thread = mk_screen();
    lv_obj_add_event_cb(ui.scr_thread, thread_gesture, LV_EVENT_GESTURE, NULL);

    ui.th_name = mk_label(ui.scr_thread, F_TITLE, C_ACCENT, "");
    lv_obj_align(ui.th_name, LV_ALIGN_TOP_MID, 0, 46);

    ui.th_banner = lv_obj_create(ui.scr_thread);
    lv_obj_set_size(ui.th_banner, 330, 34);
    lv_obj_set_style_bg_color(ui.th_banner, C_RED, 0);
    lv_obj_set_style_radius(ui.th_banner, 8, 0);
    lv_obj_set_style_border_width(ui.th_banner, 0, 0);
    lv_obj_set_style_pad_all(ui.th_banner, 0, 0);
    lv_obj_remove_flag(ui.th_banner, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_align(ui.th_banner, LV_ALIGN_TOP_MID, 0, 84);
    lv_obj_t *bl = mk_label(ui.th_banner, F_SMALL, C_FG, LV_SYMBOL_WARNING " BREAK-GLASS AGENT");
    lv_obj_center(bl);

    ui.th_list = lv_obj_create(ui.scr_thread);
    lv_obj_set_size(ui.th_list, 356, 186);
    lv_obj_align(ui.th_list, LV_ALIGN_TOP_MID, 0, 122);
    lv_obj_set_style_bg_opa(ui.th_list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(ui.th_list, 0, 0);
    lv_obj_set_style_pad_all(ui.th_list, 4, 0);
    lv_obj_set_style_pad_row(ui.th_list, 10, 0);
    lv_obj_set_flex_flow(ui.th_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(ui.th_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(ui.th_list, LV_SCROLLBAR_MODE_ACTIVE);
    lv_obj_remove_flag(ui.th_list, LV_OBJ_FLAG_GESTURE_BUBBLE);

    ui.th_status = mk_label(ui.scr_thread, F_SMALL, C_DIM, "");
    lv_obj_set_width(ui.th_status, 320);
    lv_obj_align(ui.th_status, LV_ALIGN_TOP_MID, 0, 262);

    /* approval actions */
    ui.th_actions = lv_obj_create(ui.scr_thread);
    lv_obj_set_size(ui.th_actions, 360, 80);
    lv_obj_align(ui.th_actions, LV_ALIGN_TOP_MID, 0, 310);
    lv_obj_set_style_bg_opa(ui.th_actions, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(ui.th_actions, 0, 0);
    lv_obj_set_style_pad_all(ui.th_actions, 0, 0);
    lv_obj_remove_flag(ui.th_actions, LV_OBJ_FLAG_SCROLLABLE);
    ui.th_no = mk_btn(ui.th_actions, "No", C_RED, C_FG, 144, 72, F_TITLE);
    lv_obj_align(ui.th_no, LV_ALIGN_LEFT_MID, 22, 0);
    lv_obj_add_event_cb(ui.th_no, no_clicked, LV_EVENT_CLICKED, NULL);
    ui.th_yes = mk_btn(ui.th_actions, "Yes", C_GREEN, lv_color_hex(0x000000), 144, 72, F_TITLE);
    lv_obj_align(ui.th_yes, LV_ALIGN_RIGHT_MID, -22, 0);
    ui.th_yes_lbl = lv_obj_get_child(ui.th_yes, 0);
    lv_obj_add_event_cb(ui.th_yes, yes_clicked, LV_EVENT_CLICKED, NULL);
    s_yes_hold = hold_attach(ui.th_yes, HOLD_MS_APPROVE, yes_held, NULL);
    ui.th_yes_bar = s_yes_hold->bar;
    lv_obj_set_style_bg_color(ui.th_no, lv_color_hex(0x3A3A3C), LV_STATE_DISABLED);
    lv_obj_set_style_bg_color(ui.th_yes, lv_color_hex(0x3A3A3C), LV_STATE_DISABLED);

    /* talk + quick replies (only when no approval is pending: voice never answers approvals) */
    ui.th_quick = lv_obj_create(ui.scr_thread);
    lv_obj_set_size(ui.th_quick, 330, 116);
    lv_obj_align(ui.th_quick, LV_ALIGN_TOP_MID, 0, 288);
    lv_obj_set_style_bg_opa(ui.th_quick, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(ui.th_quick, 0, 0);
    lv_obj_set_style_pad_all(ui.th_quick, 0, 0);
    lv_obj_remove_flag(ui.th_quick, LV_OBJ_FLAG_SCROLLABLE);
    ui.th_talk = mk_btn(ui.th_quick, LV_SYMBOL_AUDIO " Tap to talk", C_ACCENT, lv_color_hex(0x000000), 270, 58, F_BODY);
    ui.th_talk_lbl = lv_obj_get_child(ui.th_talk, 0);
    lv_obj_add_event_cb(ui.th_talk, talk_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_remove_flag(ui.th_talk, LV_OBJ_FLAG_GESTURE_BUBBLE);
    ui.th_x = mk_btn(ui.th_quick, LV_SYMBOL_CLOSE, C_PANEL, C_FG, 66, 58, F_BODY);
    ui.th_x_lbl = lv_obj_get_child(ui.th_x, 0);
    lv_obj_set_style_border_color(ui.th_x, C_DIM, 0);
    lv_obj_set_style_border_width(ui.th_x, 2, 0);
    lv_obj_add_event_cb(ui.th_x, x_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_remove_flag(ui.th_x, LV_OBJ_FLAG_GESTURE_BUBBLE);
    talk_layout(false);
    lv_obj_t *strip = lv_obj_create(ui.th_quick);
    lv_obj_set_size(strip, 330, 50);
    lv_obj_align(strip, LV_ALIGN_TOP_MID, 0, 66);
    lv_obj_set_style_bg_opa(strip, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(strip, 0, 0);
    lv_obj_set_style_pad_hor(strip, 6, 0);
    lv_obj_set_style_pad_ver(strip, 2, 0);
    lv_obj_set_style_pad_column(strip, 8, 0);
    lv_obj_set_flex_flow(strip, LV_FLEX_FLOW_ROW);
    lv_obj_set_scroll_dir(strip, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(strip, LV_SCROLLBAR_MODE_OFF);
    lv_obj_remove_flag(strip, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_t *nc = mk_btn(strip, LV_SYMBOL_REFRESH " New chat", C_PANEL, C_NEEDS, LV_SIZE_CONTENT, 44, F_BODY);
    lv_obj_set_style_pad_hor(nc, 16, 0);
    lv_obj_set_style_border_color(nc, C_NEEDS, 0);
    lv_obj_set_style_border_width(nc, 2, 0);
    s_new_hold = hold_attach(nc, HOLD_MS_APPROVE, new_chat_held, NULL);
    for (int k = 0; k < N_QUICK; k++) {
        lv_obj_t *b = mk_btn(strip, QUICK[k], C_PANEL, C_FG, LV_SIZE_CONTENT, 44, F_BODY);
        lv_obj_set_style_pad_hor(b, 16, 0);
        lv_obj_set_style_border_color(b, C_DIM, 0);
        lv_obj_set_style_border_width(b, 2, 0);
        lv_obj_add_event_cb(b, quick_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)k);
    }

    lv_obj_t *back = mk_btn(ui.scr_thread, LV_SYMBOL_LEFT " Dial", C_PANEL, C_FG, 120, 38, F_SMALL);
    lv_obj_align(back, LV_ALIGN_BOTTOM_MID, 0, -8);
    lv_obj_add_event_cb(back, thread_back, LV_EVENT_CLICKED, NULL);
}

static void thread_render(void)
{
    thread_t *t = &ui.thread;
    agent_info_t *a = &ui.agents[ui.thread_agent];
    lv_label_set_text(ui.th_name, a->name);
    lv_obj_set_style_text_color(ui.th_name, a->break_glass ? C_RED : C_ACCENT, 0);
    if (a->break_glass) lv_obj_remove_flag(ui.th_banner, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(ui.th_banner, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_y(ui.th_list, a->break_glass ? 122 : 92);
    lv_obj_set_height(ui.th_list, a->break_glass ? 138 : 168);

    lv_obj_clean(ui.th_list);
    int last_agent = -1;
    for (int i = 0; i < t->n_msgs; i++) if (t->msgs[i].from_agent) last_agent = i;
    bool pend = ui.pend_text && ui.pend_agent == ui.thread_agent;
    if (t->n_msgs == 0 && !pend) {
        lv_obj_t *l = mk_label(ui.th_list, F_BODY, C_DIM, t->agent_idx == ui.thread_agent ? "No messages yet.\nTap to talk, or tap a reply." : "Loading...");
        lv_obj_set_width(l, lv_pct(100));
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    }
    for (int i = 0; i < t->n_msgs; i++) {
        thread_msg_t *m = &t->msgs[i];
        bool latest = i == last_agent;
        bool err = strcmp(m->kind, "error") == 0;
        if (strcmp(m->kind, "info") == 0 && strcmp(m->text, "New chat started") == 0) {
            lv_obj_t *l = mk_label(ui.th_list, F_SMALL, C_NEEDS, "- New chat started -");
            lv_obj_set_width(l, lv_pct(100));
            lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
            continue;
        }
        lv_obj_t *l = lv_label_create(ui.th_list);
        lv_obj_set_width(l, lv_pct(100));
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_style_text_font(l, latest ? F_BODY : F_SMALL, 0);
        lv_obj_set_style_text_align(l, m->from_agent ? LV_TEXT_ALIGN_LEFT : LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_style_text_color(l, err ? C_RED : (m->from_agent ? (latest ? C_FG : C_DIM) : C_ACCENT), 0);
        if (m->from_agent) lv_label_set_text(l, m->text);
        else lv_label_set_text_fmt(l, "You: %s", m->text);
    }
    if (pend) {   /* voice message just sent, until the thread comes back from the bridge */
        lv_obj_t *l = lv_label_create(ui.th_list);
        lv_obj_set_width(l, lv_pct(100));
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_style_text_font(l, F_BODY, 0);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_style_text_color(l, C_ACCENT, 0);
        lv_label_set_text_fmt(l, "You: %s", ui.pend_text);
    }
    if (t->busy) {
        lv_obj_t *l = mk_label(ui.th_list, F_SMALL, C_ACCENT, "Thinking...");
        lv_obj_set_width(l, lv_pct(100));
    }
    lv_obj_update_layout(ui.th_list);
    lv_obj_scroll_to_y(ui.th_list, LV_COORD_MAX, LV_ANIM_OFF);

    if (t->has_approval) {
        if (ui.talk_st == 1) {   /* voice never answers approvals */
            app_on_talk_cancel();
            ui_talk_state(0, 0, 0);
            ui_toast("Recording discarded: answer the question first");
        }
        lv_obj_remove_flag(ui.th_actions, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(ui.th_quick, LV_OBJ_FLAG_HIDDEN);
        if (!ui.approval_sent) {
            lv_obj_remove_state(ui.th_yes, LV_STATE_DISABLED);
            lv_obj_remove_state(ui.th_no, LV_STATE_DISABLED);
        }
        lv_label_set_text(ui.th_yes_lbl, t->approval_high ? "Hold Yes" : "Yes");
        lv_obj_set_style_text_font(ui.th_yes_lbl, t->approval_high ? F_BODY : F_TITLE, 0);
        if (t->approval_high) lv_obj_remove_flag(ui.th_yes_bar, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(ui.th_yes_bar, LV_OBJ_FLAG_HIDDEN);
        if (!ui.approval_sent)
            lv_label_set_text(ui.th_status, !ui.approvals_allowed ? "Approvals need HTTPS" :
                              t->approval_high ? "High risk: hold Yes" : "Needs your answer");
        lv_obj_set_style_text_color(ui.th_status, t->approval_high ? C_NEEDS : C_DIM, 0);
    } else {
        lv_obj_add_flag(ui.th_actions, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(ui.th_quick, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(ui.th_status, ui.talk_st == 1 ? "Recording - tap again to send" :
                                        ui.talk_st == 2 ? "Turning speech into text..." :
                                        t->busy ? "Waiting for reply..." : "");
        lv_obj_set_style_text_color(ui.th_status, C_DIM, 0);
    }
}

void ui_show_thread(int agent_idx)
{
    if (agent_idx < 0 || agent_idx >= CHARM_AGENT_COUNT) return;
    if (ui.thread_agent != agent_idx || ui.cur != SCR_THREAD) {
        memset(&ui.thread, 0, sizeof ui.thread);
        ui.thread.agent_idx = -1;   /* = still loading */
        ui.approval_sent = false;
        hold_reset(s_yes_hold);
    }
    ui.thread_agent = agent_idx;
    ui.sel = agent_idx;
    thread_render();
    load(ui.scr_thread, SCR_THREAD);
    ui_update_status(&ui.status);
}

void ui_update_thread(const thread_t *t)
{
    if (t->agent_idx != ui.thread_agent) return;
    bool same_approval = ui.thread.has_approval && t->has_approval &&
                         strcmp(ui.thread.approval_id, t->approval_id) == 0;
    if (!same_approval) { ui.approval_sent = false; hold_reset(s_yes_hold); }
    ui.thread = *t;
    if (ui.pend_text && ui.pend_agent == t->agent_idx) { ui.pend_text = NULL; ui.pend_agent = -1; }
    if (ui.cur == SCR_THREAD) thread_render();
}

int ui_current_thread(void) { return ui.cur == SCR_THREAD ? ui.thread_agent : -1; }

void ui_set_approvals_allowed(bool allowed) { ui.approvals_allowed = allowed; }

/* ---------- alert (agent needs the operator) ---------- */
void ui_alert(int agent_idx, const char *text)
{
    (void)text;
    if (agent_idx < 0 || agent_idx >= CHARM_AGENT_COUNT) return;
    ui_set_sleep_shield(false);
    ui.flash_count = 12;   /* ~3 s of on/off border flashing: the visual "buzz" */
    lv_obj_remove_flag(ui.flash, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(ui.flash);
    if (!ui.flash_timer) ui.flash_timer = lv_timer_create(flash_tick, 250, NULL);
    char buf[64];
    snprintf(buf, sizeof buf, "%s needs you", ui.agents[agent_idx].name);
    if (ui.cur == SCR_DIAL || ui.cur == SCR_BOOT || ui.cur == SCR_MSG) {
        ui_show_thread(agent_idx);
        app_on_open_thread(agent_idx);
        toast_show(buf, -1, 4000);
    } else if (ui.cur == SCR_THREAD && ui.thread_agent == agent_idx) {
        toast_show(buf, -1, 4000);
    } else {
        toast_show(buf, agent_idx, 8000);   /* tap the toast to open */
    }
}

/* ---------- trust-on-first-use ---------- */
static void trust_yes(void *u) { (void)u; app_on_trust_decision(true); }
static void trust_no(lv_event_t *e) { (void)e; app_on_trust_decision(false); }

static void build_trust(void)
{
    ui.scr_trust = mk_screen();
    lv_obj_t *t = mk_label(ui.scr_trust, F_TITLE, C_NEEDS, "New bridge\ncertificate");
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 46);
    lv_obj_t *s = mk_label(ui.scr_trust, F_SMALL, C_DIM, "Does this match the bridge?");
    lv_obj_align(s, LV_ALIGN_TOP_MID, 0, 122);
    ui.trust_fp = mk_label(ui.scr_trust, F_SMALL, C_FG, "");
    lv_obj_set_width(ui.trust_fp, 360);
    lv_label_set_long_mode(ui.trust_fp, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_align(ui.trust_fp, LV_ALIGN_TOP_MID, 0, 152);
    lv_obj_t *no = mk_btn(ui.scr_trust, "Cancel", C_PANEL, C_FG, 140, 70, F_BODY);
    lv_obj_align(no, LV_ALIGN_TOP_MID, -78, 318);
    lv_obj_add_event_cb(no, trust_no, LV_EVENT_CLICKED, NULL);
    lv_obj_t *yes = mk_btn(ui.scr_trust, "Hold: Trust", C_GREEN, lv_color_hex(0x000000), 140, 70, F_SMALL);
    lv_obj_align(yes, LV_ALIGN_TOP_MID, 78, 318);
    hold_attach(yes, HOLD_MS_APPROVE, trust_yes, NULL);
}

void ui_show_trust(const char *fp)
{
    /* show as 4 lines of 8 byte-pairs so the operator can compare chunk by chunk */
    char buf[160] = {0};
    int n = 0, pairs = 0;
    for (const char *p = fp; *p && n < (int)sizeof(buf) - 2; p++) {
        if (*p == ':') {
            pairs++;
            buf[n++] = (pairs % 8 == 0) ? '\n' : ' ';
        } else {
            buf[n++] = *p;
        }
    }
    lv_label_set_text(ui.trust_fp, buf);
    load(ui.scr_trust, SCR_TRUST);
    ui_update_status(&ui.status);
}

/* ---------- reset setup confirm ---------- */
static scr_id_t s_before_reset;
static void reset_yes(void *u) { (void)u; app_on_reset_setup(); }
static void reset_no(lv_event_t *e)
{
    (void)e;
    if (s_before_reset == SCR_THREAD && ui.thread_agent >= 0) ui_show_thread(ui.thread_agent);
    else if (s_before_reset == SCR_SETUP) load(ui.scr_setup, SCR_SETUP);
    else ui_show_dial();
}

static void build_reset(void)
{
    ui.scr_reset = mk_screen();
    lv_obj_t *t = mk_label(ui.scr_reset, F_TITLE, C_NEEDS, "Start setup\nagain?");
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 70);
    lv_obj_t *s = mk_label(ui.scr_reset, F_BODY, C_FG, "Forgets Wi-Fi, bridge\nkey and certificate.");
    lv_obj_align(s, LV_ALIGN_TOP_MID, 0, 160);
    lv_obj_t *no = mk_btn(ui.scr_reset, "Cancel", C_PANEL, C_FG, 140, 70, F_BODY);
    lv_obj_align(no, LV_ALIGN_TOP_MID, -78, 270);
    lv_obj_add_event_cb(no, reset_no, LV_EVENT_CLICKED, NULL);
    lv_obj_t *yes = mk_btn(ui.scr_reset, "Hold: Reset", C_RED, C_FG, 140, 70, F_SMALL);
    lv_obj_align(yes, LV_ALIGN_TOP_MID, 78, 270);
    hold_attach(yes, HOLD_MS_RESET, reset_yes, NULL);
}

void ui_show_reset_confirm(void)
{
    s_before_reset = ui.cur;
    load(ui.scr_reset, SCR_RESET);
    ui_update_status(&ui.status);
}

/* ---------- about / updates / mic check ---------- */
static void about_back(lv_event_t *e) { (void)e; ui_show_dial(); }
static void about_mic(lv_event_t *e) { (void)e; app_on_mic_check(); }
static void about_install(void *u) { (void)u; if (ui.update_ver[0]) app_on_update_install(); }
static void about_auto(void *u) { (void)u; app_on_auto_update(!ui.auto_update); }

static void build_about(void)
{
    ui.scr_about = mk_screen();
    lv_obj_t *t = mk_label(ui.scr_about, F_TITLE, C_ACCENT, "Hermes charm");
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 60);
    ui.about_info = mk_label(ui.scr_about, F_SMALL, C_FG, "");
    lv_obj_set_width(ui.about_info, 330);
    lv_label_set_long_mode(ui.about_info, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_align(ui.about_info, LV_ALIGN_TOP_MID, 0, 104);
    ui.about_install = mk_btn(ui.scr_about, "Hold: Install", C_GREEN, lv_color_hex(0x000000), 220, 64, F_BODY);
    lv_obj_align(ui.about_install, LV_ALIGN_TOP_MID, 0, 236);
    hold_attach(ui.about_install, HOLD_MS_APPROVE, about_install, NULL);
    lv_obj_add_flag(ui.about_install, LV_OBJ_FLAG_HIDDEN);
    lv_obj_t *back = mk_btn(ui.scr_about, "Back", C_PANEL, C_FG, 140, 64, F_BODY);
    lv_obj_align(back, LV_ALIGN_TOP_MID, -76, 318);
    lv_obj_add_event_cb(back, about_back, LV_EVENT_CLICKED, NULL);
    lv_obj_t *mic = mk_btn(ui.scr_about, "Mic check", C_PANEL, C_FG, 140, 64, F_SMALL);
    lv_obj_align(mic, LV_ALIGN_TOP_MID, 76, 318);
    lv_obj_add_event_cb(mic, about_mic, LV_EVENT_CLICKED, NULL);
    /* off by default; hold to change (still signed + rollback, see firmware/README 1.2.1) */
    ui.about_auto = mk_btn(ui.scr_about, "Auto-update: off (hold)", C_PANEL, C_DIM, 260, 40, F_SMALL);
    ui.about_auto_lbl = lv_obj_get_child(ui.about_auto, 0);
    lv_obj_align(ui.about_auto, LV_ALIGN_TOP_MID, 0, 392);
    hold_attach(ui.about_auto, HOLD_MS_APPROVE, about_auto, NULL);
}

void ui_set_auto_update(bool on)
{
    ui.auto_update = on;
    lv_label_set_text(ui.about_auto_lbl, on ? "Auto-update: ON (hold)" : "Auto-update: off (hold)");
    lv_obj_set_style_text_color(ui.about_auto_lbl, on ? C_GREEN : C_DIM, 0);
}

void ui_set_about_info(const char *txt) { lv_label_set_text(ui.about_info, txt ? txt : ""); }

void ui_set_update_offer(const char *version)
{
    snprintf(ui.update_ver, sizeof ui.update_ver, "%s", version ? version : "");
    if (ui.update_ver[0]) lv_obj_remove_flag(ui.about_install, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(ui.about_install, LV_OBJ_FLAG_HIDDEN);
    ui_update_status(&ui.status);
}

void ui_show_about(void)
{
    load(ui.scr_about, SCR_ABOUT);
    ui_update_status(&ui.status);
    app_on_about_open();
}

static void status_clicked(lv_event_t *e)
{
    (void)e;
    if (ui.cur == SCR_DIAL) ui_show_about();
}

/* ---------- init ---------- */
void ui_init(void)
{
    memset(&ui, 0, sizeof ui);
    ui.thread_agent = -1;
    ui.toast_agent = -1;
    ui.pend_agent = -1;
    ui.approvals_allowed = true;
    ui.status.battery_pct = -1;
    build_boot();
    build_setup();
    build_msg();
    build_dial();
    build_thread();
    build_trust();
    build_reset();
    build_about();

    lv_obj_t *top = lv_layer_top();
    ui.status_lbl = mk_label(top, F_SMALL, C_DIM, "");
    lv_obj_align(ui.status_lbl, LV_ALIGN_TOP_MID, 0, 12);
    lv_obj_set_ext_click_area(ui.status_lbl, 18);
    lv_obj_add_event_cb(ui.status_lbl, status_clicked, LV_EVENT_CLICKED, NULL);

    ui.flash = lv_obj_create(top);
    lv_obj_set_size(ui.flash, UI_W, UI_H);
    lv_obj_center(ui.flash);
    lv_obj_set_style_radius(ui.flash, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(ui.flash, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_color(ui.flash, C_NEEDS, 0);
    lv_obj_set_style_border_width(ui.flash, 22, 0);
    lv_obj_remove_flag(ui.flash, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(ui.flash, LV_OBJ_FLAG_HIDDEN);

    ui.toast = lv_obj_create(top);
    lv_obj_set_size(ui.toast, 330, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(ui.toast, C_NEEDS, 0);
    lv_obj_set_style_radius(ui.toast, 16, 0);
    lv_obj_set_style_border_width(ui.toast, 0, 0);
    lv_obj_set_style_pad_all(ui.toast, 10, 0);
    lv_obj_align(ui.toast, LV_ALIGN_TOP_MID, 0, 40);
    ui.toast_lbl = mk_label(ui.toast, F_BODY, lv_color_hex(0x000000), "");
    lv_obj_set_width(ui.toast_lbl, lv_pct(100));
    lv_label_set_long_mode(ui.toast_lbl, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_add_flag(ui.toast, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(ui.toast, toast_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_add_flag(ui.toast, LV_OBJ_FLAG_HIDDEN);

    ui.shield = lv_obj_create(top);
    lv_obj_set_size(ui.shield, UI_W, UI_H);
    lv_obj_center(ui.shield);
    lv_obj_set_style_bg_opa(ui.shield, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(ui.shield, 0, 0);
    lv_obj_add_flag(ui.shield, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(ui.shield, shield_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_add_flag(ui.shield, LV_OBJ_FLAG_HIDDEN);

    ui.lp_timer = lv_timer_create(lp_tick, 100, NULL);
    ui_show_boot("Starting...");
}
