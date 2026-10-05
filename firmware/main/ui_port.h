/* Callbacks from the UI to the app. Implemented by app_main.c on the device and by
 * sim/sim_main.c on the desktop. Called from the LVGL task with the LVGL lock held:
 * implementations must only queue work, never block. */
#pragma once
#include <stdbool.h>

void app_on_open_thread(int agent_idx);
void app_on_close_thread(void);
void app_on_send_reply(int agent_idx, const char *text);
void app_on_approval(const char *approval_id, bool yes, bool hold_confirmed);
void app_on_trust_decision(bool trust);
void app_on_reset_setup(void);
void app_on_wake(void);
void app_on_about_open(void);       /* re-check the bridge for an update */
void app_on_update_install(void);   /* the operator held Install */
void app_on_mic_check(void);        /* guided mic self-test */
void app_on_talk_start(int agent_idx);   /* first tap on the mic button */
void app_on_talk_stop(void);             /* second tap: stop, transcribe, send */
void app_on_talk_cancel(void);           /* X, left the thread, or an approval arrived: discard */
void app_on_new_chat(int agent_idx);     /* held New chat: fresh conversation with this agent */
void app_on_auto_update(bool on);        /* About: held the auto-update button */
