#include "charm_config.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include "nvs.h"
#include "esp_log.h"
#include "usb_prov_parse.h"

static const char *TAG = "cfg";
#define NS "charm"

static void get_str(nvs_handle_t h, const char *k, char *out, size_t cap)
{
    size_t len = cap;
    if (nvs_get_str(h, k, out, &len) != ESP_OK) out[0] = 0;
}

esp_err_t charm_config_load(charm_config_t *cfg)
{
    memset(cfg, 0, sizeof *cfg);
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READONLY, &h);
    if (err != ESP_OK) return err;   /* first boot: namespace absent */
    uint8_t wn = 0;
    if (nvs_get_u8(h, "wn", &wn) == ESP_OK) {
        for (int i = 0; i < wn && i < CHARM_WIFI_MAX; i++) {
            char k[8];
            snprintf(k, sizeof k, "ws%d", i);
            get_str(h, k, cfg->wifi[cfg->n_wifi].ssid, sizeof cfg->wifi[0].ssid);
            snprintf(k, sizeof k, "wp%d", i);
            get_str(h, k, cfg->wifi[cfg->n_wifi].pass, sizeof cfg->wifi[0].pass);
            if (cfg->wifi[cfg->n_wifi].ssid[0]) cfg->n_wifi++;
        }
    } else {   /* 1.0.0-1.0.2 layout: one network under "ssid"/"pass" */
        get_str(h, "ssid", cfg->wifi[0].ssid, sizeof cfg->wifi[0].ssid);
        get_str(h, "pass", cfg->wifi[0].pass, sizeof cfg->wifi[0].pass);
        if (cfg->wifi[0].ssid[0]) cfg->n_wifi = 1;
    }
    get_str(h, "url", cfg->bridge_url, sizeof cfg->bridge_url);
    get_str(h, "key", cfg->charm_key, sizeof cfg->charm_key);
    get_str(h, "fp", cfg->cert_fp, sizeof cfg->cert_fp);
    uint8_t ok = 0;
    nvs_get_u8(h, "ok", &ok);
    nvs_close(h);
    /* Wi-Fi-only setups (USB provisioning without a bridge key) count as configured: the charm
     * joins Wi-Fi and waits for the key (USB setup stays open until then). */
    cfg->configured = ok && cfg->n_wifi > 0 && cfg->bridge_url[0];
    char masked[40];
    charm_mask_ssid(cfg->n_wifi ? cfg->wifi[0].ssid : "", masked, sizeof masked);
    ESP_LOGI(TAG, "config: configured=%d networks=%d newest=%s key=%s pin=%s", cfg->configured, cfg->n_wifi,
             masked, cfg->charm_key[0] ? "set" : "none", cfg->cert_fp[0] ? "set" : "none");   /* never log pass/key/url */
    return ESP_OK;
}

esp_err_t charm_config_save(const charm_config_t *cfg)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    int n = cfg->n_wifi > CHARM_WIFI_MAX ? CHARM_WIFI_MAX : cfg->n_wifi;
    for (int i = 0; i < CHARM_WIFI_MAX; i++) {
        char ks[8], kp[8];
        snprintf(ks, sizeof ks, "ws%d", i);
        snprintf(kp, sizeof kp, "wp%d", i);
        if (i < n) {
            nvs_set_str(h, ks, cfg->wifi[i].ssid);
            nvs_set_str(h, kp, cfg->wifi[i].pass);
        } else {
            nvs_erase_key(h, ks);
            nvs_erase_key(h, kp);
        }
    }
    nvs_set_u8(h, "wn", (uint8_t)n);
    nvs_erase_key(h, "ssid");   /* old single-network keys */
    nvs_erase_key(h, "pass");
    nvs_set_str(h, "url", cfg->bridge_url);
    nvs_set_str(h, "key", cfg->charm_key);
    nvs_set_str(h, "fp", cfg->cert_fp);
    nvs_set_u8(h, "ok", 1);
    err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t charm_config_set_fp(const char *fp_hex)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    nvs_set_str(h, "fp", fp_hex);
    err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t charm_config_erase(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    nvs_erase_all(h);
    err = nvs_commit(h);
    nvs_close(h);
    ESP_LOGW(TAG, "setup erased");
    return err;
}

bool charm_fp_normalize(const char *in, char out[65])
{
    int n = 0;
    for (const char *p = in; *p; p++) {
        if (*p == ':' || *p == ' ' || *p == '-') continue;
        if (!isxdigit((unsigned char)*p) || n >= 64) return false;
        out[n++] = (char)tolower((unsigned char)*p);
    }
    out[n] = 0;
    return n == 64;
}
