#pragma once
/* Tunables. No secrets here: Wi-Fi, bridge URL, charm key and cert pin live in NVS only. */
#define CHARM_VOICE_TEXT_MAX      480   /* transcript cap (bridge message limit is 500) */
#define CHARM_FW_VERSION          "1.2.2"
#define CHARM_AUTO_UPDATE_IDLE_MS (2 * 60 * 1000)   /* auto-update (if on): no touch for this long */
#define CHARM_DEFAULT_BRIDGE_URL  "https://<BRIDGE_HOST>:8443"
#define CHARM_POLL_MS             7000    /* inbox poll (spec: 5-10 s) */
#define CHARM_POLL_BUSY_MS        2000    /* while an agent is thinking in the open thread */
#define CHARM_AGENTS_REFRESH_MS   30000
#define CHARM_DIM_AFTER_MS        30000
#define CHARM_SLEEP_AFTER_MS      60000
#define CHARM_BRIGHT_PCT          90
#define CHARM_DIM_PCT             15
#define CHARM_HTTP_TIMEOUT_MS     8000
#define CHARM_HTTP_RX_MAX         (24 * 1024)
#define CHARM_SETUP_AP_IP         "192.168.4.1"
