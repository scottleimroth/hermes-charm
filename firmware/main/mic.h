/* Microphone self-test: ES7210 (MIC1 + MIC2) -> PSRAM -> level numbers only. No audio leaves the charm. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct {
    bool es7210_found, es8311_found, captured;
    float rms_db[2], peak_db[2], clip_pct[2];   /* whole capture, dBFS; [0] = MIC1, [1] = MIC2 */
    int dc[2];
    float quiet_db[2], speech_db[2];            /* guided run: quiet baseline vs loudest 10% of "speak" */
    bool guided, voice_seen;
    float diff_db, corr, same_pct;              /* MIC1 vs MIC2: rms of the difference, correlation, % identical */
    bool duplicated;
    char verdict[96];
} mic_result_t;

/* phase: 0 = getting ready, 1 = stay quiet, 2 = speak now (secs_left counts down), 3 = done */
typedef void (*mic_phase_cb_t)(int phase, int secs_left);

/* Unguided: 3 s capture. Guided: 1.5 s quiet + 3 s "speak now". Everything (I2S channel, codec, buffer)
 * is created for the test and freed after it; the buffer is zeroed first. Run from one task only. */
esp_err_t mic_selftest(bool guided, mic_result_t *r, mic_phase_cb_t cb);

/* Shared mic stream (one owner at a time: self-test or Hold-to-talk). 16 kHz, 16-bit, stereo frames
 * (MIC1 left, MIC2 right). open() fails with ESP_ERR_INVALID_STATE while someone else holds it. */
esp_err_t mic_stream_open(const char **why);
esp_err_t mic_stream_read(int16_t *stereo, int frames);
void mic_stream_close(void);
bool mic_busy(void);
