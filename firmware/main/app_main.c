/* Hermes charm v1 - tap-only, text-only face for your Hermes agents.
 * Board: Waveshare ESP32-S3-Touch-AMOLED-1.75 (CO5300 466x466 QSPI, CST9217 touch, AXP2101).
 * No audio output: replies are on-screen text only. */
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "nvs_flash.h"
#include "lvgl.h"
#include "bsp/esp-bsp.h"
#include "bsp/display.h"
#include "app.h"
#include "display.h"
#include "heap_report.h"
#include "charm_config.h"
#include "charm_settings.h"
#include "net.h"
#include "portal.h"
#include "usb_prov.h"
#include "power.h"
#include "ui.h"
#include "ui_port.h"
#include "ota.h"
#include "voice.h"

static const char *TAG = "charm";

static charm_status_t s_status = {.link = LINK_BOOT, .battery_pct = -1};
static volatile bool s_keep_awake;
static volatile bool s_setup_mode;
typedef enum { SCREEN_ON, SCREEN_DIM, SCREEN_OFF } screen_t;
static screen_t s_screen = SCREEN_ON;

/* ------------------------------------------------------------ screen power */
static void screen_set(screen_t s)
{
    if (s == s_screen) return;
    s_screen = s;
    bsp_display_brightness_set(s == SCREEN_ON ? CHARM_BRIGHT_PCT : s == SCREEN_DIM ? CHARM_DIM_PCT : 0);
    ui_set_sleep_shield(s == SCREEN_OFF);   /* first tap after sleep only wakes */
}

static void wake_locked(void)
{
    lv_display_trigger_activity(NULL);
    screen_set(SCREEN_ON);
}

static void power_task(void *arg)
{
    int tick = 0;
    for (;;) {
        if (tick % 60 == 0) {   /* battery every ~30 s */
            int pct; bool chg;
            power_read(&pct, &chg);
            UI_LOCK();
            s_status.battery_pct = pct;
            s_status.charging = chg;
            ui_update_status(&s_status);
            UI_UNLOCK();
        }
        UI_LOCK();
        uint32_t idle = lv_display_get_inactive_time(NULL);
        if (s_keep_awake || s_setup_mode) idle = 0;
        if (idle < 1000 && s_screen == SCREEN_DIM) screen_set(SCREEN_ON);
        else if (idle >= CHARM_SLEEP_AFTER_MS) screen_set(SCREEN_OFF);
        else if (idle >= CHARM_DIM_AFTER_MS && s_screen == SCREEN_ON) screen_set(SCREEN_DIM);
        UI_UNLOCK();
        /* heap trend: every 10 s for the first 2 min, then every 5 min */
        if ((tick < 240 && tick % 20 == 0) || tick % 600 == 0) heap_report("periodic");
        tick++;
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

/* ------------------------------------------------------------ app.h (from net task) */
static const char *link_name(link_state_t l)
{
    switch (l) {
    case LINK_BOOT: return "boot";
    case LINK_NO_WIFI: return "no Wi-Fi";
    case LINK_WIFI_ONLY: return "Wi-Fi up, bridge not reached yet";
    case LINK_BRIDGE_OK: return "bridge online (TLS pin OK, key accepted)";
    case LINK_BRIDGE_DOWN: return "bridge unreachable";
    case LINK_AUTH_FAIL: return "bridge refused the key/device (401)";
    case LINK_PIN_MISMATCH: return "bridge cert does NOT match the pin";
    case LINK_NO_KEY: return "Wi-Fi up, no bridge key";
    }
    return "?";
}

void app_set_link(link_state_t link)
{
    UI_LOCK();
    if (s_status.link != link) {
        if (link == LINK_BRIDGE_OK || link == LINK_WIFI_ONLY || link == LINK_BOOT)
            ESP_LOGI(TAG, "link: %s", link_name(link));
        else
            ESP_LOGW(TAG, "link: %s", link_name(link));
        if (link == LINK_BRIDGE_OK) {
            static bool once;
            if (!once) { once = true; heap_report("first bridge OK"); }
        }
        s_status.link = link;
        ui_update_status(&s_status);
    }
    UI_UNLOCK();
}

void app_alert(int agent_idx, const char *text)
{
    UI_LOCK();
    wake_locked();
    ui_alert(agent_idx, text);
    UI_UNLOCK();
}

void app_keep_awake(bool on)
{
    s_keep_awake = on;
    if (on) {
        UI_LOCK();
        wake_locked();
        UI_UNLOCK();
    }
}

/* ------------------------------------------------------------ ui_port.h (LVGL task, lock held) */
void app_on_open_thread(int a) { net_cmd_open_thread(a); }
void app_on_close_thread(void) { net_cmd_close_thread(); }
void app_on_send_reply(int a, const char *t) { net_cmd_reply(a, t); }
void app_on_approval(const char *id, bool yes, bool hold) { net_cmd_approval(id, yes, hold); }
void app_on_trust_decision(bool t) { net_cmd_trust(t); }
void app_on_wake(void) { wake_locked(); }
void app_on_about_open(void) { net_cmd_ota_check(); }
void app_on_update_install(void) { net_cmd_ota_install(); }
void app_on_mic_check(void) { net_cmd_mic_test(true); }
void app_on_talk_start(int a)
{
    wake_locked();
    if (!voice_start(a)) { ui_talk_state(0, 0, 0); ui_toast("Voice busy - one moment"); }
}
void app_on_talk_stop(void) { voice_stop(); }
void app_on_talk_cancel(void) { voice_cancel(); }
void app_on_new_chat(int a) { net_cmd_new_chat(a); }
void app_on_auto_update(bool on) { net_cmd_set_auto_update(on); }

/* ------------------------------------------------------------ on the road: add a Wi-Fi */
static char s_ap_ssid[24], s_ap_pass[12];

static void add_wifi_task(void *arg)
{
    ESP_LOGW(TAG, "no saved Wi-Fi reachable: opening the add-Wi-Fi hotspot + USB setup");
    usb_prov_set_accept(true);   /* counts as setup mode */
    net_set_add_mode(true);
    UI_LOCK();
    wake_locked();
    ui_set_setup_title("Add Wi-Fi");
    ui_show_setup(s_ap_ssid, s_ap_pass, CHARM_SETUP_AP_IP);
    UI_UNLOCK();
    s_setup_mode = true;
    for (int attempt = 1; portal_start_add(s_ap_ssid, s_ap_pass) != ESP_OK && attempt < 5; attempt++)
        vTaskDelay(pdMS_TO_TICKS(5000));
    vTaskDelete(NULL);
}

void app_on_no_known_wifi(void)
{
    xTaskCreate(add_wifi_task, "addwifi", 4096, NULL, 4, NULL);
}

static void back_task(void *arg)
{
    ESP_LOGI(TAG, "a saved Wi-Fi is back: restarting to leave add-Wi-Fi mode");
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
}

void app_on_known_wifi_back(void)
{
    xTaskCreate(back_task, "back", 2048, NULL, 5, NULL);
}

static void reset_task(void *arg)
{
    charm_config_erase();
    vTaskDelay(pdMS_TO_TICKS(1500));
    esp_restart();
}

void app_on_reset_setup(void)
{
    ui_show_message("Resetting", "Setup erased. Restarting into setup mode...");
    xTaskCreate(reset_task, "reset", 3072, NULL, 5, NULL);
}

/* ------------------------------------------------------------ boot */
void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    ota_boot_init();
    voice_init();   /* slot + rollback state; arms the 5-min probation timer after an update */
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    heap_report("boot");
    /* Waveshare BSP pieces (CO5300 QSPI panel, CST9217 touch) with internal-DMA draw buffers */
    lv_display_t *disp = charm_display_start();
    if (!disp) {
        ESP_LOGE(TAG, "display init failed");
    }
    heap_report("after display");
    bsp_display_brightness_set(CHARM_BRIGHT_PCT);
    UI_LOCK();
    ui_init();
    UI_UNLOCK();

    if (power_init(bsp_i2c_get_handle()) != ESP_OK) ESP_LOGW(TAG, "battery gauge unavailable");

    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    char mac_str[18];
    snprintf(mac_str, sizeof mac_str, "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    ESP_LOGI(TAG, "Hermes charm %s, device %s", CHARM_FW_VERSION, mac_str);

    charm_config_t *cfg = calloc(1, sizeof *cfg);
    charm_config_load(cfg);

    snprintf(s_ap_ssid, sizeof s_ap_ssid, "HermesCharm-%02X%02X", mac[4], mac[5]);
    snprintf(s_ap_pass, sizeof s_ap_pass, "%08lu", (unsigned long)(esp_random() % 100000000UL));
    /* USB-cable Wi-Fi setup: accepts changes only in setup mode or while the bridge key is missing */
    usb_prov_start(!cfg->configured || !cfg->charm_key[0]);

    if (!cfg->configured) {
        s_setup_mode = true;
        char *ssid = s_ap_ssid, *pass = s_ap_pass;
        UI_LOCK();
        ui_show_setup(ssid, pass, CHARM_SETUP_AP_IP);
        UI_UNLOCK();
        /* never abort on a portal failure: show it on screen and retry */
        for (int attempt = 1; portal_start(ssid, pass) != ESP_OK; attempt++) {
            char msg[96];
            snprintf(msg, sizeof msg, "Setup hotspot failed to start (try %d). Retrying in 5 s...", attempt);
            UI_LOCK();
            ui_show_message("Setup problem", msg);
            UI_UNLOCK();
            vTaskDelay(pdMS_TO_TICKS(5000));
            UI_LOCK();
            ui_show_setup(ssid, pass, CHARM_SETUP_AP_IP);
            UI_UNLOCK();
        }
    } else {
        bool https = strncmp(cfg->bridge_url, "https://", 8) == 0;
        s_status.insecure_http = !https;
        UI_LOCK();
        ui_set_approvals_allowed(https);   /* PLAN gate: no live approvals over plaintext */
        ui_update_status(&s_status);
        ui_show_boot("Joining Wi-Fi...");
        UI_UNLOCK();
        while (net_start(cfg, mac_str) != ESP_OK) {
            heap_report("net_start failed");
            UI_LOCK();
            ui_show_message("Network problem", "Couldn't start Wi-Fi. Retrying in 5 s...");
            UI_UNLOCK();
            vTaskDelay(pdMS_TO_TICKS(5000));
        }
    }
    memset(cfg, 0, sizeof *cfg);
    free(cfg);
    heap_report("app_main done");
    xTaskCreate(power_task, "power", 4096, NULL, 3, NULL);
}
