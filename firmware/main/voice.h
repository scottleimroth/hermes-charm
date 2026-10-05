/* Tap to talk: record MIC1 (16 kHz mono 16-bit) into PSRAM between two taps. While recording, the net task
 * streams the clip to the bridge (/v1/stt, chunked) so the Pi can start the moment the operator taps again. If the
 * stream can't start, the whole clip is uploaded after recording. Audio never leaves PSRAM except for that
 * upload, and the buffer is zeroed right after it (docs/VOICE-PLAN.md). */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VOICE_RATE  16000
#define VOICE_MAX_S 30

typedef enum { VOICE_PENDING = 0, VOICE_SEND, VOICE_DROP } voice_outcome_t;

void voice_init(void);
bool voice_start(int agent_idx);     /* LVGL context (non-blocking); false if busy */
void voice_stop(void);               /* second tap or 30 s: stop and send */
void voice_cancel(void);             /* X / left the thread / approval: discard, nothing sent */
bool voice_recording(void);
bool voice_idle(void);               /* not recording and no clip waiting for the bridge */
const int16_t *voice_pcm(void);      /* the clip, valid until voice_done() */
int voice_samples(void);             /* samples recorded so far (grows while recording) */
voice_outcome_t voice_outcome(void); /* PENDING while recording; then SEND or DROP */
void voice_done(void);               /* net task: upload finished/abandoned -> zero + free the slot */
