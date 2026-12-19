/* Speaker-dependent local wake phrase enrolment. No audio leaves the device. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define PIP_WAKE_SAMPLES 3u
#define PIP_WAKE_FRAMES 150u
#define PIP_WAKE_BANDS 16u
#define PIP_WAKE_CAPTURE_MS 3200u
#define PIP_WAKE_IDLE_MS (30u * 60u * 1000u)
typedef struct {
    unsigned frames;
    int8_t band[PIP_WAKE_FRAMES][PIP_WAKE_BANDS];
} pip_wake_clip_t;
typedef struct {
    unsigned count;
    pip_wake_clip_t clip[PIP_WAKE_SAMPLES];
} pip_wake_model_t;
bool pip_wake_extract(pip_wake_clip_t *out, const int16_t *pcm, size_t count);
float pip_wake_distance(const pip_wake_clip_t *a, const pip_wake_clip_t *b);
bool pip_wake_enroll(pip_wake_model_t *model, const pip_wake_clip_t *sample);
bool pip_wake_matches(const pip_wake_model_t *model, const pip_wake_clip_t *sample);
void pip_wake_clear(pip_wake_model_t *model);
