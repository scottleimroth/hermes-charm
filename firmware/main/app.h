#pragma once
#include <stdbool.h>
#include "model.h"
#include "bsp/esp-bsp.h"

/* app-level services used by net.c (thread safe) */
void app_set_link(link_state_t link);
void app_alert(int agent_idx, const char *text);
void app_keep_awake(bool on);
/* from the Wi-Fi event loop (must not block): two rounds without any saved network / one came back */
void app_on_no_known_wifi(void);
void app_on_known_wifi_back(void);

#define UI_LOCK()   bsp_display_lock((uint32_t)-1)
#define UI_UNLOCK() bsp_display_unlock()
