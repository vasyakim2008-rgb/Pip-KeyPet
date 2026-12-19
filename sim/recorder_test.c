/* Capture contract: no hardware, browser or cloud service required. */
#include "recorder.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static int16_t block[PIP_REC_RATE / 50], clip[PIP_REC_RATE * PIP_REC_MAX_MS / 1000];
static pip_rec_snapshot_t s;
static void check(pip_rec_state_t state)
{
    pip_rec_snapshot(&s);
    assert(s.state == state);
}
static void feed(unsigned frames, int amplitude, int dc)
{
    for (size_t i = 0; i < sizeof block / sizeof block[0]; i++)
        block[i] = (int16_t)(dc + (i & 1 ? amplitude : -amplitude));
    while (frames--) pip_rec_feed(block, sizeof block / sizeof block[0], PIP_REC_RATE);
}
int main(void)
{
    pip_rec_init();
    check(PIP_REC_IDLE);
    assert(!pip_rec_wanted());
    assert(!pip_rec_render(block, 320, PIP_REC_RATE));
    assert(pip_rec_start());
    check(PIP_REC_WAITING);
    feed(20, 40, 1000); /* DC offset is not speech */
    check(PIP_REC_WAITING);
    feed(2, 2000, 0);
    check(PIP_REC_WAITING);
    feed(1, 2000, 0);
    check(PIP_REC_RECORDING);
    assert(s.recorded_ms >= 200 && s.recorded_ms <= 250);
    feed(25, 1800, 0);
    feed(39, 20, 0);
    check(PIP_REC_RECORDING);
    feed(1, 20, 0);
    check(PIP_REC_READY);
    assert(!pip_rec_wanted() && s.recorded_ms >= 900 && s.recorded_ms <= 1000);
    size_t n = pip_rec_copy_pcm(clip, sizeof clip / sizeof clip[0]);
    assert(n == (size_t)s.recorded_ms * PIP_REC_RATE / 1000);
    assert(clip[n - 1] == 20);
    assert(pip_rec_play());
    check(PIP_REC_PLAYING);
    assert(pip_rec_render(block, 320, PIP_REC_RATE));
    assert(!memcmp(block, clip, sizeof block));
    while (pip_rec_render(block, 320, 48000)) {}
    check(PIP_REC_READY);
    assert(pip_rec_play());
    pip_rec_stop_playback();
    check(PIP_REC_READY);
    pip_rec_cancel();
    check(PIP_REC_IDLE);
    assert(!pip_rec_copy_pcm(clip, sizeof clip / sizeof clip[0]));

    assert(pip_rec_start());
    feed(400, 0, 0);
    check(PIP_REC_ERROR);
    assert(s.error == PIP_REC_ERR_NO_SPEECH && !s.recorded_ms);
    assert(pip_rec_start());
    pip_rec_input_failed();
    check(PIP_REC_ERROR);
    assert(s.error == PIP_REC_ERR_NO_INPUT);
    assert(pip_rec_start());
    pip_rec_feed(block, 320, 48000);
    check(PIP_REC_ERROR);
    assert(s.error == PIP_REC_ERR_FORMAT);
    assert(pip_rec_start());
    feed(550, 2400, 0);
    check(PIP_REC_READY);
    assert(s.recorded_ms == PIP_REC_MAX_MS);
    pip_rec_cancel();
    assert(pip_rec_start());
    feed(5, 1200, 0);
    pip_rec_stop();
    check(PIP_REC_READY);
    assert(s.recorded_ms == 100);
    pip_rec_cancel();
    assert(pip_rec_start());
    pip_rec_stop();
    check(PIP_REC_ERROR);
    assert(s.error == PIP_REC_ERR_NO_SPEECH);
    pip_rec_cancel();
    puts("Recorder contract passed");
    return 0;
}
