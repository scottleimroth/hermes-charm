/* Tap-to-talk recorder (see voice.h). */
#include "voice.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "app.h"
#include "model.h"
#include "mic.h"
#include "net.h"
#include "ui.h"

static const char *TAG = "voice";
#define CHUNK      320                       /* 20 ms */
#define MAX_SAMP   (VOICE_RATE * VOICE_MAX_S)
#define MIN_SAMP   (VOICE_RATE / 2)          /* 0.5 s */
#define QUIET_DB   (-50.0f)                  /* loudest 100 ms below this = nothing said */

enum { V_IDLE, V_REC, V_UPLOAD };
static volatile int s_state = V_IDLE;
static volatile bool s_stop, s_cancel;
static volatile int s_n;                     /* published sample count (written after the samples) */
static volatile int s_outcome = VOICE_PENDING;
static int s_agent;
static int16_t *s_pcm;                       /* PSRAM, MAX_SAMP samples */
static SemaphoreHandle_t s_go;

static float db(double rms) { return rms < 1.0 ? -96.0f : (float)(20.0 * log10(rms / 32768.0)); }

static void talk_ui(int state, int secs, int level)
{
    UI_LOCK();
    ui_talk_state(state, secs, level);
    UI_UNLOCK();
}

static void toast_idle(const char *msg)
{
    app_keep_awake(false);
    UI_LOCK();
    ui_talk_state(0, 0, 0);
    if (msg) ui_toast(msg);
    UI_UNLOCK();
}

/* nothing in flight: zero + free now */
static void give_up(const char *msg)
{
    if (s_pcm) memset(s_pcm, 0, MAX_SAMP * sizeof(int16_t));
    s_n = 0;
    s_state = V_IDLE;
    toast_idle(msg);
}

static void voice_task(void *arg)
{
    static int16_t st[CHUNK * 2];            /* one 20 ms stereo chunk (internal RAM) */
    for (;;) {
        xSemaphoreTake(s_go, portMAX_DELAY);
        if (!s_pcm) s_pcm = heap_caps_calloc(MAX_SAMP, sizeof(int16_t), MALLOC_CAP_SPIRAM);
        if (!s_pcm) { give_up("No memory for voice"); continue; }
        app_keep_awake(true);
        const char *why = "Mic problem";
        if (mic_stream_open(&why) != ESP_OK) {
            ESP_LOGW(TAG, "mic: %s", why);
            give_up(strcmp(why, "Mic busy") == 0 ? "Mic busy - try again in a moment" : why);
            continue;
        }
        s_n = 0;
        s_outcome = VOICE_PENDING;
        /* start streaming to the bridge now; if the net task can't take it, upload after recording */
        bool streaming = net_cmd_stt_stream(s_agent);
        int n = 0, last_sec = -1;
        double win_sq = 0, loud_db = -96;
        int win_n = 0, level = 0;
        while (!s_stop && n < MAX_SAMP) {
            if (mic_stream_read(st, CHUNK) != ESP_OK) break;
            int k = MAX_SAMP - n < CHUNK ? MAX_SAMP - n : CHUNK;
            for (int i = 0; i < k; i++) {
                int16_t v = st[i * 2];            /* MIC1 */
                s_pcm[n + i] = v;
                win_sq += (double)v * v;
            }
            n += k;
            __atomic_store_n(&s_n, n, __ATOMIC_RELEASE);
            win_n += k;
            if (win_n >= VOICE_RATE / 10) {       /* 100 ms window: level + loudest */
                float d = db(sqrt(win_sq / win_n));
                if (d > loud_db) loud_db = d;
                level = d <= -60 ? 0 : d >= -10 ? 100 : (int)((d + 60) * 2);
                win_sq = 0; win_n = 0;
                int sec = n / VOICE_RATE;
                if (sec != last_sec || (n / (VOICE_RATE / 10)) % 3 == 0) { last_sec = sec; talk_ui(1, sec, level); }
            }
        }
        mic_stream_close();
        memset(st, 0, sizeof st);
        float secs = (float)n / VOICE_RATE;
        const char *drop = NULL;
        if (s_cancel) drop = "Cancelled";
        else if (n < MIN_SAMP || loud_db < QUIET_DB) drop = "Didn't catch that";
        ESP_LOGI(TAG, "clip: %.1f s, loudest 100 ms %.1f dBFS%s%s%s", secs, loud_db, n >= MAX_SAMP ? " (30 s cap)" : "",
                 drop ? " -> dropped: " : "", drop ? drop : "");
        s_state = V_UPLOAD;
        if (drop) {
            if (streaming) {                      /* the net task abandons the stream, then calls voice_done() */
                __atomic_store_n(&s_outcome, VOICE_DROP, __ATOMIC_RELEASE);
                toast_idle(drop);
            } else {
                give_up(drop);
            }
            continue;
        }
        talk_ui(2, 0, 0);                         /* "Sending..." while the Pi transcribes */
        if (streaming) {
            __atomic_store_n(&s_outcome, VOICE_SEND, __ATOMIC_RELEASE);
        } else if (!net_cmd_stt(s_agent, n)) {
            give_up("Charm busy - not sent");
        }
    }
}

void voice_init(void)
{
    if (s_go) return;
    s_go = xSemaphoreCreateBinary();
    xTaskCreatePinnedToCore(voice_task, "voice", 4096, NULL, 5, NULL, 1);
}

bool voice_start(int agent_idx)
{
    if (!s_go || s_state != V_IDLE || agent_idx < 0 || agent_idx >= CHARM_AGENT_COUNT) return false;
    s_agent = agent_idx;
    s_stop = false;
    s_cancel = false;
    s_state = V_REC;
    xSemaphoreGive(s_go);
    return true;
}

void voice_stop(void) { s_stop = true; }
void voice_cancel(void) { if (s_state == V_REC) { s_cancel = true; s_stop = true; } }
bool voice_recording(void) { return s_state == V_REC; }
bool voice_idle(void) { return s_state == V_IDLE; }
const int16_t *voice_pcm(void) { return s_pcm; }
int voice_samples(void) { return __atomic_load_n(&s_n, __ATOMIC_ACQUIRE); }
voice_outcome_t voice_outcome(void) { return (voice_outcome_t)__atomic_load_n(&s_outcome, __ATOMIC_ACQUIRE); }

void voice_done(void)
{
    if (s_pcm) memset(s_pcm, 0, MAX_SAMP * sizeof(int16_t));
    s_n = 0;
    s_outcome = VOICE_PENDING;
    s_state = V_IDLE;
    app_keep_awake(false);
}
