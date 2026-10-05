/* Headless desktop simulator: renders the real ui.c with LVGL into a framebuffer and
 * writes raw RGB frames that tools/raw2png.py turns into PNG screenshots.
 * Build+run: make -C firmware/sim shots */
#include "lvgl.h"
#include "ui.h"
#include "ui_port.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

static uint16_t fb[UI_W * UI_H];
static uint16_t buf1[UI_W * UI_H];
static const char *outdir = "out";

/* ---- ui_port stubs (log only) ---- */
void app_on_open_thread(int a) { printf("[app] open thread %d\n", a); }
void app_on_close_thread(void) { printf("[app] close thread\n"); }
void app_on_send_reply(int a, const char *t) { printf("[app] reply %d: %s\n", a, t); }
void app_on_approval(const char *id, bool y, bool h) { printf("[app] approval %s %s hold=%d\n", id, y ? "yes" : "no", h); }
void app_on_trust_decision(bool t) { printf("[app] trust %d\n", t); }
void app_on_reset_setup(void) { printf("[app] reset setup\n"); }
void app_on_wake(void) { printf("[app] wake\n"); }
void app_on_about_open(void) { printf("[app] about open\n"); }
void app_on_update_install(void) { printf("[app] install update\n"); }
void app_on_mic_check(void) { printf("[app] mic check\n"); }
void app_on_talk_start(int a) { printf("[app] talk start %d\n", a); }
void app_on_talk_stop(void) { printf("[app] talk stop\n"); }
void app_on_new_chat(int a) { printf("[app] new chat %d\n", a); }
void app_on_talk_cancel(void) { printf("[app] talk cancel\n"); }
void app_on_auto_update(bool on) { printf("[app] auto update %d\n", on); }

static uint32_t tick_cb(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    uint16_t *p = (uint16_t *)px;
    for (int y = a->y1; y <= a->y2; y++)
        for (int x = a->x1; x <= a->x2; x++) fb[y * UI_W + x] = *p++;
    lv_display_flush_ready(d);
}

static void indev_cb(lv_indev_t *i, lv_indev_data_t *data)
{
    (void)i;
    data->state = LV_INDEV_STATE_RELEASED;
    data->point.x = 0; data->point.y = 0;
}

static void settle(int ms)
{
    uint32_t t0 = tick_cb();
    while (tick_cb() - t0 < (uint32_t)ms) { lv_timer_handler(); struct timespec s = {0, 5000000}; nanosleep(&s, NULL); }
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(NULL);
}

static void shot(const char *name)
{
    char path[256];
    snprintf(path, sizeof path, "%s/%s.rgb565", outdir, name);
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); return; }
    fwrite(fb, 2, UI_W * UI_H, f);
    fclose(f);
    printf("[sim] wrote %s\n", path);
}

static void mk_agents(agent_info_t *ag)
{
    for (int i = 0; i < CHARM_AGENT_COUNT; i++) {
        memset(&ag[i], 0, sizeof ag[i]);
        strcpy(ag[i].id, CHARM_DIAL[i].id);
        strcpy(ag[i].name, CHARM_DIAL[i].name);
        strcpy(ag[i].ring, CHARM_DIAL[i].ring);
        ag[i].health = HEALTH_READY;
    }
    ag[2].unread = 2;               /* Coder */
    ag[3].needs_you = true;         /* Home */
    ag[3].unread = 1;
    ag[6].health = HEALTH_FAILED;   /* Ops offline */
}

static void add_msg(thread_t *t, bool from_agent, const char *kind, const char *text)
{
    thread_msg_t *m = &t->msgs[t->n_msgs++];
    m->id = t->n_msgs;
    m->from_agent = from_agent;
    strcpy(m->kind, kind);
    snprintf(m->text, sizeof m->text, "%s", text);
}

int main(int argc, char **argv)
{
    if (argc > 1) outdir = argv[1];
    lv_init();
    lv_tick_set_cb(tick_cb);
    lv_display_t *d = lv_display_create(UI_W, UI_H);
    lv_display_set_color_format(d, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(d, buf1, NULL, sizeof buf1, LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_flush_cb(d, flush_cb);
    lv_indev_t *in = lv_indev_create();
    lv_indev_set_type(in, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(in, indev_cb);

    ui_init();
    charm_status_t st = {.link = LINK_BRIDGE_OK, .battery_pct = 82, .charging = false};

    ui_show_boot("Connecting to Wi-Fi...");
    settle(50); shot("01_boot");

    ui_show_setup("HermesCharm-EEFF", "4823-9915", "192.168.4.1");
    settle(50); shot("02_setup_portal");

    agent_info_t ag[CHARM_AGENT_COUNT];
    mk_agents(ag);
    ui_update_status(&st);
    ui_update_agents(ag, CHARM_AGENT_COUNT);
    ui_show_dial();
    ui_dial_select(3);
    ui_update_status(&st);
    settle(50); shot("03_dial_home_needs_you"); /* docs: dial */

    ui_dial_select(2);
    settle(50); shot("04_dial_coder_unread");

    ui_dial_select(5);   /* 7 agents; ring says "Writer", centre says the full name */
    settle(50); shot("05c_dial_seven");

    /* low-risk question */
    ui_show_thread(3);
    thread_t t = {.agent_idx = 3};
    add_msg(&t, false, "message", "Any news on the delivery?");
    add_msg(&t, true, "reply", "The parcel cleared customs this morning.");
    add_msg(&t, true, "question", "Courier offers Saturday 9-11am or Monday all day. Book Saturday 9-11am?");
    t.has_approval = true; t.approval_high = false; strcpy(t.approval_id, "ap_demo1");
    ui_update_thread(&t);
    settle(50); shot("06_thread_question_yes_no"); /* docs: approval */

    /* high-risk approval (Ops): hold-to-confirm */
    ag[6].health = HEALTH_READY;
    ui_update_agents(ag, CHARM_AGENT_COUNT);
    ui_show_thread(6);
    thread_t h = {.agent_idx = 6};
    add_msg(&h, true, "approval",
            "Deploy the hotfix to production now? The site restarts and will be down for about 20 seconds.");
    h.has_approval = true; h.approval_high = true; strcpy(h.approval_id, "ap_demo2");
    ui_update_thread(&h);
    settle(50); shot("07_thread_high_risk_hold_to_confirm");

    /* plain chat with quick replies and a long scrollable reply */
    ui_show_thread(0);
    thread_t c = {.agent_idx = 0, .busy = false};
    add_msg(&c, false, "message", "Why?");
    add_msg(&c, true, "reply",
            "Because the backup job overlapped with the media scan. I moved the backup to 2am, it finished "
            "in 14 minutes and the scan ran clean afterwards. Nothing else needs you today.");
    ui_update_thread(&c);
    settle(50); shot("08_thread_reply_quick_replies");

    /* ping arrives while on the dial: flash + jump to the agent */
    ui_show_dial();
    ag[4].needs_you = true;
    ui_update_agents(ag, CHARM_AGENT_COUNT);
    ui_alert(4, "Notes needs you");
    thread_t m = {.agent_idx = 4};
    add_msg(&m, true, "question", "Your passport renewal form is ready. Submit it now?");
    m.has_approval = true; strcpy(m.approval_id, "ap_demo3");
    ui_update_thread(&m);
    settle(60); shot("09_ping_alert_flash");

    settle(4300);   /* let the alert flash finish before the next shots */
    ui_show_trust("3A:7F:21:9C:E4:05:B8:6D:11:F0:2A:C3:98:47:5E:D1:0B:66:A9:3C:72:E8:14:5F:C0:9D:2B:87:E6:41:03:BA");
    settle(50); shot("10_trust_fingerprint");

    ui_show_reset_confirm();
    settle(50); shot("11_reset_confirm");

    st.link = LINK_PIN_MISMATCH;
    ui_show_message("Bridge certificate\nchanged", "Not connecting. This could be an attack. Ask an agent to check the bridge, or hold 5 s to redo setup.");
    ui_update_status(&st);
    settle(50); shot("12_pin_mismatch");

    /* v1.1.0: About (tap the status line on the dial) with a signed update waiting */
    st.link = LINK_BRIDGE_OK;
    ui_show_dial();
    ui_set_update_offer("1.1.1");
    ui_update_status(&st);
    settle(50); shot("13_dial_update_ready");
    ui_set_about_info("Firmware 1.1.0 (ota_0)\nUpdate 1.1.1 ready\nHold to talk + small fixes");
    ui_show_about();
    settle(50); shot("14_about_update_ready");
    ui_set_update_offer(NULL);
    ui_set_about_info("Firmware 1.1.0 (ota_0)\nNo update waiting");
    ui_show_about();
    settle(50); shot("15_about_no_update");
    ui_show_message("Updating to 1.1.1", "45%\nKeep the charm near Wi-Fi.\nIt restarts by itself.");
    settle(50); shot("16_ota_progress");
    ui_show_message("Mic check", "Speak now:\n\"Hello charm,\nthis is a test\"\n\n2");
    settle(50); shot("17_mic_speak_now");
    ui_show_message("Mic check: OK", "Both mics hear you\nMic 1: -38 dB  Mic 2: -39 dB\n(quiet -62 / voice -24)");
    settle(50); shot("18_mic_result");
    /* v1.2.2: tap to talk, sends at once (no countdown); New chat (hold) in the quick strip */
    st.link = LINK_BRIDGE_OK;
    ui_update_status(&st);
    ui_set_update_offer(NULL);
    ui_show_thread(0);
    ui_update_thread(&c);
    settle(50); shot("19_thread_tap_to_talk");
    ui_talk_state(1, 7, 70);
    settle(50); shot("20_thread_recording"); /* docs: voice */
    ui_talk_state(2, 0, 0);
    settle(2100); shot("21_thread_sending");
    static const char said[] = "Can you check if the backup finished last night and tell me how long it took?";
    ui_talk_state(0, 0, 0);
    ui_voice_sent(0, said);
    settle(50); shot("22_thread_voice_sent");
    ui_toast("Didn't catch that");
    settle(50); shot("23_thread_didnt_catch");
    settle(3200);
    {
        thread_t nt = {.agent_idx = 0};
        add_msg(&nt, true, "info", "New chat started");
        ui_update_thread(&nt);
        ui_toast("New chat started");
        settle(50); shot("25_thread_new_chat");
        settle(3200);
    }
    ui_set_about_info("Firmware 1.2.2 (ota_0)\nNo update waiting");
    ui_set_auto_update(false);
    ui_show_about();
    settle(50); shot("24_about_auto_update_off");

    /* X post images: PLACEHOLDER agent names only */
    {
        static const char *nm[CHARM_AGENT_COUNT] = {"Mail", "Research", "Coder", "Home", "Notes", "Writer", "Ops"};
        agent_info_t pa[CHARM_AGENT_COUNT];
        for (int i = 0; i < CHARM_AGENT_COUNT; i++) {
            memset(&pa[i], 0, sizeof pa[i]);
            snprintf(pa[i].id, sizeof pa[i].id, "x%d", i);
            snprintf(pa[i].name, sizeof pa[i].name, "%s", nm[i]);
            snprintf(pa[i].ring, sizeof pa[i].ring, "%s", nm[i]);
            pa[i].health = HEALTH_READY;
        }
        pa[1].unread = 2;
        pa[3].needs_you = true; pa[3].unread = 1;
        ui_update_agents(pa, CHARM_AGENT_COUNT);
        ui_show_dial();
        ui_dial_select(3);
        ui_update_status(&st);
        settle(50); shot("xpost-dial");
        ui_dial_select(1);
        settle(50); shot("xpost-dial-research");
        thread_t xt = {.agent_idx = 1};
        add_msg(&xt, false, "message", "What changed in the build overnight?");
        add_msg(&xt, true, "reply", "Two fixes landed and all tests pass. The nightly ran in 14 minutes.");
        add_msg(&xt, false, "message", "Great. Summarise the open issues for me before lunch please.");
        add_msg(&xt, true, "reply", "Will do. Three open, none urgent. Summary coming by 11.");
        ui_show_thread(1);
        ui_update_thread(&xt);
        settle(50); shot("xpost-thread-voice");
        ui_talk_state(1, 4, 75);
        settle(50); shot("xpost-thread-recording");
        ui_talk_state(0, 0, 0);
    }
    return 0;
}
