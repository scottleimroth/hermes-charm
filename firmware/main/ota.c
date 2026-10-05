/* OTA slots, probation and rollback.
 *
 * Portions adapted from Hermes Gadget SDK (firmware/esp32/main/port_ota.cpp), MIT License,
 * Copyright (c) 2026 Hermes Gadget SDK contributors - see /NOTICE. Changes: C instead of C++,
 * probation ends at the first pinned-TLS bridge OK (not a WebSocket welcome), the image is streamed
 * from our bridge with a signed manifest (fw_manifest.c) and our own SHA-256 check before the boot
 * slot changes, and a rolled-back version is remembered so it is never offered again.
 */
#include "ota.h"
#include <stdio.h>
#include <string.h>
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "mbedtls/sha256.h"
#include "nvs.h"

static const char *TAG = "ota";
#define CONFIRM_WINDOW_US (5LL * 60 * 1000 * 1000)   /* new image must reach the bridge in 5 min */
#define NVS_NS "charm_ota"

static bool s_pending;
static esp_timer_handle_t s_rollback_timer;
static char s_blocked[24];
static char s_notice[96];

static void roll_back(void *arg)
{
    ESP_LOGE(TAG, "new firmware didn't reach the bridge within 5 minutes: going back to the previous one");
    esp_ota_mark_app_invalid_rollback_and_reboot();
    ESP_LOGE(TAG, "can't roll back: no previous firmware");   /* only returns then */
}

static void nvs_get(const char *key, char *out, size_t n)
{
    nvs_handle_t h;
    out[0] = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return;
    size_t len = n;
    if (nvs_get_str(h, key, out, &len) != ESP_OK) out[0] = 0;
    nvs_close(h);
}

static void nvs_put(const char *key, const char *val)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_str(h, key, val);
    nvs_commit(h);
    nvs_close(h);
}

void ota_boot_init(void)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
    if (run) esp_ota_get_state_partition(run, &st);
    nvs_get("bad", s_blocked, sizeof s_blocked);

    /* came back from a rolled-back update? remember that version so it's never offered again */
    const esp_partition_t *bad = esp_ota_get_last_invalid_partition();
    if (bad) {
        esp_app_desc_t d;
        if (esp_ota_get_partition_description(bad, &d) == ESP_OK && strcmp(d.version, s_blocked) != 0
            && strcmp(d.version, esp_app_get_description()->version) != 0) {
            strlcpy(s_blocked, d.version, sizeof s_blocked);
            nvs_put("bad", s_blocked);
            snprintf(s_notice, sizeof s_notice, "Update %s failed and was undone", d.version);
            ESP_LOGW(TAG, "firmware %s in %s was rolled back; it won't be offered again", d.version, bad->label);
        }
    }
    if (run && st == ESP_OTA_IMG_PENDING_VERIFY) {
        s_pending = true;
        esp_timer_create_args_t a = {.callback = roll_back, .name = "ota-rollback"};
        if (esp_timer_create(&a, &s_rollback_timer) == ESP_OK)
            esp_timer_start_once(s_rollback_timer, CONFIRM_WINDOW_US);
        ESP_LOGW(TAG, "running NEW firmware %s from %s on probation: it must reach the bridge within 5 minutes",
                 esp_app_get_description()->version, run->label);
    } else {
        ESP_LOGI(TAG, "running %s from %s (no probation), update slot %s, blocked version: %s",
                 esp_app_get_description()->version, run ? run->label : "?",
                 esp_ota_get_next_update_partition(NULL) ? esp_ota_get_next_update_partition(NULL)->label : "none",
                 s_blocked[0] ? s_blocked : "none");
    }
}

void ota_mark_good(void)
{
    if (!s_pending) return;
    if (s_rollback_timer) {
        esp_timer_stop(s_rollback_timer);
        esp_timer_delete(s_rollback_timer);
        s_rollback_timer = NULL;
    }
    esp_err_t e = esp_ota_mark_app_valid_cancel_rollback();
    s_pending = false;
    if (e == ESP_OK) ESP_LOGI(TAG, "new firmware %s confirmed (bridge reached): kept", esp_app_get_description()->version);
    else ESP_LOGE(TAG, "can't mark the new firmware valid: %s", esp_err_to_name(e));
}

bool ota_on_probation(void) { return s_pending; }
const char *ota_blocked_version(void) { return s_blocked; }

const char *ota_take_rollback_notice(void)
{
    if (!s_notice[0]) return NULL;
    static char out[96];
    strlcpy(out, s_notice, sizeof out);
    s_notice[0] = 0;
    return out;
}

const char *ota_running_label(void)
{
    const esp_partition_t *p = esp_ota_get_running_partition();
    return p ? p->label : "?";
}

uint32_t ota_slot_size(void)
{
    const esp_partition_t *p = esp_ota_get_next_update_partition(NULL);
    return p ? p->size : 0;
}

/* ------------------------------------------------------------------ writer */
static struct {
    bool open;
    esp_ota_handle_t h;
    const esp_partition_t *target;
    uint32_t written, size;
    uint8_t head[FW_HEAD_BYTES];
    char version[24], sha_hex[65];
    mbedtls_sha256_context sha;
} w;

esp_err_t ota_writer_begin(const fw_manifest_t *m, char *err, size_t n)
{
    ota_writer_abort();
    const esp_partition_t *t = esp_ota_get_next_update_partition(NULL);
    if (!t) { snprintf(err, n, "no update slot"); return ESP_FAIL; }
    if (m->size > t->size) { snprintf(err, n, "image too big"); return ESP_FAIL; }
    /* sequential writes: each sector is erased as it is reached (no multi-second cache stall) */
    esp_err_t e = esp_ota_begin(t, OTA_WITH_SEQUENTIAL_WRITES, &w.h);
    if (e != ESP_OK) { snprintf(err, n, "ota begin: %s", esp_err_to_name(e)); return e; }
    w.open = true;
    w.target = t;
    w.written = 0;
    w.size = m->size;
    strlcpy(w.version, m->version, sizeof w.version);
    strlcpy(w.sha_hex, m->sha256, sizeof w.sha_hex);
    mbedtls_sha256_init(&w.sha);
    mbedtls_sha256_starts(&w.sha, 0);
    ESP_LOGI(TAG, "writing %s (%lu bytes) to %s", m->version, (unsigned long)m->size, t->label);
    return ESP_OK;
}

esp_err_t ota_writer_write(const uint8_t *data, size_t len, char *err, size_t n)
{
    if (!w.open) { snprintf(err, n, "no update in progress"); return ESP_FAIL; }
    if (w.written + len > w.size) { snprintf(err, n, "more data than the manifest says"); return ESP_FAIL; }
    if (w.written < FW_HEAD_BYTES) {   /* refuse anything but this firmware, before it lands in flash */
        size_t k = len < FW_HEAD_BYTES - w.written ? len : FW_HEAD_BYTES - w.written;
        memcpy(w.head + w.written, data, k);
        if (w.written + k == FW_HEAD_BYTES && !fw_image_head_ok(w.head, FW_PROJECT, w.version, err, n))
            return ESP_FAIL;
    }
    mbedtls_sha256_update(&w.sha, data, len);
    esp_err_t e = esp_ota_write(w.h, data, len);
    if (e != ESP_OK) { snprintf(err, n, "flash write: %s", esp_err_to_name(e)); return e; }
    w.written += len;
    return ESP_OK;
}

esp_err_t ota_writer_finish(char *err, size_t n)
{
    if (!w.open) { snprintf(err, n, "no update in progress"); return ESP_FAIL; }
    if (w.written != w.size) { snprintf(err, n, "short image (%lu of %lu)", (unsigned long)w.written, (unsigned long)w.size); return ESP_FAIL; }
    uint8_t h[32];
    char hex[65];
    mbedtls_sha256_finish(&w.sha, h);
    for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", h[i]);
    if (strcmp(hex, w.sha_hex) != 0) { snprintf(err, n, "checksum mismatch"); return ESP_FAIL; }
    w.open = false;
    mbedtls_sha256_free(&w.sha);
    esp_err_t e = esp_ota_end(w.h);   /* validates segments + the image's own appended SHA-256 */
    if (e != ESP_OK) {
        snprintf(err, n, "%s", e == ESP_ERR_OTA_VALIDATE_FAILED ? "image failed validation" : esp_err_to_name(e));
        return e;
    }
    e = esp_ota_set_boot_partition(w.target);
    if (e != ESP_OK) { snprintf(err, n, "can't select new firmware: %s", esp_err_to_name(e)); return e; }
    ESP_LOGI(TAG, "installed %s in %s (sha256 OK); it boots next, on probation", w.version, w.target->label);
    return ESP_OK;
}

void ota_writer_abort(void)
{
    if (!w.open) return;
    esp_ota_abort(w.h);
    mbedtls_sha256_free(&w.sha);
    w.open = false;
    ESP_LOGW(TAG, "update abandoned; current firmware unchanged");
}

uint32_t ota_writer_written(void) { return w.written; }

bool ota_get_auto(void)
{
    char v[4];
    nvs_get("auto", v, sizeof v);
    return strcmp(v, "1") == 0;
}

void ota_set_auto(bool on)
{
    nvs_put("auto", on ? "1" : "0");
    ESP_LOGI(TAG, "auto-update %s", on ? "ON (verified updates install when idle)" : "off");
}
