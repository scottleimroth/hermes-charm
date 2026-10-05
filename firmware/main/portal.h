#pragma once
#include "esp_err.h"

/* First-boot / reset setup: WPA2 SoftAP "HermesCharm-XXXX" with a random password shown on
 * screen, a captive DNS, and a web form for home Wi-Fi + bridge URL + charm key (+ optional
 * cert fingerprint). Saves to NVS then reboots. */
esp_err_t portal_start(const char *ap_ssid, const char *ap_pass);
/* Same hotspot + page, but only adds one more Wi-Fi network to the saved list (bridge settings kept).
 * Used on the road when no saved network is reachable; net.c must already be running. */
esp_err_t portal_start_add(const char *ap_ssid, const char *ap_pass);
