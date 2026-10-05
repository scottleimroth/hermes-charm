/* Hermes charm LVGL UI (466x466 round AMOLED). All functions must be called with the
 * LVGL lock held. Text only; nothing here makes sound. */
#pragma once
#include "model.h"

#define UI_W 466
#define UI_H 466

void ui_init(void);
void ui_show_boot(const char *msg);
void ui_show_setup(const char *ap_ssid, const char *ap_pass, const char *portal_url);
void ui_set_setup_title(const char *title);   /* "Set up charm" / "Add Wi-Fi" */
void ui_show_message(const char *title, const char *body);
void ui_show_dial(void);
void ui_dial_select(int agent_idx);
void ui_update_agents(const agent_info_t *agents, int n);
void ui_update_status(const charm_status_t *st);
void ui_show_thread(int agent_idx);
void ui_update_thread(const thread_t *t);
int  ui_current_thread(void);              /* -1 when not in a thread */
void ui_alert(int agent_idx, const char *text);  /* ping: flash + open/notify */
void ui_toast(const char *msg);
void ui_show_trust(const char *fingerprint_colon_hex);
void ui_show_reset_confirm(void);
void ui_set_sleep_shield(bool on);
void ui_set_approvals_allowed(bool allowed);
/* About screen (tap the status line on the dial): firmware/slot/update text, Install (hold), Mic check */
void ui_show_about(void);
/* Tap to talk: 0 idle, 1 recording (secs, level 0..100), 2 sending, 3 Undo window (secs left) */
void ui_talk_state(int state, int secs, int level);
/* transcript screen: text (sanitized) or err; Send only when there is text */
void ui_voice_sent(int agent_idx, const char *text);      /* copied; shown until the thread refreshes */
void ui_set_auto_update(bool on);
void ui_set_about_info(const char *txt);
void ui_set_update_offer(const char *version);   /* NULL = none; shows the download symbol + Install */
