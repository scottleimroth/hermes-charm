/* Microphone self-test. ES7210 bring-up follows Hermes Gadget SDK
 * (firmware/esp32/main/port_codec.cpp, MIT License, Copyright (c) 2026 Hermes Gadget SDK contributors -
 * see /NOTICE): same codec, pins and 24 dB gain, I2S MCLK = 256 x fs. Changes: C, RX-only I2S channel
 * (no speaker on the charm), both mics captured as I2S stereo so each can be checked, and the whole
 * audio path exists only for the duration of the test. */
#include "mic.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "bsp/esp-bsp.h"
#include "heap_report.h"

static const char *TAG = "mic";

#define RATE        16000
#define CH          2
#define CHUNK_MS    20
#define SETTLE_MS   200
#define QUIET_MS    1500
#define SPEAK_MS    3000
#define PLAIN_MS    3000
#define GAIN_DB     24.0f
#define I2C_ES7210  0x40
#define I2C_ES8311  0x18

static float to_db(double v) { return v < 1.0 ? -96.0f : (float)(20.0 * log10(v / 32768.0)); }

/* stats for channel ch over frames [a, b) */
static void stats(const int16_t *s, int a, int b, int ch, double *rms, int *peak, int *clip, double *mean)
{
    double sum = 0, sq = 0;
    int pk = 0, cl = 0;
    for (int i = a; i < b; i++) {
        int v = s[i * CH + ch];
        sum += v;
        int av = v < 0 ? -v : v;
        if (av > pk) pk = av;
        if (av >= 32700) cl++;
    }
    int n = b - a > 0 ? b - a : 1;
    double m = sum / n;
    for (int i = a; i < b; i++) { double d = s[i * CH + ch] - m; sq += d * d; }
    *rms = sqrt(sq / n);
    *peak = pk;
    *clip = cl;
    *mean = m;
}

/* loudest 10 % of 100 ms windows (robust "speech level") */
static float loud10_db(const int16_t *s, int a, int b, int ch)
{
    float w[64];
    int nw = 0;
    for (int x = a; x + RATE / 10 <= b && nw < 64; x += RATE / 10) {
        double r, mean; int pk, cl;
        stats(s, x, x + RATE / 10, ch, &r, &pk, &cl, &mean);
        w[nw++] = to_db(r);
    }
    if (!nw) return -96;
    for (int i = 1; i < nw; i++)   /* insertion sort, nw <= 64 */
        for (int j = i; j > 0 && w[j] < w[j - 1]; j--) { float t = w[j]; w[j] = w[j - 1]; w[j - 1] = t; }
    return w[nw - 1 - nw / 10];
}

/* ------------------------------------------------------------------ shared mic stream (one owner) */
static struct {
    volatile bool busy;
    i2s_chan_handle_t rx;
    const audio_codec_data_if_t *data_if;
    const audio_codec_ctrl_if_t *ctrl_if;
    const audio_codec_if_t *codec_if;
    esp_codec_dev_handle_t dev;
} M;

bool mic_busy(void) { return M.busy; }

void mic_stream_close(void)
{
    if (M.dev) { esp_codec_dev_close(M.dev); esp_codec_dev_delete(M.dev); }
    if (M.codec_if) audio_codec_delete_codec_if(M.codec_if);
    if (M.ctrl_if) audio_codec_delete_ctrl_if(M.ctrl_if);
    if (M.data_if) audio_codec_delete_data_if(M.data_if);
    if (M.rx) i2s_del_channel(M.rx);
    bool was = M.busy;
    memset(&M, 0, sizeof M);
    (void)was;
}

esp_err_t mic_stream_open(const char **why)
{
    static const char *dummy;
    if (!why) why = &dummy;
    if (M.busy) { *why = "Mic busy"; return ESP_ERR_INVALID_STATE; }
    M.busy = true;
    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    if (!bus || i2c_master_probe(bus, I2C_ES7210, 100) != ESP_OK) { *why = "Mic chip not found"; goto fail; }
    i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    cc.dma_desc_num = 6;      /* ~5.8 KB internal DMA (90 ms of slack for UI redraws), only while open */
    cc.dma_frame_num = 240;
    if (i2s_new_channel(&cc, NULL, &M.rx) != ESP_OK) { *why = "I2S failed"; goto fail; }
    i2s_std_config_t sc = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(RATE),   /* MCLK = 256 x fs */
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {.mclk = BSP_I2S_MCLK, .bclk = BSP_I2S_SCLK, .ws = BSP_I2S_LCLK,
                     .dout = I2S_GPIO_UNUSED, .din = BSP_I2S_DSIN},
    };
    /* enabled before esp_codec_dev_open: the codec layer disables, reconfigures and re-enables it, and
     * logs a (harmless) error if it was never enabled. It also disables it again on close. */
    if (i2s_channel_init_std_mode(M.rx, &sc) != ESP_OK || i2s_channel_enable(M.rx) != ESP_OK) {
        *why = "I2S setup failed";
        goto fail;
    }
    audio_codec_i2s_cfg_t ic = {.port = I2S_NUM_0, .rx_handle = M.rx, .tx_handle = NULL};
    M.data_if = audio_codec_new_i2s_data(&ic);
    audio_codec_i2c_cfg_t cic = {.port = BSP_I2C_NUM, .addr = ES7210_CODEC_DEFAULT_ADDR, .bus_handle = bus};
    M.ctrl_if = audio_codec_new_i2c_ctrl(&cic);
    es7210_codec_cfg_t ec = {.ctrl_if = M.ctrl_if, .mic_selected = ES7210_SEL_MIC1 | ES7210_SEL_MIC2};
    M.codec_if = M.ctrl_if ? es7210_codec_new(&ec) : NULL;
    esp_codec_dev_cfg_t dc = {.dev_type = ESP_CODEC_DEV_TYPE_IN, .codec_if = M.codec_if, .data_if = M.data_if};
    M.dev = (M.codec_if && M.data_if) ? esp_codec_dev_new(&dc) : NULL;
    esp_codec_dev_sample_info_t fs = {.sample_rate = RATE, .channel = CH, .bits_per_sample = 16};
    if (!M.dev || esp_codec_dev_open(M.dev, &fs) != ESP_CODEC_DEV_OK) { *why = "Mic codec didn't start"; goto fail; }
    esp_codec_dev_set_in_gain(M.dev, GAIN_DB);
    return ESP_OK;
fail:
    mic_stream_close();
    return ESP_FAIL;
}

esp_err_t mic_stream_read(int16_t *stereo, int frames)
{
    if (!M.dev) return ESP_ERR_INVALID_STATE;
    return esp_codec_dev_read(M.dev, stereo, frames * CH * sizeof(int16_t)) == ESP_CODEC_DEV_OK ? ESP_OK : ESP_FAIL;
}

esp_err_t mic_selftest(bool guided, mic_result_t *r, mic_phase_cb_t cb)
{
    memset(r, 0, sizeof *r);
    r->guided = guided;
    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    r->es7210_found = bus && i2c_master_probe(bus, I2C_ES7210, 100) == ESP_OK;
    r->es8311_found = bus && i2c_master_probe(bus, I2C_ES8311, 100) == ESP_OK;
    ESP_LOGI(TAG, "I2C: ES7210 (mics) at 0x40 %s, ES8311 (speaker DAC) at 0x18 %s",
             r->es7210_found ? "found" : "MISSING", r->es8311_found ? "found" : "missing");
    if (!r->es7210_found) { snprintf(r->verdict, sizeof r->verdict, "Mic chip not found"); return ESP_ERR_NOT_FOUND; }

    heap_report("mic: before");
    const int total_ms = guided ? SETTLE_MS + QUIET_MS + SPEAK_MS : SETTLE_MS + PLAIN_MS;
    const int frames = RATE * total_ms / 1000;
    const size_t bytes = (size_t)frames * CH * sizeof(int16_t);
    int16_t *buf = heap_caps_calloc(1, bytes, MALLOC_CAP_SPIRAM);
    esp_err_t ret = ESP_FAIL;
    bool opened = false;
    const char *why = "";
    if (!buf) { snprintf(r->verdict, sizeof r->verdict, "No memory for the test"); goto out; }
    if (mic_stream_open(&why) != ESP_OK) { snprintf(r->verdict, sizeof r->verdict, "%s", why); goto out; }
    opened = true;
    heap_report("mic: capturing");

    if (cb) cb(guided ? 1 : 0, guided ? (QUIET_MS + 999) / 1000 : 0);
    const int chunk = RATE * CHUNK_MS / 1000;
    const int quiet_end = RATE * (SETTLE_MS + QUIET_MS) / 1000;
    int last_left = -1;
    for (int f = 0; f < frames; f += chunk) {
        int n = frames - f < chunk ? frames - f : chunk;
        if (mic_stream_read(buf + f * CH, n) != ESP_OK) {
            snprintf(r->verdict, sizeof r->verdict, "Mic read failed");
            goto out;
        }
        if (guided && cb && f + n >= quiet_end) {
            int left = (frames - f - n + RATE - 1) / RATE;
            if (left != last_left) { last_left = left; cb(2, left); }
        }
    }
    r->captured = true;

    const int a = RATE * SETTLE_MS / 1000;
    for (int ch = 0; ch < CH; ch++) {
        double rms, mean; int pk, cl;
        stats(buf, a, frames, ch, &rms, &pk, &cl, &mean);
        r->rms_db[ch] = to_db(rms);
        r->peak_db[ch] = to_db(pk);
        r->clip_pct[ch] = 100.0f * cl / (frames - a);
        r->dc[ch] = (int)mean;
        if (guided) {
            double q; int qpk, qcl; double qm;
            stats(buf, a, quiet_end, ch, &q, &qpk, &qcl, &qm);
            r->quiet_db[ch] = to_db(q);
            r->speech_db[ch] = loud10_db(buf, quiet_end, frames, ch);
        }
    }
    /* MIC1 vs MIC2: a duplicated channel (one mic copied to both slots) gives an all-zero difference and
     * correlation 1.000; two real mics a few cm apart differ (noise is independent, speech correlates) */
    {
        double sd = 0, s1 = 0, s2 = 0, s11 = 0, s22 = 0, s12 = 0;
        long same = 0;
        const int n = frames - a;
        for (int i = a; i < frames; i++) {
            double l = buf[i * CH], rr = buf[i * CH + 1], d = l - rr;
            sd += d * d; s1 += l; s2 += rr; s11 += l * l; s22 += rr * rr; s12 += l * rr;
            if (buf[i * CH] == buf[i * CH + 1]) same++;
        }
        double cov = s12 / n - (s1 / n) * (s2 / n);
        double v1 = s11 / n - (s1 / n) * (s1 / n), v2 = s22 / n - (s2 / n) * (s2 / n);
        r->corr = (v1 > 0 && v2 > 0) ? (float)(cov / sqrt(v1 * v2)) : 0.0f;
        r->diff_db = to_db(sqrt(sd / n));
        r->same_pct = 100.0f * same / (n > 0 ? n : 1);
        r->duplicated = r->same_pct > 99.0f;
        ESP_LOGI(TAG, "MIC1 vs MIC2: difference rms %.1f dBFS (%.1f dB below MIC1), correlation %.3f, "
                 "identical samples %.1f%% -> %s", r->diff_db, r->rms_db[0] - r->diff_db, r->corr, r->same_pct,
                 r->duplicated ? "ONE MIC COPIED TO BOTH CHANNELS" : "two separate mics");
    }
    /* MIC1 envelope, 250 ms windows (numbers only) */
    char env[200];
    int k = 0;
    for (int x = a; x + RATE / 4 <= frames && k < (int)sizeof env - 8; x += RATE / 4) {
        double rr, mm; int pp, cc2;
        stats(buf, x, x + RATE / 4, 0, &rr, &pp, &cc2, &mm);
        k += snprintf(env + k, sizeof env - k, "%s%.0f", k ? " " : "", to_db(rr));
    }
    for (int ch = 0; ch < CH; ch++)
        ESP_LOGI(TAG, "MIC%d: rms %.1f dBFS, peak %.1f dBFS, clipped %.2f%%, dc %d", ch + 1, r->rms_db[ch],
                 r->peak_db[ch], r->clip_pct[ch], r->dc[ch]);
    ESP_LOGI(TAG, "MIC1 level every 250 ms (dBFS): %s", env);

    bool dead[2];
    for (int ch = 0; ch < CH; ch++) dead[ch] = r->rms_db[ch] < -90.0f || r->peak_db[ch] < -85.0f;
    if (guided) {
        for (int ch = 0; ch < CH; ch++)
            ESP_LOGI(TAG, "MIC%d guided: quiet %.1f dBFS, speech (loudest 10%%) %.1f dBFS, +%.1f dB", ch + 1,
                     r->quiet_db[ch], r->speech_db[ch], r->speech_db[ch] - r->quiet_db[ch]);
        r->voice_seen = r->speech_db[0] - r->quiet_db[0] >= 10.0f || r->speech_db[1] - r->quiet_db[1] >= 10.0f;
    }
    if (r->duplicated && !(dead[0] && dead[1])) snprintf(r->verdict, sizeof r->verdict, "Only one mic signal (copied to both)");
    else if (dead[0] && dead[1]) snprintf(r->verdict, sizeof r->verdict, "No signal from either mic");
    else if (dead[0] || dead[1]) snprintf(r->verdict, sizeof r->verdict, "MIC%d silent, MIC%d OK", dead[0] ? 1 : 2, dead[0] ? 2 : 1);
    else if (r->clip_pct[0] > 1.0f) snprintf(r->verdict, sizeof r->verdict, "Mics OK but clipping (too loud)");
    else if (guided && !r->voice_seen) snprintf(r->verdict, sizeof r->verdict, "Mics work, but no voice heard");
    else if (guided) snprintf(r->verdict, sizeof r->verdict, "Voice heard: +%.0f dB over quiet", r->speech_db[0] - r->quiet_db[0]);
    else snprintf(r->verdict, sizeof r->verdict, "Both mics OK (room %.0f dBFS)", r->rms_db[0]);
    ESP_LOGI(TAG, "self-test: %s", r->verdict);
    ret = ESP_OK;

out:
    if (opened) mic_stream_close();
    if (buf) { memset(buf, 0, bytes); heap_caps_free(buf); }   /* nothing kept, nothing sent */
    if (cb) cb(3, 0);
    heap_report("mic: after (freed)");
    return ret;
}
