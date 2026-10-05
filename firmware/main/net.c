/* Wi-Fi STA + HTTPS client for the bridge, with certificate pinning.
 *
 * TLS: the bridge uses a self-signed cert. We do NOT disable verification. Instead a custom
 * mbedtls verify callback accepts the chain only if SHA-256(leaf DER) equals the pin stored in
 * NVS. With no pin yet, we make ONE unauthenticated GET /healthz to learn the fingerprint, show
 * it on screen (trust-on-first-use) and only pin it after the operator holds "Trust". The charm key is
 * never sent before a pin exists. A changed cert => "CERT CHANGED", nothing is sent.
 */
#include "net.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/event_groups.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_http_client.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/sha256.h"
#include "cJSON.h"
#include "bsp/esp-bsp.h"
#include "charm_settings.h"
#include "json_parse.h"
#include "ui.h"
#include "app.h"
#include "heap_report.h"
#include "usb_prov_parse.h"
#include "esp_app_desc.h"
#include "esp_system.h"
#include "nvs.h"
#include "ota.h"
#include "fw_pubkey.h"
#include "mic.h"
#include "voice.h"
#include "json_parse.h"

static const char *TAG = "net";

/* ------------------------------------------------------------------ Wi-Fi */
static EventGroupHandle_t s_wifi_ev;
#define WIFI_UP BIT0

static esp_timer_handle_t s_reconnect;
static int s_backoff_ms = 2000;
static charm_config_t s_cfg;
/* multi-network: each round = scan, then try saved networks (visible ones first, newest first),
 * then the rest (hidden SSIDs). Two failed rounds => app offers the "add Wi-Fi" hotspot. */
static int s_order[CHARM_WIFI_MAX], s_n_order, s_try, s_rounds;
static volatile bool s_scanning, s_had_ip, s_add_mode, s_told_no_known;

static void start_round(void);
static void reconnect_cb(void *arg) { start_round(); }

static void try_current(void)
{
    const charm_wifi_t *w = &s_cfg.wifi[s_order[s_try]];
    char masked[40];
    charm_mask_ssid(w->ssid, masked, sizeof masked);
    ESP_LOGI(TAG, "Wi-Fi trying %d/%d: %s", s_try + 1, s_n_order, masked);
    wifi_config_t sta = {0};
    strlcpy((char *)sta.sta.ssid, w->ssid, sizeof sta.sta.ssid);
    strlcpy((char *)sta.sta.password, w->pass, sizeof sta.sta.password);
    sta.sta.threshold.authmode = w->pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    sta.sta.pmf_cfg.capable = true;
    esp_wifi_set_config(WIFI_IF_STA, &sta);
    memset(&sta, 0, sizeof sta);
    esp_wifi_connect();
}

static void round_failed(void)
{
    s_rounds++;
    int wait = s_add_mode ? 60000 : s_backoff_ms;
    ESP_LOGW(TAG, "no saved Wi-Fi joined (round %d, %d saved), next round in %d s", s_rounds, s_cfg.n_wifi, wait / 1000);
    if (s_rounds >= 2 && !s_told_no_known) {
        s_told_no_known = true;
        app_on_no_known_wifi();
    }
    if (s_backoff_ms < 30000) s_backoff_ms *= 2;
    esp_timer_stop(s_reconnect);
    esp_timer_start_once(s_reconnect, (uint64_t)wait * 1000);
}

static void pick_and_try(const bool *visible)
{
    s_n_order = charm_wifi_order(s_cfg.wifi, s_cfg.n_wifi, visible, s_order);
    s_try = 0;
    if (s_n_order == 0) round_failed();
    else try_current();
}

static void start_round(void)
{
    wifi_scan_config_t sc = {0};
    s_scanning = true;
    if (esp_wifi_scan_start(&sc, false) != ESP_OK) {   /* e.g. portal scanning: just try in order */
        s_scanning = false;
        pick_and_try(NULL);
    }
}

static void scan_done(void)
{
    s_scanning = false;
    bool visible[CHARM_WIFI_MAX] = {0};
    uint16_t n = 20;
    wifi_ap_record_t *recs = calloc(n, sizeof *recs);
    if (recs && esp_wifi_scan_get_ap_records(&n, recs) == ESP_OK) {
        for (int i = 0; i < n; i++)
            for (int j = 0; j < s_cfg.n_wifi; j++)
                if (!strcmp((const char *)recs[i].ssid, s_cfg.wifi[j].ssid)) visible[j] = true;
    } else {
        esp_wifi_clear_ap_list();
    }
    free(recs);
    int nv = 0;
    for (int j = 0; j < s_cfg.n_wifi; j++) nv += visible[j];
    ESP_LOGI(TAG, "scan: %d of %d saved networks visible", nv, s_cfg.n_wifi);
    pick_and_try(visible);
}

static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        start_round();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) {
        if (s_scanning) scan_done();   /* ignore the portal's own scans */
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *d = data;
        ESP_LOGW(TAG, "Wi-Fi disconnected (reason %d)", d ? d->reason : -1);
        xEventGroupClearBits(s_wifi_ev, WIFI_UP);
        app_set_link(LINK_NO_WIFI);
        /* never block the event loop; next network now, new round from a timer */
        if (s_had_ip) {
            s_had_ip = false;
            esp_timer_stop(s_reconnect);
            esp_timer_start_once(s_reconnect, 1000 * 1000);
        } else if (s_n_order && s_try + 1 < s_n_order) {
            s_try++;
            try_current();
        } else {
            round_failed();
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *g = data;
        /* the only IP log on the console, masked to the last octet */
        ESP_LOGI(TAG, "Wi-Fi connected, got IP *.*.*.%d", g ? (int)esp_ip4_addr4(&g->ip_info.ip) : 0);
        s_had_ip = true;
        s_rounds = 0;
        s_backoff_ms = 2000;
        xEventGroupSetBits(s_wifi_ev, WIFI_UP);
        app_set_link(LINK_WIFI_ONLY);
        if (s_add_mode) app_on_known_wifi_back();
    }
}

bool net_wifi_connected(void) { return s_wifi_ev && (xEventGroupGetBits(s_wifi_ev) & WIFI_UP); }
void net_set_add_mode(bool on) { s_add_mode = on; }

#define TRY(x) do { esp_err_t _e = (x); if (_e != ESP_OK) { \
        ESP_LOGE(TAG, "%s failed: %s", #x, esp_err_to_name(_e)); return _e; } } while (0)

/* idempotent; returns an error instead of aborting so app_main can show it and retry */
static esp_err_t wifi_start(const charm_config_t *cfg)
{
    static bool once, inited, started;
    if (!once) {
        s_wifi_ev = xEventGroupCreate();
        const esp_timer_create_args_t ta = {.callback = reconnect_cb, .name = "wifi_rc"};
        esp_timer_create(&ta, &s_reconnect);
        esp_netif_create_default_wifi_sta();
        esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL);
        esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, NULL);
        once = true;
    }
    if (!inited) {
        wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
        TRY(esp_wifi_init(&wcfg));
        inited = true;
    }
    if (started) return ESP_OK;
    /* the Wi-Fi blob logs the SSID ("connected with <ssid>") and lwIP the full IP: keep those quiet;
     * our own lines log masked forms only */
    esp_log_level_set("wifi", ESP_LOG_WARN);
    esp_log_level_set("esp_netif_handlers", ESP_LOG_WARN);
    ESP_LOGI(TAG, "Wi-Fi: %d saved network(s)", cfg->n_wifi);
    TRY(esp_wifi_set_storage(WIFI_STORAGE_RAM));   /* creds live in our NVS namespace only */
    TRY(esp_wifi_set_mode(WIFI_MODE_STA));
    TRY(esp_wifi_start());   /* STA_START -> scan -> try saved networks */
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
    started = true;
    heap_report("after wifi STA start");
    return ESP_OK;
}

/* ------------------------------------------------------------------ TLS pin */
static uint8_t s_pin[32];
static bool s_have_pin, s_learn_mode, s_learned, s_pin_mismatch;
static uint8_t s_seen[32];
static const mbedtls_x509_crt s_dummy_ca;   /* mbedtls needs a non-NULL CA chain for VERIFY_REQUIRED */

static int pin_verify_cb(void *ctx, mbedtls_x509_crt *crt, int depth, uint32_t *flags)
{
    if (depth > 0) {   /* only the leaf matters: it is pinned exactly */
        *flags = 0;
        return 0;
    }
    uint8_t h[32];
    mbedtls_sha256(crt->raw.p, crt->raw.len, h, 0);
    memcpy(s_seen, h, 32);
    if (s_learn_mode) {
        s_learned = true;
        *flags = 0;
    } else if (s_have_pin && memcmp(h, s_pin, 32) == 0) {
        static bool logged;
        if (!logged) { logged = true; ESP_LOGI(TAG, "TLS: bridge cert matches the pinned SHA-256"); }
        *flags = 0;
    } else {
        ESP_LOGW(TAG, "TLS: bridge cert does NOT match the pin - nothing sent");
        s_pin_mismatch = true;
        *flags |= MBEDTLS_X509_BADCERT_NOT_TRUSTED;
    }
    return 0;
}

static esp_err_t pin_attach(void *conf)
{
    mbedtls_ssl_config *c = (mbedtls_ssl_config *)conf;
    mbedtls_ssl_conf_authmode(c, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(c, (mbedtls_x509_crt *)&s_dummy_ca, NULL);
    mbedtls_ssl_conf_verify(c, pin_verify_cb, NULL);
    return ESP_OK;
}

static void hex_of(const uint8_t *b, char *out, bool colons)
{
    static const char *H = "0123456789ABCDEF";
    int n = 0;
    for (int i = 0; i < 32; i++) {
        out[n++] = colons ? H[b[i] >> 4] : (char)(H[b[i] >> 4] | 0x20);
        out[n++] = colons ? H[b[i] & 15] : (char)(H[b[i] & 15] | 0x20);
        if (colons && i < 31) out[n++] = ':';
    }
    out[n] = 0;
}

static bool pin_from_hex(const char *hex)
{
    if (strlen(hex) != 64) return false;
    for (int i = 0; i < 32; i++) {
        unsigned v;
        if (sscanf(hex + 2 * i, "%2x", &v) != 1) return false;
        s_pin[i] = (uint8_t)v;
    }
    return true;
}

/* ------------------------------------------------------------------ HTTP */
static char s_mac[18];
static bool s_https;

typedef struct { char *buf; int len, cap; } rx_t;

static esp_err_t http_ev(esp_http_client_event_t *e)
{
    rx_t *rx = e->user_data;
    if (e->event_id == HTTP_EVENT_ON_DATA && rx && e->data_len > 0) {
        int room = rx->cap - 1 - rx->len;
        int n = e->data_len < room ? e->data_len : room;
        if (n > 0) { memcpy(rx->buf + rx->len, e->data, n); rx->len += n; }
        rx->buf[rx->len] = 0;
    }
    return ESP_OK;
}

static char *s_rx;   /* PSRAM response buffer */

typedef enum { REQ_OK, REQ_HTTP_ERR, REQ_TRANSPORT, REQ_PIN } req_res_t;

/* Returns REQ_*; *status gets HTTP status; body in s_rx. auth=false only for the TOFU probe. */
static req_res_t http_req(const char *method, const char *path, const char *body, bool auth, int *status)
{
    char url[256];
    snprintf(url, sizeof url, "%s%s", s_cfg.bridge_url, path);
    rx_t rx = {.buf = s_rx, .len = 0, .cap = CHARM_HTTP_RX_MAX};
    s_rx[0] = 0;
    esp_http_client_config_t hc = {
        .url = url,
        .timeout_ms = CHARM_HTTP_TIMEOUT_MS,
        .event_handler = http_ev,
        .user_data = &rx,
        .buffer_size = 2048,
        .buffer_size_tx = 1024,
        .disable_auto_redirect = true,
        .keep_alive_enable = false,
    };
    if (s_https) {
        hc.crt_bundle_attach = pin_attach;
        hc.skip_cert_common_name_check = true;   /* identity = exact leaf pin, not hostname */
    }
    esp_http_client_handle_t c = esp_http_client_init(&hc);
    if (!c) return REQ_TRANSPORT;
    esp_http_client_set_method(c, !strcmp(method, "POST") ? HTTP_METHOD_POST : HTTP_METHOD_GET);
    esp_http_client_set_header(c, "Accept", "application/json");
    esp_http_client_set_header(c, "User-Agent", "hermes-charm/" CHARM_FW_VERSION);
    if (auth) {
        char bearer[128];
        snprintf(bearer, sizeof bearer, "Bearer %s", s_cfg.charm_key);
        esp_http_client_set_header(c, "Authorization", bearer);
        esp_http_client_set_header(c, "X-Charm-Device", s_mac);
        memset(bearer, 0, sizeof bearer);
    }
    if (body) {
        esp_http_client_set_header(c, "Content-Type", "application/json");
        esp_http_client_set_post_field(c, body, strlen(body));
    }
    s_pin_mismatch = false;
    esp_err_t err = esp_http_client_perform(c);
    *status = esp_http_client_get_status_code(c);
    esp_http_client_cleanup(c);
    if (s_pin_mismatch) return REQ_PIN;
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "%s %s: %s", method, path, esp_err_to_name(err));
        return REQ_TRANSPORT;
    }
    return (*status >= 200 && *status < 300) ? REQ_OK : REQ_HTTP_ERR;
}

static bool s_bridge_ok_once;
/* update link indicator from a request result; returns true if OK */
static bool track(req_res_t r, int status)
{
    if (r == REQ_OK) {
        app_set_link(LINK_BRIDGE_OK);
        if (!s_bridge_ok_once) { s_bridge_ok_once = true; ota_mark_good(); }   /* probation ends: pin OK + key accepted */
        return true;
    }
    if (r == REQ_PIN) app_set_link(LINK_PIN_MISMATCH);
    else if (r == REQ_HTTP_ERR && status == 401) app_set_link(LINK_AUTH_FAIL);
    else if (r == REQ_TRANSPORT) app_set_link(LINK_BRIDGE_DOWN);
    else app_set_link(LINK_BRIDGE_OK);   /* bridge answered, just not 2xx */
    return false;
}

/* ------------------------------------------------------------------ commands */
typedef enum { CMD_OPEN, CMD_CLOSE, CMD_REPLY, CMD_APPROVE, CMD_TRUST, CMD_OTA_CHECK, CMD_OTA_INSTALL,
               CMD_MIC_TEST, CMD_STT, CMD_STT_STREAM, CMD_NEW_CHAT, CMD_AUTO_UPDATE } cmd_type_t;
typedef struct {
    cmd_type_t type;
    int agent;
    bool yes, hold;
    char text[64];
    char approval_id[CHARM_APPROVAL_ID_MAX];
} cmd_t;
static QueueHandle_t s_q;

static void push(const cmd_t *c)
{
    if (s_q && xQueueSend(s_q, c, 0) != pdTRUE) ESP_LOGW(TAG, "cmd queue full");
}
void net_cmd_open_thread(int a) { cmd_t c = {.type = CMD_OPEN, .agent = a}; push(&c); }
void net_cmd_close_thread(void) { cmd_t c = {.type = CMD_CLOSE}; push(&c); }
void net_cmd_reply(int a, const char *t)
{
    cmd_t c = {.type = CMD_REPLY, .agent = a};
    strlcpy(c.text, t, sizeof c.text);
    push(&c);
}
void net_cmd_approval(const char *id, bool yes, bool hold)
{
    cmd_t c = {.type = CMD_APPROVE, .yes = yes, .hold = hold};
    strlcpy(c.approval_id, id, sizeof c.approval_id);
    push(&c);
}
void net_cmd_trust(bool t) { cmd_t c = {.type = CMD_TRUST, .yes = t}; push(&c); }
void net_cmd_ota_check(void) { cmd_t c = {.type = CMD_OTA_CHECK, .yes = true}; push(&c); }
void net_cmd_ota_install(void) { cmd_t c = {.type = CMD_OTA_INSTALL}; push(&c); }
void net_cmd_mic_test(bool guided) { cmd_t c = {.type = CMD_MIC_TEST, .yes = guided}; push(&c); }
/* voice: n = samples in voice_pcm(); used when the stream could not start (whole clip after recording) */
bool net_cmd_stt(int agent, int n)   /* voice task: may wait for room in the queue */
{
    cmd_t c = {.type = CMD_STT, .agent = agent};
    snprintf(c.text, sizeof c.text, "%d", n);
    return s_q && xQueueSend(s_q, &c, pdMS_TO_TICKS(3000)) == pdTRUE;
}
/* voice task, recording just started: stream it while the operator talks */
bool net_cmd_stt_stream(int agent)
{
    cmd_t c = {.type = CMD_STT_STREAM, .agent = agent};
    return s_q && xQueueSend(s_q, &c, pdMS_TO_TICKS(200)) == pdTRUE;
}
void net_cmd_new_chat(int agent) { cmd_t c = {.type = CMD_NEW_CHAT, .agent = agent}; push(&c); }
void net_cmd_set_auto_update(bool on) { cmd_t c = {.type = CMD_AUTO_UPDATE, .yes = on}; push(&c); }

/* ------------------------------------------------------------------ bridge work */
static int s_cursor = -1;
static int s_open = -1;
static agent_info_t s_agents[CHARM_AGENT_COUNT];
static thread_t *s_thread;
static inbox_item_t *s_items;
#define INBOX_BATCH 10

static void fetch_agents(void)
{
    int st;
    if (!track(http_req("GET", "/v1/agents", NULL, true, &st), st)) return;
    int cur = -1;
    if (charm_parse_agents(s_rx, s_agents, &cur)) {
        static int last_ready = -1;
        int ready = 0;
        for (int i = 0; i < CHARM_AGENT_COUNT; i++) ready += s_agents[i].health == HEALTH_READY;
        if (ready != last_ready) {
            last_ready = ready;
            ESP_LOGI(TAG, "agents: %d on the dial, %d ready", CHARM_AGENT_COUNT, ready);
        }
        if (s_cursor < 0 && cur >= 0) s_cursor = cur;   /* boot: don't re-alert old items */
        UI_LOCK();
        ui_update_agents(s_agents, CHARM_AGENT_COUNT);
        UI_UNLOCK();
    }
}

static void fetch_thread(int idx, bool mark_read)
{
    if (idx < 0) return;
    char path[96];
    snprintf(path, sizeof path, "/v1/threads/%s?limit=%d%s", CHARM_DIAL[idx].id, CHARM_THREAD_MAX,
             mark_read ? "&mark_read=true" : "");
    int st;
    if (!track(http_req("GET", path, NULL, true, &st), st)) return;
    if (charm_parse_thread(s_rx, idx, s_thread)) {
        UI_LOCK();
        ui_update_thread(s_thread);
        UI_UNLOCK();
    }
}

static void poll_inbox(void)
{
    if (s_cursor < 0) { fetch_agents(); if (s_cursor < 0) return; }
    char path[64];
    snprintf(path, sizeof path, "/v1/inbox?since=%d&limit=%d", s_cursor, INBOX_BATCH);
    int st;
    if (!track(http_req("GET", path, NULL, true, &st), st)) return;
    int n = 0, cur = s_cursor;
    if (!charm_parse_inbox(s_rx, s_items, INBOX_BATCH, &n, &cur)) return;
    bool any = cur != s_cursor;
    s_cursor = cur;
    int alert_idx = -1;
    const char *alert_text = NULL;
    for (int i = 0; i < n; i++) {
        int ai = s_items[i].agent_idx;
        ESP_LOGI(TAG, "inbox: #%d from %s, %s, %d chars%s", s_items[i].id,
                 ai >= 0 ? CHARM_DIAL[ai].id : "(not on dial)", s_items[i].kind,
                 (int)strlen(s_items[i].text), s_items[i].needs_you ? ", needs you" : "");
        if (s_items[i].needs_you) { alert_idx = s_items[i].agent_idx; alert_text = s_items[i].text; }
    }
    if (any) fetch_agents();
    if (alert_idx >= 0) app_alert(alert_idx, alert_text);   /* wakes screen + visual flash */
}

static void toast(const char *msg)
{
    UI_LOCK();
    ui_toast(msg);
    UI_UNLOCK();
}

static void do_reply(int idx, const char *text)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "text", text);
    char *body = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    char path[64];
    snprintf(path, sizeof path, "/v1/threads/%s/message", CHARM_DIAL[idx].id);
    int st;
    req_res_t r = http_req("POST", path, body, true, &st);
    cJSON_free(body);
    if (!track(r, st)) toast(st == 429 ? "Slow down a little" : "Not sent - bridge problem");
    fetch_thread(idx, true);
}

static void do_approval(const cmd_t *c)
{
    char body[96], path[96];
    snprintf(body, sizeof body, "{\"decision\":\"%s\",\"hold_confirmed\":%s}", c->yes ? "yes" : "no",
             c->hold ? "true" : "false");
    snprintf(path, sizeof path, "/v1/approvals/%s", c->approval_id);
    int st;
    req_res_t r = http_req("POST", path, body, true, &st);
    track(r, st);
    if (r == REQ_OK) toast(c->yes ? "YES sent" : "NO sent");
    else if (st == 409) toast("Already answered");
    else if (st == 428) toast("Hold Yes to confirm");
    else if (st == 429) toast("Too many answers - wait a minute");
    else toast("Not sent - try again");
    if (s_open >= 0) fetch_thread(s_open, true);
    fetch_agents();
}

/* trust-on-first-use; returns true once a pin is in place */
static bool ensure_pin(void)
{
    if (!s_https || s_have_pin) return true;
    s_learn_mode = true;
    s_learned = false;
    int st;
    http_req("GET", "/healthz", NULL, false, &st);   /* no secrets on this request */
    s_learn_mode = false;
    if (!s_learned) { app_set_link(LINK_BRIDGE_DOWN); return false; }
    uint8_t seen[32];
    memcpy(seen, s_seen, 32);
    char fp[100];
    hex_of(seen, fp, true);
    UI_LOCK();
    ui_show_trust(fp);
    UI_UNLOCK();
    app_keep_awake(true);
    for (;;) {   /* wait for the operator's decision */
        cmd_t c;
        if (xQueueReceive(s_q, &c, portMAX_DELAY) != pdTRUE || c.type != CMD_TRUST) continue;
        app_keep_awake(false);
        if (c.yes) {
            char hex[65];
            hex_of(seen, hex, false);
            charm_config_set_fp(hex);
            memcpy(s_pin, seen, 32);
            s_have_pin = true;
            UI_LOCK();
            ui_show_dial();
            UI_UNLOCK();
            return true;
        }
        UI_LOCK();
        ui_show_message("Not trusted", "Nothing was sent. Ask an agent to check the bridge, then hold the screen 5 s to redo setup.");
        UI_UNLOCK();
        vTaskDelay(portMAX_DELAY);
    }
}


/* ------------------------------------------------------------------ voice -> text (bridge /v1/stt) */
static char s_transcript[CHARM_VOICE_TEXT_MAX + 1];

/* POST a binary body (PSRAM ok) with streaming writes; response JSON lands in s_rx */
static req_res_t http_upload(const char *path, const uint8_t *data, size_t len, int *status)
{
    char url[256];
    snprintf(url, sizeof url, "%s%s", s_cfg.bridge_url, path);
    esp_http_client_config_t hc = {
        .url = url, .method = HTTP_METHOD_POST, .timeout_ms = 45000, .buffer_size = 2048,
        .buffer_size_tx = 1024, .disable_auto_redirect = true, .keep_alive_enable = false,
    };
    if (s_https) { hc.crt_bundle_attach = pin_attach; hc.skip_cert_common_name_check = true; }
    esp_http_client_handle_t c = esp_http_client_init(&hc);
    *status = 0;
    if (!c) return REQ_TRANSPORT;
    char bearer[128];
    snprintf(bearer, sizeof bearer, "Bearer %s", s_cfg.charm_key);
    esp_http_client_set_header(c, "Authorization", bearer);
    memset(bearer, 0, sizeof bearer);
    esp_http_client_set_header(c, "X-Charm-Device", s_mac);
    esp_http_client_set_header(c, "User-Agent", "hermes-charm/" CHARM_FW_VERSION);
    esp_http_client_set_header(c, "Content-Type", "application/octet-stream");
    esp_http_client_set_header(c, "Accept", "application/json");
    s_pin_mismatch = false;
    s_rx[0] = 0;
    esp_err_t e = esp_http_client_open(c, (int)len);
    size_t off = 0;
    while (e == ESP_OK && off < len) {
        int chunk = len - off > 4096 ? 4096 : (int)(len - off);
        int w = esp_http_client_write(c, (const char *)data + off, chunk);
        if (w <= 0) { e = ESP_FAIL; break; }
        off += w;
    }
    if (e == ESP_OK && esp_http_client_fetch_headers(c) >= 0) {
        *status = esp_http_client_get_status_code(c);
        int got = 0, r;
        while (got < CHARM_HTTP_RX_MAX - 1 && (r = esp_http_client_read(c, s_rx + got, CHARM_HTTP_RX_MAX - 1 - got)) > 0)
            got += r;
        s_rx[got] = 0;
    } else if (e == ESP_OK) {
        e = ESP_FAIL;
    }
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
    if (s_pin_mismatch) return REQ_PIN;
    if (e != ESP_OK) { ESP_LOGW(TAG, "POST %s: upload failed after %u of %u bytes", path, (unsigned)off, (unsigned)len); return REQ_TRANSPORT; }
    return (*status >= 200 && *status < 300) ? REQ_OK : REQ_HTTP_ERR;
}

/* transcript in s_rx (or an error) -> send it straight away; the thread shows it as the operator's message */
static void stt_finish(int agent, req_res_t r, int st, int ms, int n, const char *how)
{
    char err[64] = "";
    track(r, st);
    s_transcript[0] = 0;
    if (r == REQ_OK) {
        cJSON *j = cJSON_Parse(s_rx);
        cJSON *t = j ? cJSON_GetObjectItem(j, "text") : NULL;
        if (cJSON_IsString(t)) charm_sanitize_text(t->valuestring, s_transcript, sizeof s_transcript);
        else snprintf(err, sizeof err, "bad reply from the bridge");
        cJSON_Delete(j);
        char *p = s_transcript;
        while (*p == ' ') p++;
        if (p != s_transcript) memmove(s_transcript, p, strlen(p) + 1);
    } else if (st == 429) snprintf(err, sizeof err, "too many tries - wait a few minutes");
    else if (st == 503) snprintf(err, sizeof err, "speech service is down");
    else if (r == REQ_PIN) snprintf(err, sizeof err, "bridge certificate changed");
    else if (st) snprintf(err, sizeof err, "bridge said HTTP %d", st);
    else snprintf(err, sizeof err, "couldn't reach the bridge");
    ESP_LOGI(TAG, "voice: %.1f s clip (%s) -> %s%d chars, %d ms after stop", n / 16000.0, how,
             err[0] ? "error, " : "", (int)strlen(s_transcript), ms);
    UI_LOCK();
    ui_talk_state(0, 0, 0);
    if (err[0]) {
        char msg[96];
        snprintf(msg, sizeof msg, "Not sent: %s", err);
        ui_toast(msg);
    } else if (!s_transcript[0]) {
        ui_toast("Didn't catch that");
    } else {
        ui_voice_sent(agent, s_transcript);       /* "You: ..." right away */
    }
    UI_UNLOCK();
    if (!err[0] && s_transcript[0]) {
        int64_t t0 = esp_timer_get_time();
        do_reply(agent, s_transcript);
        ESP_LOGI(TAG, "voice: sent %d chars to %s in %d ms", (int)strlen(s_transcript), CHARM_DIAL[agent].id,
                 (int)((esp_timer_get_time() - t0) / 1000));
    }
    memset(s_transcript, 0, sizeof s_transcript);
}

static void do_stt(int agent, int n)   /* whole clip after recording (fallback path) */
{
    char path[80];
    snprintf(path, sizeof path, "/v1/stt?agent=%s", CHARM_DIAL[agent].id);
    int st = 0;
    int64_t t0 = esp_timer_get_time();
    esp_wifi_set_ps(WIFI_PS_NONE);
    req_res_t r = http_upload(path, (const uint8_t *)voice_pcm(), (size_t)n * 2, &st);
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
    voice_done();                                     /* audio zeroed, mic free again */
    stt_finish(agent, r, st, (int)((esp_timer_get_time() - t0) / 1000), n, "upload");
}

/* Stream the clip while the operator talks: chunked POST, 8 KB (256 ms) per chunk. Returns:
 * REQ_OK etc. with the reply in s_rx; *aborted = the operator cancelled / clip dropped; *fallback = the stream
 * failed before the end (the clip is still in PSRAM: upload it whole). */
#define STREAM_CHUNK 8192
static req_res_t stt_stream(const char *path, int *status, bool *aborted, bool *fallback, int64_t *t_stop)
{
    *status = 0; *aborted = false; *fallback = false; *t_stop = 0;
    char url[256];
    snprintf(url, sizeof url, "%s%s", s_cfg.bridge_url, path);
    esp_http_client_config_t hc = {
        .url = url, .method = HTTP_METHOD_POST, .timeout_ms = 45000, .buffer_size = 2048,
        .buffer_size_tx = 1024, .disable_auto_redirect = true, .keep_alive_enable = false,
    };
    if (s_https) { hc.crt_bundle_attach = pin_attach; hc.skip_cert_common_name_check = true; }
    uint8_t *stage = heap_caps_malloc(STREAM_CHUNK + 16, MALLOC_CAP_SPIRAM);
    esp_http_client_handle_t c = stage ? esp_http_client_init(&hc) : NULL;
    if (!c) { heap_caps_free(stage); *fallback = true; return REQ_TRANSPORT; }
    char bearer[128];
    snprintf(bearer, sizeof bearer, "Bearer %s", s_cfg.charm_key);
    esp_http_client_set_header(c, "Authorization", bearer);
    memset(bearer, 0, sizeof bearer);
    esp_http_client_set_header(c, "X-Charm-Device", s_mac);
    esp_http_client_set_header(c, "User-Agent", "hermes-charm/" CHARM_FW_VERSION);
    esp_http_client_set_header(c, "Content-Type", "application/octet-stream");
    esp_http_client_set_header(c, "Accept", "application/json");
    s_pin_mismatch = false;
    s_rx[0] = 0;
    esp_err_t e = esp_http_client_open(c, -1);        /* -1 = Transfer-Encoding: chunked (framing is ours) */
    const uint8_t *pcm = (const uint8_t *)voice_pcm();
    int sent = 0;                                     /* bytes */
    bool done = false;
    while (e == ESP_OK && !done) {
        voice_outcome_t oc = voice_outcome();         /* read first: SEND means the count below is final */
        int avail = voice_samples() * 2;
        if (oc == VOICE_DROP) { *aborted = true; break; }
        int todo = avail - sent;
        if (todo >= STREAM_CHUNK || (oc == VOICE_SEND && todo > 0)) {
            int len = todo > STREAM_CHUNK ? STREAM_CHUNK : todo;
            int h = snprintf((char *)stage, 16, "%x\r\n", len);
            memcpy(stage + h, pcm + sent, len);
            memcpy(stage + h + len, "\r\n", 2);
            if (esp_http_client_write(c, (const char *)stage, h + len + 2) != h + len + 2) { e = ESP_FAIL; break; }
            sent += len;
        } else if (oc == VOICE_SEND) {
            if (!*t_stop) *t_stop = esp_timer_get_time();
            if (esp_http_client_write(c, "0\r\n\r\n", 5) != 5) { e = ESP_FAIL; break; }
            done = true;
        } else {
            vTaskDelay(pdMS_TO_TICKS(40));
        }
        if (oc == VOICE_SEND && !*t_stop) *t_stop = esp_timer_get_time();
    }
    if (done && esp_http_client_fetch_headers(c) >= 0) {
        *status = esp_http_client_get_status_code(c);
        int got = 0, r;
        while (got < CHARM_HTTP_RX_MAX - 1 && (r = esp_http_client_read(c, s_rx + got, CHARM_HTTP_RX_MAX - 1 - got)) > 0)
            got += r;
        s_rx[got] = 0;
    } else if (done) {
        e = ESP_FAIL;
    }
    esp_http_client_close(c);                         /* on abort: no final chunk, the bridge drops it */
    esp_http_client_cleanup(c);
    heap_caps_free(stage);
    if (*aborted) return REQ_TRANSPORT;
    if (s_pin_mismatch) return REQ_PIN;
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "voice: stream failed after %d bytes%s", sent, done ? " (no reply)" : ", uploading whole clip");
        if (!done) *fallback = true;
        return REQ_TRANSPORT;
    }
    return (*status >= 200 && *status < 300) ? REQ_OK : REQ_HTTP_ERR;
}

static void do_stt_stream(int agent)
{
    char path[80];
    snprintf(path, sizeof path, "/v1/stt?agent=%s", CHARM_DIAL[agent].id);
    int st;
    bool aborted, fallback;
    int64_t t_stop;
    if (voice_outcome() == VOICE_DROP) { voice_done(); return; }   /* dropped before we got here */
    esp_wifi_set_ps(WIFI_PS_NONE);                    /* full-speed Wi-Fi only while voice is in flight */
    req_res_t r = stt_stream(path, &st, &aborted, &fallback, &t_stop);
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
    if (aborted) { ESP_LOGI(TAG, "voice: stream abandoned (clip dropped)"); voice_done(); return; }
    if (fallback) {
        while (voice_outcome() == VOICE_PENDING) vTaskDelay(pdMS_TO_TICKS(50));   /* recording still going */
        if (voice_outcome() == VOICE_DROP) { voice_done(); return; }
        do_stt(agent, voice_samples());
        return;
    }
    int n = voice_samples();
    voice_done();
    stt_finish(agent, r, st, t_stop ? (int)((esp_timer_get_time() - t_stop) / 1000) : -1, n, "streamed");
}

/* hold "New chat": the bridge starts a fresh conversation for this agent */
static void do_new_chat(int agent)
{
    char path[64];
    snprintf(path, sizeof path, "/v1/threads/%s/new", CHARM_DIAL[agent].id);
    int st;
    req_res_t r = http_req("POST", path, "{}", true, &st);
    track(r, st);
    ESP_LOGI(TAG, "new chat with %s: HTTP %d", CHARM_DIAL[agent].id, st);
    if (r == REQ_OK) toast("New chat started");
    else if (st == 409) toast("Answer the question first");
    else if (st == 404) toast("Bridge too old for New chat");
    else toast("New chat failed - try again");
    fetch_thread(agent, true);
}

/* ------------------------------------------------------------------ OTA from the bridge */
static fw_manifest_t s_fw;          /* verified offer (valid when s_fw_ok) */
static bool s_fw_ok;
static int64_t s_last_fw_check;
static char s_auto_tried[24];       /* auto-install: version already attempted this boot */
#define FW_CHECK_EVERY_US (6LL * 3600 * 1000 * 1000)

static void about_refresh(void)
{
    char info[256];
    const char *run = esp_app_get_description()->version;
    int n = snprintf(info, sizeof info, "Firmware %s (%s%s)\n", run, ota_running_label(),
                     ota_on_probation() ? ", on trial" : "");
    if (s_fw_ok)
        snprintf(info + n, sizeof info - n, "Update %s ready\n%s", s_fw.version, s_fw.notes);
    else
        snprintf(info + n, sizeof info - n, "No update waiting");
    bool au = ota_get_auto();
    UI_LOCK();
    ui_set_auto_update(au);
    ui_set_about_info(info);
    ui_set_update_offer(s_fw_ok ? s_fw.version : NULL);
    UI_UNLOCK();
}

/* GET /v1/firmware/latest -> verified offer. Returns true if an installable update is waiting. */
static bool check_update(bool user)
{
    s_last_fw_check = esp_timer_get_time();
    int st;
    req_res_t r = http_req("GET", "/v1/firmware/latest", NULL, true, &st);
    track(r, st);
    bool was = s_fw_ok;
    s_fw_ok = false;
    if (r == REQ_HTTP_ERR && st == 404) {
        static bool told;
        if (!told || user) { told = true; ESP_LOGI(TAG, "ota: no update offered by the bridge"); }
    } else if (r == REQ_OK) {
        fwm_res_t res = fw_manifest_parse(s_rx, &s_fw);
        if (res == FWM_OK)
            res = fw_manifest_check(&s_fw, esp_app_get_description()->version, ota_blocked_version(),
                                    ota_slot_size(), FW_PUBKEY_DER, sizeof FW_PUBKEY_DER);
        if (res == FWM_OK) {
            s_fw_ok = true;
            if (!was || user) ESP_LOGI(TAG, "ota: update %s offered (%lu bytes, signature OK)", s_fw.version, (unsigned long)s_fw.size);
            if (!was) toast(ota_get_auto() ? "Update ready - installs when idle" : "Update ready - tap the top line");
        } else if (res == FWM_NOT_NEWER) {
            if (user) ESP_LOGI(TAG, "ota: bridge offers %s, not newer", s_fw.version);
        } else {
            ESP_LOGW(TAG, "ota: bridge offer refused: %s", fwm_res_str(res));
        }
    }
    about_refresh();
    return s_fw_ok;
}

static void ota_fail(const char *why)
{
    ota_writer_abort();
    ESP_LOGW(TAG, "ota: update failed: %s", why);
    char body[160];
    snprintf(body, sizeof body, "%s\nNothing changed.", why);
    UI_LOCK();
    ui_show_message("Update failed", body);
    UI_UNLOCK();
    app_keep_awake(false);
    vTaskDelay(pdMS_TO_TICKS(5000));
    UI_LOCK();
    ui_show_dial();
    UI_UNLOCK();
}

static void ota_progress(const char *ver, int pct)
{
    char title[48], body[96];
    snprintf(title, sizeof title, "Updating to %s", ver);
    snprintf(body, sizeof body, "%d%%\nKeep the charm near Wi-Fi.\nIt restarts by itself.", pct);
    UI_LOCK();
    ui_show_message(title, body);
    UI_UNLOCK();
}

static void do_ota(void)
{
    /* fresh manifest + signature check right before installing */
    if (!check_update(true)) { ota_fail("No valid update on the bridge"); return; }
    fw_manifest_t m = s_fw;
    app_keep_awake(true);
    ota_progress(m.version, 0);
    heap_report("ota: start");
    char url[256], path[64], err[96] = "";
    snprintf(path, sizeof path, "/v1/firmware/%s.bin", m.version);
    snprintf(url, sizeof url, "%s%s", s_cfg.bridge_url, path);
    esp_http_client_config_t hc = {
        .url = url, .timeout_ms = 15000, .buffer_size = 4096, .buffer_size_tx = 1024,
        .disable_auto_redirect = true, .keep_alive_enable = false,
    };
    if (s_https) { hc.crt_bundle_attach = pin_attach; hc.skip_cert_common_name_check = true; }
    esp_http_client_handle_t c = esp_http_client_init(&hc);
    if (!c) { ota_fail("No memory for the download"); return; }
    char bearer[128];
    snprintf(bearer, sizeof bearer, "Bearer %s", s_cfg.charm_key);
    esp_http_client_set_header(c, "Authorization", bearer);
    memset(bearer, 0, sizeof bearer);
    esp_http_client_set_header(c, "X-Charm-Device", s_mac);
    esp_http_client_set_header(c, "User-Agent", "hermes-charm/" CHARM_FW_VERSION);
    uint8_t *buf = heap_caps_malloc(4096, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!buf) buf = heap_caps_malloc(4096, MALLOC_CAP_SPIRAM);   /* esp_flash_write bounces it */
    s_pin_mismatch = false;
    esp_err_t e = buf ? esp_http_client_open(c, 0) : ESP_ERR_NO_MEM;
    int64_t len = e == ESP_OK ? esp_http_client_fetch_headers(c) : -1;
    int status = esp_http_client_get_status_code(c);
    bool ok = false;
    if (s_pin_mismatch) snprintf(err, sizeof err, "Bridge certificate changed");
    else if (e != ESP_OK) snprintf(err, sizeof err, "Can't reach the bridge (%s)", esp_err_to_name(e));
    else if (status != 200) snprintf(err, sizeof err, "Bridge said HTTP %d", status);
    else if (len != (int64_t)m.size) snprintf(err, sizeof err, "Size %lld, expected %lu", (long long)len, (unsigned long)m.size);
    else if (ota_writer_begin(&m, err, sizeof err) == ESP_OK) {
        int last_pct = 0;
        for (;;) {
            int n = esp_http_client_read(c, (char *)buf, 4096);
            if (n < 0) { snprintf(err, sizeof err, "Download interrupted"); break; }
            if (n == 0) {
                if (esp_http_client_is_complete_data_received(c) || ota_writer_written() == m.size) ok = true;
                else snprintf(err, sizeof err, "Download stopped early");
                break;
            }
            if (ota_writer_write(buf, n, err, sizeof err) != ESP_OK) break;
            int pct = (int)((uint64_t)ota_writer_written() * 100 / m.size);
            if (pct >= last_pct + 5) { last_pct = pct; ota_progress(m.version, pct); }
        }
        if (ok && ota_writer_finish(err, sizeof err) != ESP_OK) ok = false;
    }
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
    heap_caps_free(buf);
    heap_report("ota: end");
    if (!ok) { ota_fail(err[0] ? err : "Unknown error"); return; }
    UI_LOCK();
    ui_show_message("Update installed", "Restarting into the new version...");
    UI_UNLOCK();
    vTaskDelay(pdMS_TO_TICKS(1500));
    esp_restart();
}

/* ------------------------------------------------------------------ mic self-test */
static void mic_phase(int phase, int secs)
{
    char body[128];
    UI_LOCK();
    if (phase == 0) ui_show_message("Mic check", "Checking the microphones...");
    else if (phase == 1) ui_show_message("Mic check", "Stay quiet for a moment...");
    else if (phase == 2) {
        snprintf(body, sizeof body, "Speak now:\n\"Hello charm,\nthis is a test\"\n\n%d", secs);
        ui_show_message("Mic check", body);
    }
    UI_UNLOCK();
}

static void diag_get(const char *key, char *out, size_t n)
{
    nvs_handle_t h;
    out[0] = 0;
    if (nvs_open("charm_diag", NVS_READONLY, &h) != ESP_OK) return;
    size_t len = n;
    if (nvs_get_str(h, key, out, &len) != ESP_OK) out[0] = 0;
    nvs_close(h);
}

static void diag_put(const char *key, const char *v)
{
    nvs_handle_t h;
    if (nvs_open("charm_diag", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_str(h, key, v);
    nvs_commit(h);
    nvs_close(h);
}

/* guided: the operator asked for it (About -> Mic check) and sees prompts; else a quiet background check */
static void do_mic_test(bool guided)
{
    mic_result_t r;
    if (guided) app_keep_awake(true);
    esp_err_t e = mic_selftest(guided, &r, guided ? mic_phase : NULL);
    if (!guided) return;
    char body[200];
    if (e == ESP_OK)
        snprintf(body, sizeof body, "%s\nMic 1: %.0f dB  Mic 2: %.0f dB\n(quiet %.0f / voice %.0f)", r.verdict,
                 r.rms_db[0], r.rms_db[1], r.quiet_db[0], r.speech_db[0]);
    else
        snprintf(body, sizeof body, "%s", r.verdict);
    UI_LOCK();
    ui_show_message(r.voice_seen ? "Mic check: OK" : "Mic check", body);
    UI_UNLOCK();
    vTaskDelay(pdMS_TO_TICKS(8000));
    app_keep_awake(false);
    UI_LOCK();
    ui_show_dial();
    UI_UNLOCK();
}

static void net_task(void *arg)
{
    bool shown_dial = false, shown_mismatch = false, mic_auto_done = false;
    int64_t last_agents = 0, online_at = 0;
    for (;;) {
        if (!net_wifi_connected()) {
            xEventGroupWaitBits(s_wifi_ev, WIFI_UP, pdFALSE, pdTRUE, pdMS_TO_TICKS(2000));
            continue;
        }
        if (!s_cfg.charm_key[0]) {   /* Wi-Fi only (USB setup without a key): no bridge traffic */
            static bool told;
            if (!told) {
                told = true;
                ESP_LOGW(TAG, "Wi-Fi up, bridge key not set: waiting for setup (USB 'CHARM-WIFI' or hold 5 s)");
                app_set_link(LINK_NO_KEY);
                UI_LOCK();
                ui_show_message("Wi-Fi connected", "Bridge key not set yet. An agent can add it over USB, or hold the screen 5 s to redo setup.");
                UI_UNLOCK();
            }
            vTaskDelay(pdMS_TO_TICKS(5000));
            continue;
        }
        if (!ensure_pin()) { vTaskDelay(pdMS_TO_TICKS(5000)); continue; }
        if (!shown_dial) {
            UI_LOCK();
            ui_show_dial();
            UI_UNLOCK();
            shown_dial = true;
            fetch_agents();
            last_agents = esp_timer_get_time();
        }
        bool busy = s_open >= 0 && s_thread->busy;
        cmd_t c;
        if (xQueueReceive(s_q, &c, pdMS_TO_TICKS(busy ? CHARM_POLL_BUSY_MS : CHARM_POLL_MS)) == pdTRUE) {
            switch (c.type) {
            case CMD_OPEN: s_open = c.agent; memset(s_thread, 0, sizeof *s_thread); fetch_thread(c.agent, true); break;
            case CMD_CLOSE: s_open = -1; fetch_agents(); break;
            case CMD_REPLY: do_reply(c.agent, c.text); break;
            case CMD_APPROVE: do_approval(&c); break;
            case CMD_TRUST: break;
            case CMD_OTA_CHECK: check_update(true); break;
            case CMD_OTA_INSTALL: do_ota(); break;
            case CMD_MIC_TEST: do_mic_test(c.yes); break;
            case CMD_STT: do_stt(c.agent, atoi(c.text)); break;
            case CMD_STT_STREAM: do_stt_stream(c.agent); break;
            case CMD_NEW_CHAT: do_new_chat(c.agent); break;
            case CMD_AUTO_UPDATE: ota_set_auto(c.yes); about_refresh(); break;
            }
            continue;
        }
        poll_inbox();
        if (s_open >= 0) fetch_thread(s_open, true);
        if (esp_timer_get_time() - last_agents > (int64_t)CHARM_AGENTS_REFRESH_MS * 1000) {
            fetch_agents();
            last_agents = esp_timer_get_time();
        }
        int64_t now = esp_timer_get_time();
        if (!online_at && s_bridge_ok_once) {
            online_at = now;
            const char *notice = ota_take_rollback_notice();
            if (notice) toast(notice);
            about_refresh();
        }
        /* one quiet mic self-test per firmware version, 10 s after coming online (numbers only) */
        if (online_at && !mic_auto_done && now - online_at > 10LL * 1000 * 1000) {
            mic_auto_done = true;
            char done[24];
            diag_get("mic_ver", done, sizeof done);
            if (strcmp(done, CHARM_FW_VERSION) != 0 && !mic_busy()) {
                do_mic_test(false);
                diag_put("mic_ver", CHARM_FW_VERSION);
                ESP_LOGI(TAG, "net task stack: %u bytes never used", (unsigned)uxTaskGetStackHighWaterMark(NULL));
            }
        }
        /* update check: 20 s after coming online, then every 6 h */
        if (online_at && now - online_at > 20LL * 1000 * 1000
            && (!s_last_fw_check || now - s_last_fw_check > FW_CHECK_EVERY_US))
        {
            static bool first = true;
            check_update(false);
            if (first) { first = false; ESP_LOGI(TAG, "net task stack: %u bytes never used", (unsigned)uxTaskGetStackHighWaterMark(NULL)); }
        }
        /* optional auto-install (About -> auto-update, default off): same signed download + probation/rollback;
         * only when the charm is idle and this image is confirmed, and one try per version per boot */
        if (s_fw_ok && ota_get_auto() && !ota_on_probation() && voice_idle() && !mic_busy()
            && strcmp(s_auto_tried, s_fw.version) != 0)
        {
            UI_LOCK();
            uint32_t idle = lv_display_get_inactive_time(NULL);
            UI_UNLOCK();
            if (idle >= CHARM_AUTO_UPDATE_IDLE_MS) {
                strlcpy(s_auto_tried, s_fw.version, sizeof s_auto_tried);
                ESP_LOGI(TAG, "ota: auto-install %s (idle %lu s)", s_fw.version, (unsigned long)(idle / 1000));
                do_ota();
            }
        }
        if (s_pin_mismatch && !shown_mismatch) {
            shown_mismatch = true;
            UI_LOCK();
            ui_show_message("Bridge certificate\nchanged",
                            "Not connecting. This could be an attack. Ask an agent to check the bridge, or hold 5 s to redo setup.");
            UI_UNLOCK();
        }
    }
}

esp_err_t net_start(const charm_config_t *cfg, const char *device_mac)
{
    static TaskHandle_t task;
    s_cfg = *cfg;
    strlcpy(s_mac, device_mac, sizeof s_mac);
    s_https = strncmp(s_cfg.bridge_url, "https://", 8) == 0;
    s_have_pin = s_cfg.cert_fp[0] && pin_from_hex(s_cfg.cert_fp);
    if (!s_rx) s_rx = heap_caps_malloc(CHARM_HTTP_RX_MAX, MALLOC_CAP_SPIRAM);
    if (!s_thread) s_thread = heap_caps_calloc(1, sizeof(thread_t), MALLOC_CAP_SPIRAM);
    if (!s_items) s_items = heap_caps_calloc(INBOX_BATCH, sizeof(inbox_item_t), MALLOC_CAP_SPIRAM);
    if (!s_q) s_q = xQueueCreate(8, sizeof(cmd_t));
    if (!s_rx || !s_thread || !s_items || !s_q) return ESP_ERR_NO_MEM;
    if (!s_https) ESP_LOGW(TAG, "bridge URL is plain HTTP: approvals disabled on the charm (TLS gate)");
    esp_err_t e = wifi_start(cfg);
    if (e != ESP_OK) return e;
    /* internal stack: ensure_pin() writes NVS */
    if (!task && xTaskCreatePinnedToCore(net_task, "net", 10240, NULL, 4, &task, 0) != pdPASS) {
        task = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
