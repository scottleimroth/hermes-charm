#include "usb_prov.h"
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "app.h"
#include "charm_config.h"
#include "charm_settings.h"
#include "ui.h"
#include "usb_prov_parse.h"

static const char *TAG = "usbprov";
static volatile bool s_accept;

#define MIN_GAP_US        (2 * 1000 * 1000LL)    /* one payload per 2 s */
#define MAX_FAILS         5                      /* then lock out */
#define LOCKOUT_US        (60 * 1000 * 1000LL)

static void wipe(void *p, size_t n)
{
    volatile unsigned char *v = p;
    while (n--) *v++ = 0;
}

static void reply(const char *fmt, ...)
{
    char buf[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    printf("\n%s\n", buf);   /* own line, even if a log line was half-written */
    fflush(stdout);
}

static void restart_task(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(1500));
    esp_restart();
}

static const char *apply(const charm_prov_t *p, char *masked, size_t mcap)
{
    charm_config_t *c = calloc(1, sizeof *c);
    if (!c) return "no-memory";
    charm_config_load(c);   /* keep an already-entered bridge key/pin unless replaced */
    if (p->has_wifi) {
        bool dropped = false;
        charm_wifi_add(c->wifi, &c->n_wifi, p->ssid, p->pass, &dropped);   /* ADD, never replace the list */
        if (dropped) ESP_LOGW(TAG, "network list full (%d): oldest entry dropped", CHARM_WIFI_MAX);
    } else if (c->n_wifi == 0) {
        wipe(c, sizeof *c);
        free(c);
        return "no-wifi-saved";   /* bridge-only update needs a saved network */
    }
    if (p->has_url) snprintf(c->bridge_url, sizeof c->bridge_url, "%s", p->bridge_url);
    if (!c->bridge_url[0]) snprintf(c->bridge_url, sizeof c->bridge_url, "%s", CHARM_DEFAULT_BRIDGE_URL);
    if (p->has_key) snprintf(c->charm_key, sizeof c->charm_key, "%s", p->charm_key);
    const char *err = NULL;
    if (p->has_fp && !charm_fp_normalize(p->cert_fp_raw, c->cert_fp)) err = "fp-bad";
    if (!err) {
        c->configured = true;
        if (charm_config_save(c) != ESP_OK) err = "nvs-save-failed";
    }
    if (p->has_wifi) charm_mask_ssid(c->wifi[0].ssid, masked, mcap);
    else snprintf(masked, mcap, "bridge settings");
    if (!err) ESP_LOGI(TAG, "saved: %d network(s), bridge key %s, pin %s", c->n_wifi,
                       c->charm_key[0] ? "set" : "none", c->cert_fp[0] ? "set" : "none");
    wipe(c, sizeof *c);
    free(c);
    return err;
}

static void handle_line(char *line)
{
    static int64_t last_us, locked_until_us;
    static int fails;
    const char *arg = NULL;
    prov_line_t t = charm_prov_classify(line, &arg);
    if (t == PROV_LINE_IGNORE) return;
    if (t == PROV_LINE_PING) {
        reply("CHARM-WIFI %s v%s %s", s_accept ? "READY" : "LOCKED", CHARM_FW_VERSION,
              s_accept ? "setup-mode" : "configured (hold screen 5 s to start over)");
        return;
    }
    int64_t now = esp_timer_get_time();
    if (now < locked_until_us) { reply("CHARM-WIFI ERR rate-limited"); return; }
    if (last_us && now - last_us < MIN_GAP_US) { reply("CHARM-WIFI ERR rate-limited"); return; }
    last_us = now;
    if (!s_accept) { reply("CHARM-WIFI ERR not-in-setup-mode"); return; }
    if (t == PROV_LINE_BAD) {
        reply("CHARM-WIFI ERR bad-format");
        if (++fails >= MAX_FAILS) { locked_until_us = now + LOCKOUT_US; fails = 0; }
        return;
    }
    charm_prov_t *p = calloc(1, sizeof *p);
    if (!p) { reply("CHARM-WIFI ERR no-memory"); return; }
    const char *err = charm_prov_parse(arg, p);
    char masked[40] = "";
    if (!err) err = apply(p, masked, sizeof masked);
    wipe(p, sizeof *p);
    free(p);
    if (err) {
        ESP_LOGW(TAG, "provisioning rejected: %s", err);
        reply("CHARM-WIFI ERR %s", err);
        if (++fails >= MAX_FAILS) { locked_until_us = now + LOCKOUT_US; fails = 0; }
        return;
    }
    s_accept = false;   /* one shot */
    ESP_LOGI(TAG, "Wi-Fi saved over USB for %s, restarting", masked);
    reply("CHARM-WIFI OK %s restarting", masked);
    UI_LOCK();
    ui_show_message("Wi-Fi saved", "Restarting to join your Wi-Fi...");
    UI_UNLOCK();
    xTaskCreate(restart_task, "prov_rst", 2048, NULL, 5, NULL);
}

static void prov_task(void *arg)
{
    static char line[CHARM_PROV_LINE_MAX + 1];
    size_t n = 0;
    bool overflow = false;
    uint8_t buf[64];
    for (;;) {
        int r = usb_serial_jtag_read_bytes(buf, sizeof buf, pdMS_TO_TICKS(200));
        for (int i = 0; i < r; i++) {
            char ch = (char)buf[i];
            if (ch == '\n' || ch == '\r') {
                if (overflow) {
                    if (n >= strlen(CHARM_PROV_PREFIX) && !strncmp(line, CHARM_PROV_PREFIX, strlen(CHARM_PROV_PREFIX)))
                        reply("CHARM-WIFI ERR too-long");
                } else if (n) {
                    line[n] = 0;
                    handle_line(line);
                }
                wipe(line, sizeof line);
                n = 0;
                overflow = false;
            } else if (n < CHARM_PROV_LINE_MAX) {
                line[n++] = ch;
            } else {
                overflow = true;   /* keep the prefix for the error reply, drop the rest */
            }
        }
        wipe(buf, sizeof buf);
    }
}

static bool s_started;

static void start_listener(void)
{
    if (s_started) return;
    usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    cfg.rx_buffer_size = 512;   /* one line is <= 640 B but we drain continuously */
    cfg.tx_buffer_size = 512;
    esp_err_t e = usb_serial_jtag_driver_install(&cfg);
    if (e != ESP_OK) { ESP_LOGW(TAG, "USB serial driver: %s (USB setup off)", esp_err_to_name(e)); return; }
    usb_serial_jtag_vfs_use_driver();   /* logs keep flowing through the driver */
    /* internal stack: apply() writes NVS */
    if (xTaskCreate(prov_task, "usbprov", 4096, NULL, 3, NULL) != pdPASS) {
        ESP_LOGW(TAG, "no memory for USB setup task");
        return;
    }
    s_started = true;
}

/* Listener (driver + task, ~5 KB internal RAM) runs only while setup is open: a fully set-up charm
 * keeps that RAM for TLS. It is started later if setup opens again (e.g. "Add Wi-Fi" on the road). */
void usb_prov_set_accept(bool accept)
{
    s_accept = accept;
    if (accept) start_listener();
    ESP_LOGI(TAG, "USB setup %s", accept ? "ready (send 'CHARM-WIFI PING')" : "off");
}

void usb_prov_start(bool accept)
{
    usb_prov_set_accept(accept);
}
