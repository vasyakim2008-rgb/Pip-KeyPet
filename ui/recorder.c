#include "recorder.h"
#include "wake_word.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#endif

#define FRAME (PIP_REC_RATE / 50u) /* 20 ms */
#define PRE (PIP_REC_RATE / 4u)    /* 250 ms before speech onset */
#define CAP (PIP_REC_RATE * PIP_REC_MAX_MS / 1000u)
#define WAIT_FRAMES 400u          /* 8 seconds of input without speech */
#define START_FRAMES 3u
#define END_FRAMES 40u            /* 800 ms of silence */
#define TAIL_FRAMES 10u           /* keep 200 ms of trailing silence */

static struct {
    pip_rec_state_t state;
    pip_rec_error_t error;
    int16_t *mem;                /* PCM then pre-roll; heap/PSRAM, only for this session */
    size_t count, pre_count, pre_pos, received, frame_used, capture_cap;
    bool wait_forever;
    int16_t frame[FRAME];
    unsigned above, quiet, rms;
    float noise;
    double play_pos;
} r;

#ifdef ESP_PLATFORM
static SemaphoreHandle_t mutex;
void pip_rec_init(void) { if (!mutex) mutex = xSemaphoreCreateMutex(); }
static bool lock(void) { return mutex && xSemaphoreTake(mutex, portMAX_DELAY) == pdTRUE; }
static void unlock(void) { xSemaphoreGive(mutex); }
static int16_t *allocate(void) { return heap_caps_malloc((CAP + PRE) * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }
#else
void pip_rec_init(void) {}
static bool lock(void) { return true; } /* desktop/WASM hosts run all callbacks on one thread */
static void unlock(void) {}
static int16_t *allocate(void) { return malloc((CAP + PRE) * sizeof(int16_t)); }
#endif
static bool capturing(void) { return r.state == PIP_REC_WAITING || r.state == PIP_REC_RECORDING; }
static void wipe(void *ptr, size_t bytes)
{
    volatile unsigned char *p = ptr;
    while (bytes--) *p++ = 0;
}
static void discard(void)
{
    if (r.mem) { wipe(r.mem, (CAP + PRE) * sizeof(int16_t)); free(r.mem); }
    wipe(&r, sizeof r);
}
static void fail(pip_rec_error_t error)
{
    discard();
    r.state = PIP_REC_ERROR;
    r.error = error;
}
static bool start_capture(bool short_clip, bool wait_forever)
{
    if (!lock()) return false;
    discard();
    r.mem = allocate();
    if (!r.mem) { fail(PIP_REC_ERR_MEMORY); unlock(); return false; }
    r.state = PIP_REC_WAITING;
    r.capture_cap = short_clip ? PIP_REC_RATE * PIP_WAKE_CAPTURE_MS / 1000u : CAP;
    r.wait_forever = wait_forever;
    r.noise = 100;
    unlock();
    return true;
}
bool pip_rec_start(void) { return start_capture(false, false); }
bool pip_rec_start_wake(bool wait_forever) { return start_capture(true, wait_forever); }
void pip_rec_cancel(void)
{
    if (!lock()) return;
    discard();
    unlock();
}
void pip_rec_input_failed(void)
{
    if (!lock()) return;
    if (capturing()) fail(PIP_REC_ERR_NO_INPUT);
    unlock();
}
static void finish(bool trim)
{
    if (trim && r.quiet > TAIL_FRAMES) {
        size_t tail = (r.quiet - TAIL_FRAMES) * FRAME;
        if (tail < r.count) { wipe(r.mem + r.count - tail, tail * sizeof(int16_t)); r.count -= tail; }
    }
    wipe(r.mem + CAP, PRE * sizeof(int16_t));
    wipe(r.frame, sizeof r.frame);
    r.frame_used = 0;
    r.state = PIP_REC_READY;
    r.rms = 0;
    r.play_pos = 0;
}
void pip_rec_stop(void)
{
    if (!lock()) return;
    if (r.state == PIP_REC_RECORDING && r.count) finish(true);
    else if (r.state == PIP_REC_WAITING) fail(PIP_REC_ERR_NO_SPEECH);
    unlock();
}
bool pip_rec_wanted(void)
{
    if (!lock()) return false;
    bool wanted = capturing();
    unlock();
    return wanted;
}
void pip_rec_snapshot(pip_rec_snapshot_t *out)
{
    if (!out) return;
    if (!lock()) {
        *out = (pip_rec_snapshot_t){.state = PIP_REC_ERROR, .error = PIP_REC_ERR_MEMORY};
        return;
    }
    *out = (pip_rec_snapshot_t){
        .state = r.state, .error = r.error,
        .received_ms = (unsigned)(r.received * 1000 / PIP_REC_RATE),
        .recorded_ms = (unsigned)(r.count * 1000 / PIP_REC_RATE),
        .playback_ms = (unsigned)(r.play_pos * 1000 / PIP_REC_RATE),
        .rms = r.rms
    };
    unlock();
}
static void pre_push(void)
{
    int16_t *pre = r.mem + CAP;
    for (size_t i = 0; i < FRAME; ++i) {
        pre[r.pre_pos] = r.frame[i];
        r.pre_pos = (r.pre_pos + 1) % PRE;
        if (r.pre_count < PRE) r.pre_count++;
    }
}
static void pre_copy(void)
{
    size_t start = (r.pre_pos + PRE - r.pre_count) % PRE;
    for (size_t i = 0; i < r.pre_count; ++i) r.mem[i] = r.mem[CAP + (start + i) % PRE];
    r.count = r.pre_count;
}
/* Amplitude-based speech endpoint heuristic, not language recognition.
   Removes DC for the level estimate; PCM is retained without alteration. */
static void process_frame(void)
{
    double sum = 0, squares = 0;
    for (size_t i = 0; i < FRAME; ++i) {
        double x = r.frame[i];
        sum += x;
        squares += x * x;
    }
    double mean = sum / FRAME;
    r.rms = (unsigned)sqrt(fmax(0.0, squares / FRAME - mean * mean));
    if (r.state == PIP_REC_WAITING) {
        pre_push();
        float threshold = fmaxf(350, r.noise * 3);
        if (r.rms >= threshold) r.above++;
        else {
            r.above = 0;
            r.noise += ((float)r.rms - r.noise) * 0.06f;
        }
        if (r.above >= START_FRAMES) {
            pre_copy();
            r.state = PIP_REC_RECORDING;
            r.quiet = 0;
        } else if (!r.wait_forever && r.received >= WAIT_FRAMES * FRAME) fail(PIP_REC_ERR_NO_SPEECH);
    } else if (r.state == PIP_REC_RECORDING) {
        size_t n = r.capture_cap - r.count < FRAME ? r.capture_cap - r.count : FRAME;
        memcpy(r.mem + r.count, r.frame, n * sizeof(int16_t));
        r.count += n;
        r.quiet = r.rms < fmaxf(250, r.noise * 2) ? r.quiet + 1 : 0;
        if (r.quiet >= END_FRAMES) finish(true);
        else if (r.count >= r.capture_cap) finish(false);
    }
}
void pip_rec_feed(const int16_t *samples, size_t count, unsigned rate)
{
    if (!samples || !count || !lock()) return;
    if (capturing() && rate != PIP_REC_RATE) fail(PIP_REC_ERR_FORMAT);
    while (count && capturing()) {
        size_t n = FRAME - r.frame_used;
        if (n > count) n = count;
        memcpy(r.frame + r.frame_used, samples, n * sizeof(int16_t));
        r.frame_used += n;
        r.received += n;
        samples += n;
        count -= n;
        if (r.frame_used == FRAME) { r.frame_used = 0; process_frame(); }
    }
    unlock();
}
bool pip_rec_play(void)
{
    if (!lock()) return false;
    bool ok = r.state == PIP_REC_READY && r.count;
    if (ok) { r.play_pos = 0; r.state = PIP_REC_PLAYING; }
    unlock();
    return ok;
}
void pip_rec_stop_playback(void)
{
    if (!lock()) return;
    if (r.state == PIP_REC_PLAYING) { r.state = PIP_REC_READY; r.play_pos = 0; }
    unlock();
}
bool pip_rec_render(int16_t *out, size_t count, unsigned rate)
{
    if (!out || !count || !rate || !lock()) return false;
    if (r.state != PIP_REC_PLAYING) { unlock(); return false; }
    double step = (double)PIP_REC_RATE / rate;
    for (size_t i = 0; i < count; ++i) {
        if (r.play_pos >= (double)r.count) { out[i] = 0; continue; }
        size_t p = (size_t)r.play_pos;
        double a = r.play_pos - p;
        int16_t next = p + 1 < r.count ? r.mem[p + 1] : r.mem[p];
        out[i] = (int16_t)(r.mem[p] * (1.0 - a) + next * a);
        r.play_pos += step;
    }
    if (r.play_pos >= (double)r.count) { r.state = PIP_REC_READY; r.play_pos = 0; }
    unlock();
    return true;
}
size_t pip_rec_copy_pcm(int16_t *out, size_t capacity)
{
    if (!out || !lock()) return 0;
    size_t n = 0;
    if (r.state == PIP_REC_READY || r.state == PIP_REC_PLAYING) {
        n = r.count < capacity ? r.count : capacity;
        memcpy(out, r.mem, n * sizeof(int16_t));
    }
    unlock();
    return n;
}
