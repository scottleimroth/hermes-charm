#pragma once
#include <stdbool.h>
#include "esp_err.h"
#include "charm_config.h"

/* Wi-Fi station + bridge client task. */
esp_err_t net_start(const charm_config_t *cfg, const char *device_mac);
bool net_wifi_connected(void);
/* "add Wi-Fi" hotspot is up (no saved network reachable): retry saved networks only every 60 s */
void net_set_add_mode(bool on);

/* commands from the UI (non-blocking; safe from the LVGL task) */
void net_cmd_open_thread(int agent_idx);
void net_cmd_close_thread(void);
void net_cmd_reply(int agent_idx, const char *text);
void net_cmd_approval(const char *approval_id, bool yes, bool hold_confirmed);
void net_cmd_trust(bool trust);
void net_cmd_ota_check(void);          /* About opened: re-check the bridge for a signed update */
void net_cmd_ota_install(void);        /* the operator held Install: re-verify, download, flash other slot, restart */
void net_cmd_mic_test(bool guided);
bool net_cmd_stt(int agent_idx, int n_samples);   /* voice.c: clip ready in voice_pcm() */
bool net_cmd_stt_stream(int agent_idx);           /* voice.c: recording started, stream it */
void net_cmd_new_chat(int agent_idx);             /* held New chat: fresh conversation on the bridge */
void net_cmd_set_auto_update(bool on);            /* About: auto-update on/off (NVS) */    /* guided = on-screen prompts + result screen */
