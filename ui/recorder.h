/* Local, explicitly started utterance capture. No network or flash writes. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PIP_REC_RATE 16000
#define PIP_REC_MAX_MS 10000
typedef enum {
    PIP_REC_IDLE, PIP_REC_WAITING, PIP_REC_RECORDING, PIP_REC_READY,
    PIP_REC_PLAYING, PIP_REC_ERROR
} pip_rec_state_t;
typedef enum {
    PIP_REC_ERR_NONE, PIP_REC_ERR_MEMORY, PIP_REC_ERR_NO_INPUT,
    PIP_REC_ERR_NO_SPEECH, PIP_REC_ERR_FORMAT
} pip_rec_error_t;
typedef struct {
    pip_rec_state_t state;
    pip_rec_error_t error;
    unsigned received_ms, recorded_ms, playback_ms;
    unsigned rms; /* 16-bit PCM RMS, 0..32768 */
} pip_rec_snapshot_t;

void pip_rec_init(void);
bool pip_rec_start(void);
/* Short local candidate capture; standby has no eight-second silence timeout. */
bool pip_rec_start_wake(bool wait_forever);
void pip_rec_stop(void);
void pip_rec_cancel(void);
void pip_rec_input_failed(void);
bool pip_rec_wanted(void);
void pip_rec_snapshot(pip_rec_snapshot_t *out);
void pip_rec_feed(const int16_t *samples, size_t count, unsigned rate);
bool pip_rec_play(void);
void pip_rec_stop_playback(void);
/* Fills a complete output block during playback (silence at the end).
   Otherwise returns false and leaves output untouched. */
bool pip_rec_render(int16_t *out, size_t count, unsigned rate);
/* Future STT integration: copies finished mono PCM16/16 kHz, never a live buffer. */
size_t pip_rec_copy_pcm(int16_t *out, size_t capacity);
