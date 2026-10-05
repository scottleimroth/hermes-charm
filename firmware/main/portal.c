#include "portal.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_log.h"
#include "esp_http_server.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "charm_config.h"
#include "charm_settings.h"
#include "heap_report.h"
#include "esp_heap_caps.h"
#include "usb_prov_parse.h"

static const char *TAG = "portal";
static char s_scan_opts[1536];
static bool s_add_mode;   /* "add Wi-Fi" on the road: keep bridge settings + saved networks */

/* ------------------------------------------------------------ captive DNS */
static void dns_task(void *arg)
{
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(53), .sin_addr.s_addr = htonl(INADDR_ANY)};
    if (sock < 0 || bind(sock, (struct sockaddr *)&addr, sizeof addr) < 0) {
        ESP_LOGE(TAG, "dns bind failed");
        vTaskDelete(NULL);
        return;
    }
    uint8_t buf[512];
    const uint8_t ip[4] = {192, 168, 4, 1};
    for (;;) {
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        int n = recvfrom(sock, buf, sizeof buf - 16, 0, (struct sockaddr *)&from, &fl);
        if (n < 12) continue;
        /* find end of the first question */
        int p = 12;
        while (p < n && buf[p]) p += buf[p] + 1;
        p += 5;   /* zero byte + qtype + qclass */
        if (p > n) continue;
        buf[2] = 0x81; buf[3] = 0x80;           /* response, recursion available, no error */
        buf[6] = 0; buf[7] = 1;                 /* 1 answer */
        buf[8] = buf[9] = buf[10] = buf[11] = 0;
        uint8_t ans[16] = {0xC0, 0x0C, 0, 1, 0, 1, 0, 0, 0, 30, 0, 4, ip[0], ip[1], ip[2], ip[3]};
        memcpy(buf + p, ans, sizeof ans);
        sendto(sock, buf, p + sizeof ans, 0, (struct sockaddr *)&from, fl);
    }
}

/* ------------------------------------------------------------ helpers */
static void html_escape(const char *in, char *out, size_t cap)
{
    size_t n = 0;
    for (; *in && n + 7 < cap; in++) {
        const char *rep = NULL;
        switch (*in) {
        case '&': rep = "&amp;"; break;
        case '<': rep = "&lt;"; break;
        case '>': rep = "&gt;"; break;
        case '"': rep = "&quot;"; break;
        case '\'': rep = "&#39;"; break;
        }
        if (rep) { size_t l = strlen(rep); memcpy(out + n, rep, l); n += l; }
        else out[n++] = *in;
    }
    out[n] = 0;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    c = (char)tolower((unsigned char)c);
    return (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
}

/* get urlencoded form field into out (decoded). returns false if missing/too long */
static bool form_get(const char *body, const char *key, char *out, size_t cap)
{
    size_t kl = strlen(key);
    const char *p = body;
    while (p && *p) {
        if (strncmp(p, key, kl) == 0 && p[kl] == '=') {
            p += kl + 1;
            size_t n = 0;
            while (*p && *p != '&') {
                char c = *p++;
                if (c == '+') c = ' ';
                else if (c == '%' && hexval(p[0]) >= 0 && hexval(p[1]) >= 0) {
                    c = (char)(hexval(p[0]) * 16 + hexval(p[1]));
                    p += 2;
                }
                if (n + 1 >= cap) return false;
                out[n++] = c;
            }
            out[n] = 0;
            return true;
        }
        p = strchr(p, '&');
        if (p) p++;
    }
    out[0] = 0;
    return false;
}

static void trim(char *s)
{
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1])) s[--n] = 0;
    size_t i = 0;
    while (s[i] && isspace((unsigned char)s[i])) i++;
    if (i) memmove(s, s + i, n - i + 1);
}

/* ------------------------------------------------------------ pages */
static const char *PAGE_HEAD =
    "<!doctype html><html><head><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
    "<title>Hermes charm setup</title><style>"
    "body{font-family:system-ui,sans-serif;background:#000;color:#fff;max-width:520px;margin:auto;padding:16px;font-size:20px}"
    "h1{color:#00e5ff;font-size:28px}label{display:block;margin-top:18px;font-weight:600}"
    "input{width:100%;box-sizing:border-box;font-size:20px;padding:12px;margin-top:6px;border-radius:10px;border:2px solid #888;background:#111;color:#fff}"
    "button{margin-top:24px;width:100%;font-size:24px;padding:16px;border-radius:14px;border:0;background:#30d158;color:#000;font-weight:700}"
    ".hint{color:#aaa;font-size:16px;margin-top:4px}.err{background:#ff3b30;padding:12px;border-radius:10px}"
    "</style></head><body>";

static esp_err_t send_form(httpd_req_t *req, const char *err)
{
    char url_esc[200];
    html_escape(CHARM_DEFAULT_BRIDGE_URL, url_esc, sizeof url_esc);
    httpd_resp_set_type(req, "text/html");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_sendstr_chunk(req, PAGE_HEAD);
    httpd_resp_sendstr_chunk(req, s_add_mode ? "<h1>Add a Wi-Fi network</h1>"
                                             "<p class=hint>The charm keeps its other saved networks (up to 5) and bridge settings.</p>"
                                             : "<h1>Hermes charm setup</h1>");
    if (err) {
        char e[256];
        html_escape(err, e, sizeof e);
        httpd_resp_sendstr_chunk(req, "<p class=err>");
        httpd_resp_sendstr_chunk(req, e);
        httpd_resp_sendstr_chunk(req, "</p>");
    }
    httpd_resp_sendstr_chunk(req,
        "<form method=post action=/save autocomplete=off>"
        "<label>Wi-Fi name</label><input name=ssid list=nets maxlength=32 required>"
        "<datalist id=nets>");
    httpd_resp_sendstr_chunk(req, s_scan_opts);
    httpd_resp_sendstr_chunk(req, "</datalist><label>Wi-Fi password</label><input name=pass type=password maxlength=63>");
    if (s_add_mode) {
        httpd_resp_sendstr_chunk(req, "<button type=submit>Add and restart</button></form></body></html>");
        return httpd_resp_sendstr_chunk(req, NULL);
    }
    httpd_resp_sendstr_chunk(req,
        "<label>Bridge address</label><input name=url maxlength=127 required value=\"");
    httpd_resp_sendstr_chunk(req, url_esc);
    httpd_resp_sendstr_chunk(req,
        "\"><div class=hint>Usually leave as is.</div>"
        "<label>Charm key</label><input name=key type=password maxlength=95 required>"
        "<div class=hint>From the bridge setup note (an agent can give it to you).</div>"
        "<label>Bridge fingerprint (optional)</label><input name=fp maxlength=110 placeholder='AB:CD:...'>"
        "<div class=hint>Leave blank and the charm will show it for you to check.</div>"
        "<button type=submit>Save and restart</button></form></body></html>");
    return httpd_resp_sendstr_chunk(req, NULL);
}

static esp_err_t root_get(httpd_req_t *req) { return send_form(req, NULL); }

static void reboot_task(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(2500));
    esp_restart();
}

static esp_err_t save_post(httpd_req_t *req)
{
    if (req->content_len <= 0 || req->content_len > 2048) return send_form(req, "Form too large.");
    char *body = calloc(1, req->content_len + 1);
    if (!body) return ESP_ERR_NO_MEM;
    int got = 0;
    while (got < (int)req->content_len) {
        int r = httpd_req_recv(req, body + got, req->content_len - got);
        if (r <= 0) { free(body); return ESP_FAIL; }
        got += r;
    }
    charm_config_t *c = calloc(1, sizeof *c);
    char *ssid = calloc(1, 33), *pass = calloc(1, 65);
    char fp_raw[128] = {0};
    const char *err = NULL;
    if (!c || !ssid || !pass) { free(body); free(c); free(ssid); free(pass); return ESP_ERR_NO_MEM; }
    charm_config_load(c);   /* ADD to the saved networks; keep bridge settings in add mode */
    if (!form_get(body, "ssid", ssid, 33)) err = "Wi-Fi name missing or too long.";
    if (!form_get(body, "pass", pass, 65) && strstr(body, "pass=")) err = "Wi-Fi password too long.";
    if (!s_add_mode) {
        if (!err && !form_get(body, "url", c->bridge_url, sizeof c->bridge_url)) err = "Bridge address missing.";
        if (!err && !form_get(body, "key", c->charm_key, sizeof c->charm_key)) err = "Charm key missing.";
        form_get(body, "fp", fp_raw, sizeof fp_raw);
    }
    memset(body, 0, req->content_len);
    free(body);
    trim(ssid); trim(c->bridge_url); trim(c->charm_key); trim(fp_raw);
    size_t pl = strlen(pass);
    if (!err && !ssid[0]) err = "Wi-Fi name missing.";
    if (!err && pl > 0 && pl < 8) err = "Wi-Fi password must be 8+ characters (or empty for an open network).";
    if (!s_add_mode) {
        if (!err && strncmp(c->bridge_url, "https://", 8) != 0 && strncmp(c->bridge_url, "http://", 7) != 0)
            err = "Bridge address must start with https://";
        if (!err && strlen(c->charm_key) < 24) err = "Charm key looks too short.";
        if (!err && fp_raw[0] && !charm_fp_normalize(fp_raw, c->cert_fp)) err = "Fingerprint must be 64 hex characters (SHA-256).";
        size_t ul = strlen(c->bridge_url);
        while (ul && c->bridge_url[ul - 1] == '/') c->bridge_url[--ul] = 0;
    }
    if (!err) {
        bool dropped = false;
        charm_wifi_add(c->wifi, &c->n_wifi, ssid, pass, &dropped);
        if (dropped) ESP_LOGW(TAG, "network list full (%d): oldest entry dropped", CHARM_WIFI_MAX);
        if (!c->bridge_url[0]) snprintf(c->bridge_url, sizeof c->bridge_url, "%s", CHARM_DEFAULT_BRIDGE_URL);
    }
    memset(pass, 0, 65);
    free(pass);
    if (err) {
        memset(ssid, 0, 33);
        free(ssid);
        memset(c, 0, sizeof *c);
        free(c);
        return send_form(req, err);
    }
    c->configured = true;
    esp_err_t e = charm_config_save(c);
    char ssid_esc[80];
    html_escape(ssid, ssid_esc, sizeof ssid_esc);
    char masked[40];
    charm_mask_ssid(ssid, masked, sizeof masked);
    ESP_LOGI(TAG, "network %s saved from the portal (%d saved)", masked, c->n_wifi);
    memset(ssid, 0, 33);
    free(ssid);
    memset(c, 0, sizeof *c);
    free(c);
    if (e != ESP_OK) return send_form(req, "Could not save. Try again.");
    httpd_resp_set_type(req, "text/html");
    httpd_resp_sendstr_chunk(req, PAGE_HEAD);
    httpd_resp_sendstr_chunk(req, "<h1>Saved</h1><p>The charm restarts now and joins <b>");
    httpd_resp_sendstr_chunk(req, ssid_esc);
    httpd_resp_sendstr_chunk(req, "</b>. Watch its screen.</p></body></html>");
    httpd_resp_sendstr_chunk(req, NULL);
    ESP_LOGI(TAG, "setup saved, rebooting");
    xTaskCreate(reboot_task, "reboot", 2048, NULL, 5, NULL);
    return ESP_OK;
}

static esp_err_t redirect_any(httpd_req_t *req, httpd_err_code_t code)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://" CHARM_SETUP_AP_IP "/");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, "", 0);
}

/* ------------------------------------------------------------ start */
static void scan_networks(void)
{
    wifi_scan_config_t sc = {0};
    s_scan_opts[0] = 0;
    if (esp_wifi_scan_start(&sc, true) != ESP_OK) return;
    uint16_t n = 16;
    wifi_ap_record_t *recs = calloc(n, sizeof *recs);
    if (!recs) return;
    if (esp_wifi_scan_get_ap_records(&n, recs) == ESP_OK) {
        size_t used = 0;
        for (int i = 0; i < n; i++) {
            char esc[100];
            html_escape((const char *)recs[i].ssid, esc, sizeof esc);
            if (!esc[0]) continue;
            int w = snprintf(s_scan_opts + used, sizeof s_scan_opts - used, "<option value=\"%s\">", esc);
            if (w < 0 || used + w >= sizeof s_scan_opts) break;
            used += w;
        }
    }
    free(recs);
}

#define TRY(x) do { esp_err_t _e = (x); if (_e != ESP_OK) { \
        ESP_LOGE(TAG, "%s failed: %s", #x, esp_err_to_name(_e)); return _e; } } while (0)

/* Idempotent: each stage runs once; a failed stage is retried on the next call
 * (app_main shows an on-screen error and calls again) instead of aborting. */
static esp_err_t portal_bring_up(const char *ap_ssid, const char *ap_pass, bool add);

esp_err_t portal_start(const char *ap_ssid, const char *ap_pass) { return portal_bring_up(ap_ssid, ap_pass, false); }

/* On the road: net.c already owns the STA netif and the Wi-Fi driver; add the AP next to it. */
esp_err_t portal_start_add(const char *ap_ssid, const char *ap_pass) { return portal_bring_up(ap_ssid, ap_pass, true); }

static esp_err_t portal_bring_up(const char *ap_ssid, const char *ap_pass, bool add)
{
    static bool wifi_up, dns_up;
    static httpd_handle_t srv;
    s_add_mode = add;
    if (!wifi_up) {
        static bool netif_done, init_done;
        if (!netif_done) {
            esp_netif_create_default_wifi_ap();
            if (!add) esp_netif_create_default_wifi_sta();
            netif_done = true;
        }
        if (!init_done && !add) {
            wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
            TRY(esp_wifi_init(&wcfg));
        }
        init_done = true;
        if (!add) TRY(esp_wifi_set_storage(WIFI_STORAGE_RAM));
        TRY(esp_wifi_set_mode(WIFI_MODE_APSTA));
        wifi_config_t ap = {0};
        strlcpy((char *)ap.ap.ssid, ap_ssid, sizeof ap.ap.ssid);
        ap.ap.ssid_len = strlen(ap_ssid);
        strlcpy((char *)ap.ap.password, ap_pass, sizeof ap.ap.password);
        ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
        ap.ap.max_connection = 2;
        ap.ap.channel = 6;
        ap.ap.pmf_cfg.required = false;
        TRY(esp_wifi_set_config(WIFI_IF_AP, &ap));
        if (!add) TRY(esp_wifi_start());
        wifi_up = true;
        scan_networks();
        heap_report("after wifi AP start");
    }
    if (!dns_up) {
        if (xTaskCreate(dns_task, "dns", 3072, NULL, 4, NULL) != pdPASS) {
            ESP_LOGE(TAG, "dns task: no memory");
            return ESP_ERR_NO_MEM;
        }
        dns_up = true;
    }
    if (!srv) {
        httpd_config_t hc = HTTPD_DEFAULT_CONFIG();
        hc.max_uri_handlers = 4;
        hc.max_open_sockets = 4;
        hc.lru_purge_enable = true;
        hc.stack_size = 5120;   /* internal: the save handler writes NVS (cache may be disabled) */
        hc.task_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
        esp_err_t e = httpd_start(&srv, &hc);
        if (e != ESP_OK) {
            srv = NULL;
            ESP_LOGE(TAG, "httpd_start failed: %s", esp_err_to_name(e));
            heap_report("httpd_start failed");
            return e;
        }
        httpd_uri_t root = {.uri = "/", .method = HTTP_GET, .handler = root_get};
        httpd_uri_t save = {.uri = "/save", .method = HTTP_POST, .handler = save_post};
        httpd_register_uri_handler(srv, &root);
        httpd_register_uri_handler(srv, &save);
        httpd_register_err_handler(srv, HTTPD_404_NOT_FOUND, redirect_any);  /* captive-portal probes */
        heap_report("after httpd start");
    }
    ESP_LOGI(TAG, "%s portal up: SSID %s, http://" CHARM_SETUP_AP_IP "/", add ? "add-Wi-Fi" : "setup", ap_ssid);   /* password only on screen */
    return ESP_OK;
}
