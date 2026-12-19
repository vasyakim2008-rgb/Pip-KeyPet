#include "recorder_ui.h"
#include "recorder.h"
#include "pip.h"
#include "shell.h"
#include "theme.h"
#include <stdio.h>
#include <string.h>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
EM_JS(void, browser_capture, (int enabled), {
    window.dispatchEvent(new CustomEvent("pip-record-control", {detail: enabled}));
});
#endif

static struct {
    lv_obj_t *status, *detail, *duration, *meter, *record, *play;
    lv_timer_t *timer;
    uint32_t last_input;
    unsigned received;
    bool source_on;
} v;
static void tick(lv_timer_t *t);
static void source(bool on)
{
    if (v.source_on == on) return;
    v.source_on = on;
#ifdef __EMSCRIPTEN__
    browser_capture(on);
#endif
}
static void record(lv_event_t *e)
{
    (void)e;
    pip_rec_snapshot_t in;
    pip_rec_snapshot(&in);
    if (in.state == PIP_REC_WAITING || in.state == PIP_REC_RECORDING) {
        pip_rec_stop();
        source(false);
    } else if (in.state != PIP_REC_PLAYING && pip_rec_start()) {
        v.received = 0;
        v.last_input = lv_tick_get();
        source(true);
    }
    tick(NULL);
}
static void play(lv_event_t *e)
{
    (void)e;
    pip_rec_snapshot_t in;
    pip_rec_snapshot(&in);
    if (in.state == PIP_REC_PLAYING) pip_rec_stop_playback();
    else pip_rec_play();
    tick(NULL);
}
static void back(lv_event_t *e) { (void)e; shell_button(PIP_BTN_BOOT); }
static void label(lv_obj_t *o, const char *txt)
{
    if (strcmp(lv_label_get_text(o), txt)) lv_label_set_text(o, txt);
}
static void tick(lv_timer_t *t)
{
    (void)t;
    pip_rec_snapshot_t in;
    pip_rec_snapshot(&in);
    bool active = in.state == PIP_REC_WAITING || in.state == PIP_REC_RECORDING;
    if (active) {
        if (in.received_ms != v.received) { v.received = in.received_ms; v.last_input = lv_tick_get(); }
#ifdef __EMSCRIPTEN__
        unsigned startup_timeout = 15000; /* permission prompt */
#else
        unsigned startup_timeout = 3500;
#endif
        if (lv_tick_elaps(v.last_input) > (v.received ? 3000u : startup_timeout)) {
            pip_rec_input_failed();
            pip_rec_snapshot(&in);
            active = false;
        }
    }
    if (!active) source(false);
    const char *status = in.state == PIP_REC_WAITING ? "Скажи фразу" :
        in.state == PIP_REC_RECORDING ? "Записываю…" :
        in.state == PIP_REC_READY ? "Запись готова" :
        in.state == PIP_REC_PLAYING ? "Воспроизведение" :
        in.state == PIP_REC_ERROR ? "Не удалось записать" : "Готов к записи";
    const char *detail = in.state == PIP_REC_WAITING ? "Жду звук · до 8 сек." :
        in.state == PIP_REC_RECORDING ? "Остановлюсь после паузы" :
        in.state == PIP_REC_READY ? "Можно прослушать" :
        in.state == PIP_REC_PLAYING ? "Локальное аудио" :
        "Только в оперативной памяти";
    if (in.state == PIP_REC_ERROR) {
        detail = in.error == PIP_REC_ERR_NO_SPEECH ? "Речь не обнаружена" :
            in.error == PIP_REC_ERR_NO_INPUT ? "Нет доступа или сигнала" :
            in.error == PIP_REC_ERR_MEMORY ? "Недостаточно памяти" : "Неверный формат аудио";
    }
    label(v.status, status);
    label(v.detail, detail);
    char time[48];
    unsigned ms = in.state == PIP_REC_PLAYING ? in.playback_ms : in.recorded_ms;
    snprintf(time, sizeof time, "%u.%u / %u сек.", ms / 1000, ms / 100 % 10, PIP_REC_MAX_MS / 1000);
    label(v.duration, time);
    unsigned level = in.rms > 6000 ? 100 : in.rms * 100 / 6000;
    lv_bar_set_value(v.meter, active ? (int)level : 0, LV_ANIM_OFF);
    label(lv_obj_get_child(v.record, 0), active ? "Стоп" : "Запись");
    label(lv_obj_get_child(v.play, 0), in.state == PIP_REC_PLAYING ? "Стоп" : "Слушать");
    lv_obj_set_state(v.record, LV_STATE_DISABLED, in.state == PIP_REC_PLAYING);
    lv_obj_set_state(v.play, LV_STATE_DISABLED, in.state != PIP_REC_READY && in.state != PIP_REC_PLAYING);
}
void recorder_ui_open(lv_obj_t *screen)
{
    memset(&v, 0, sizeof v);
    pip_rec_cancel();
    th_text_at(screen, th->body, th->text, "Микрофон", -1, 45);
    v.status = th_text_at(screen, th->body, th->text, "", -1, 96);
    v.detail = th_text_at(screen, th->small, th->dim, "", -1, 138);
    lv_obj_set_width(v.detail, 326);
    lv_obj_set_style_text_align(v.detail, LV_TEXT_ALIGN_CENTER, 0);
    v.meter = lv_bar_create(screen);
    lv_obj_set_size(v.meter, 302, 18);
    lv_obj_align(v.meter, LV_ALIGN_TOP_MID, 0, 199);
    lv_bar_set_range(v.meter, 0, 100);
    lv_obj_set_style_bg_color(v.meter, lv_color_hex(th->panel), LV_PART_MAIN);
    lv_obj_set_style_bg_color(v.meter, lv_color_hex(th->accent), LV_PART_INDICATOR);
    v.duration = th_text_at(screen, th->body, th->text, "", -1, 236);
    v.record = th_button_at(screen, 77, 291, 147, "Запись", true, record);
    v.play = th_button_at(screen, 242, 291, 147, "Слушать", false, play);
    th_button_at(screen, 168, 361, 130, "Назад", false, back);
    tick(NULL);
    v.timer = lv_timer_create(tick, 100, NULL);
}
void recorder_ui_close(void)
{
    if (v.timer) lv_timer_delete(v.timer);
    source(false);
    pip_rec_cancel(); /* no recording survives leaving the screen */
    memset(&v, 0, sizeof v);
}
bool recorder_ui_button(int id)
{
    if (id == PIP_BTN_PWR) { record(NULL); return true; }
    return false;
}
